# SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates
# SPDX-License-Identifier: Apache-2.0
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     https://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""Read-only, call-scoped inputs to an OPK detection filter."""
from __future__ import annotations

import builtins
import inspect
import json
import sys
import weakref
from functools import cached_property, partial
from importlib.machinery import PathFinder, SourceFileLoader
from importlib.util import module_from_spec, spec_from_file_location
from math import isfinite
from pathlib import Path
from uuid import uuid4
from types import SimpleNamespace, UnionType
from typing import (
    TYPE_CHECKING, Any, Generic, Literal, NamedTuple, Protocol, TypeVar, Union, get_args, get_origin, get_type_hints,
)

from open_perception_kit.fb.open_perception_kit.metadata.AudioWindows import AudioWindowsT
from open_perception_kit.fb.open_perception_kit.metadata.Classification import ClassificationT
from open_perception_kit.fb.open_perception_kit.metadata.FrameContext import FrameContextT
from open_perception_kit.fb.open_perception_kit.metadata.PersonPresence import PersonPresenceT
from open_perception_kit.fb.open_perception_kit.metadata.BoxDetections import BoxDetectionsT
from open_perception_kit.fb.open_perception_kit.metadata.ObjectTracks import ObjectTracksT
from open_perception_kit.fb.open_perception_kit.metadata.PerformanceMeasurements import PerformanceMeasurementsT

if TYPE_CHECKING:
    from open_perception_kit.guest import Envelope

T = TypeVar("T")
METADATA_NAMESPACE = "open_perception_kit.metadata."
BOX_PAYLOAD = METADATA_NAMESPACE + "BoxDetections"


class CandidateKey(NamedTuple):
    producer: str
    payload_type: str
    object_id: int


class Candidate(NamedTuple, Generic[T]):
    key: CandidateKey
    value: T


class SubjectObservation(Protocol):
    @property
    def subjectId(self) -> int | None:
        raise NotImplementedError


class FilterContext:
    def __init__(self, envelope: Envelope):
        self._envelope = envelope

    def payloads(self, root: type[T], *, producer: str) -> tuple[T, ...]:
        """Read every matching layer already present on this frame."""
        matches = []
        for payload in self._envelope.for_each(root):
            info = payload if root is PerformanceMeasurementsT else payload.layer
            if info and info.producer and info.producer.instanceId == producer:
                matches.append(payload)
        return tuple(matches)

    def subject_key(self, observation: SubjectObservation) -> CandidateKey | None:
        """Resolve an explicit subjectId to a unique box or track on this frame."""
        subject_id = observation.subjectId
        if not subject_id:
            return None
        key = self._subjects.get(subject_id)
        if key is None:
            return None
        family = type(observation)
        schema_type = getattr(family, "schema_type", None)
        is_classification = family is ClassificationT or schema_type == METADATA_NAMESPACE + "Classification"
        is_person_presence = family is PersonPresenceT or schema_type == METADATA_NAMESPACE + "PersonPresence"
        if (is_classification or is_person_presence) and subject_id in self._video_subject_ids:
            return None
        if is_classification and subject_id in self._audio_subject_ids:
            return None
        return key

    @cached_property
    def _subjects(self) -> dict[int, CandidateKey | None]:
        subjects = {}
        for root, field, family in ((BoxDetectionsT, "detections", BOX_PAYLOAD),
                                    (ObjectTracksT, "tracks", METADATA_NAMESPACE + "ObjectTracks")):
            for layer in self._envelope.for_each(root):
                producer = layer.layer.producer if layer.layer else None
                for item in getattr(layer, field) or ():
                    if item is None or not item.object or not item.object.id:
                        continue
                    object_id = item.object.id
                    subjects[object_id] = (
                        CandidateKey(producer.instanceId, family, object_id)
                        if producer and object_id not in subjects else None
                    )
        return subjects

    @cached_property
    def _video_subject_ids(self):
        return {frame.video.object.id for frame in self._envelope.for_each(FrameContextT)
                if frame.video and frame.video.object}

    @cached_property
    def _audio_subject_ids(self):
        ids = {frame.audio.object.id for frame in self._envelope.for_each(FrameContextT)
               if frame.audio and frame.audio.object}
        ids.update(item.object.id for layer in self._envelope.for_each(AudioWindowsT)
                   for item in layer.windows or () if item and item.object)
        return ids


def _matches_json_type(value, annotation) -> bool:
    origin, args = get_origin(annotation), get_args(annotation)
    if annotation in (Any, inspect.Parameter.empty):
        return True
    if origin is Literal:
        return any(type(value) is type(literal) and value == literal for literal in args)
    if origin in (Union, UnionType):
        return any(_matches_json_type(value, member) for member in args)
    if origin in (list, dict) and not args:
        return type(value) is origin
    if origin is list:
        return isinstance(value, list) and all(_matches_json_type(v, args[0]) for v in value)
    if origin is dict:
        return isinstance(value, dict) and all(
            _matches_json_type(k, args[0]) and _matches_json_type(v, args[1]) for k, v in value.items()
        )
    return type(value) is annotation or (annotation is float and type(value) is int)


_FILTER_PACKAGE_PREFIX = "_opk_filter_"


class _FilterSourceLoader(SourceFileLoader):
    def import_dependency(self, name, globals=None, locals=None, fromlist=(), level=0):
        # Resolve ordinary sibling imports relative to this installation's private package.
        if level == 0:
            package = sys.modules[self.name.partition(".")[0]]
            if PathFinder.find_spec(name.partition(".")[0], package.__path__) is not None:
                return builtins.__import__(name, vars(package), locals, fromlist, 1)
        return builtins.__import__(name, globals, locals, fromlist, level)

    def exec_module(self, module):
        module.__builtins__ = dict(vars(builtins), __import__=self.import_dependency)
        # A live edit can keep both the file size and the bytecode cache's timestamp.
        code = self.source_to_code(self.get_data(self.path), self.path)
        exec(code, vars(module))


class _FilterModuleFinder:
    @staticmethod
    def find_spec(fullname, path, target=None):
        if not fullname.startswith(_FILTER_PACKAGE_PREFIX) or path is None:
            return None
        spec = PathFinder.find_spec(fullname, path)
        if spec and isinstance(spec.loader, SourceFileLoader):
            spec.loader = _FilterSourceLoader(fullname, spec.origin)
        return spec


sys.meta_path.insert(0, _FilterModuleFinder())


def _unload_filter_modules(package):
    for name in sys.modules.copy():
        if name == package or name.startswith(package + "."):
            del sys.modules[name]


def _call_implementation(callback):
    while isinstance(callback, partial):
        callback = callback.func
    return callback if inspect.isroutine(callback) else callback.__call__


class _FilterScript:
    def __init__(self, path):
        path = Path(path).resolve()
        package = _FILTER_PACKAGE_PREFIX + uuid4().hex
        loader = _FilterSourceLoader(package, str(path))
        spec = spec_from_file_location(package, path, loader=loader,
                                       submodule_search_locations=[str(path.parent)])
        module = module_from_spec(spec)
        cleanup = weakref.finalize(self, _unload_filter_modules, package)
        sys.modules[package] = module
        try:
            loader.exec_module(module)
            self.callback = module.filter_candidates
            implementation = _call_implementation(self.callback)
            if (inspect.iscoroutinefunction(implementation) or inspect.isgeneratorfunction(implementation)
                    or inspect.isasyncgenfunction(implementation)):
                raise TypeError("filter_candidates must return a list or tuple synchronously")
        except BaseException:
            cleanup()
            raise


def _setting_annotations(callback, signature):
    # Resolve only settings. The positional inputs may use imports guarded by TYPE_CHECKING.
    annotations = {p.name: p.annotation for p in signature.parameters.values()
                   if p.kind == inspect.Parameter.KEYWORD_ONLY and p.annotation is not inspect.Parameter.empty}
    owner = inspect.unwrap(_call_implementation(inspect.unwrap(callback)))
    return get_type_hints(SimpleNamespace(__annotations__=annotations), globalns=getattr(owner, "__globals__", {}))


def describe_filter_parameters(filter_script: str) -> str:
    script = _FilterScript(filter_script)
    signature = inspect.signature(script.callback)
    annotations = _setting_annotations(script.callback, signature)
    fields = []
    for parameter in signature.parameters.values():
        if parameter.kind != inspect.Parameter.KEYWORD_ONLY:
            continue
        annotation = annotations.get(parameter.name)
        if get_origin(annotation) is Literal:
            literal_types = {type(value) for value in get_args(annotation)}
            if len(literal_types) == 1:
                annotation = literal_types.pop()
        kind = {int: "integer", float: "number", str: "string", bool: "boolean"}.get(annotation, "json")
        field = {"name": parameter.name, "kind": kind}
        if parameter.default is not inspect.Parameter.empty:
            field["defaultLabel"] = repr(parameter.default)
        fields.append(field)
    return json.dumps(fields)


def _finite_float(text: str) -> float:
    value = float(text)
    if not isfinite(value):
        raise ValueError(f"Filter parameters require finite numbers: {text}")
    return value


def load_filter(filter_script: str, parameters: str):
    """Bind a trusted local script once, before publishing it to a receiver."""
    settings = json.loads(parameters, parse_float=_finite_float, parse_constant=_finite_float)
    if not isinstance(settings, dict):
        raise TypeError("filter parameters must be a JSON object")
    script = _FilterScript(filter_script)
    signature = inspect.signature(script.callback)
    signature.bind((), None, **settings)
    annotations = _setting_annotations(script.callback, signature)
    for name, value in settings.items():
        option = signature.parameters.get(name)
        if option is None or option.kind != inspect.Parameter.KEYWORD_ONLY:
            raise TypeError(f"{name} must be a keyword-only filter setting")
        kind = annotations.get(name, inspect.Parameter.empty)
        if not _matches_json_type(value, kind):
            raise TypeError(f"{name} is incompatible with {kind}")

    def select(envelope: Envelope, addresses: list[tuple[str, int]]) -> bytes:
        context = FilterContext(envelope)
        keys = [CandidateKey(source, BOX_PAYLOAD, object_id) for source, object_id in addresses]
        wanted = set(keys)
        input_producers = {key.producer for key in wanted}
        records = {}
        for layer in envelope.for_each(BoxDetectionsT):
            if not layer.layer or not layer.layer.producer:
                continue
            source = layer.layer.producer.instanceId
            if source not in input_producers:
                continue
            for item in layer.detections or ():
                if item is None or item.object is None:
                    continue
                key = CandidateKey(source, BOX_PAYLOAD, item.object.id)
                if key in wanted:
                    if key in records:
                        raise ValueError(f"ambiguous filter candidate {key}")
                    records[key] = item
        candidates = tuple(Candidate(key, records[key]) for key in keys)
        selected = script.callback(candidates, context, **settings)
        if not isinstance(selected, (tuple, list)) or len(selected) > len(keys):
            raise ValueError("filter_candidates must return a list or tuple of eligible keys")
        kept = set(selected)
        if len(kept) != len(selected) or not kept <= wanted:
            raise ValueError("filter_candidates returned duplicate or unknown keys")
        return bytes(key in kept for key in keys)

    return select
