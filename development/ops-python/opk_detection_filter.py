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

import inspect
import json
import runpy
from types import UnionType
from typing import (
    TYPE_CHECKING, Any, Generic, NamedTuple, Protocol, TypeVar, Union, get_args, get_origin, get_type_hints,
)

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
    def subjectId(self) -> int | None: ...


class FilterContext:
    def __init__(self, envelope: Envelope):
        self._envelope = envelope
        self._subjects: dict[int, CandidateKey | None] | None = None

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
        if self._subjects is None:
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
            self._subjects = subjects
        return self._subjects.get(subject_id)


def _matches_json_type(value, annotation) -> bool:
    origin, args = get_origin(annotation), get_args(annotation)
    if annotation in (Any, inspect.Parameter.empty):
        return True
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


def describe_filter_parameters(filter_script: str) -> str:
    callback = runpy.run_path(filter_script)["filter_candidates"]
    signature = inspect.signature(callback)
    annotations = get_type_hints(callback)
    fields = []
    for parameter in signature.parameters.values():
        if parameter.kind != inspect.Parameter.KEYWORD_ONLY:
            continue
        annotation = annotations.get(parameter.name)
        kind = {int: "integer", float: "number", str: "string", bool: "boolean"}.get(annotation, "json")
        field = {"name": parameter.name, "kind": kind}
        if parameter.default is not inspect.Parameter.empty:
            field["defaultLabel"] = repr(parameter.default)
        fields.append(field)
    return json.dumps(fields)


def load_filter(filter_script: str, parameters: str):
    """Bind a trusted local script once, before publishing it to a receiver."""
    callback = runpy.run_path(filter_script)["filter_candidates"]
    settings = json.loads(parameters)
    if not isinstance(settings, dict):
        raise TypeError("filter parameters must be a JSON object")
    signature = inspect.signature(callback)
    signature.bind((), None, **settings)
    annotations = get_type_hints(callback)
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
        records = {}
        for layer in envelope.for_each(BoxDetectionsT):
            if not layer.layer or not layer.layer.producer:
                continue
            source = layer.layer.producer.instanceId
            for item in layer.detections or ():
                if item is None or item.object is None:
                    continue
                key = CandidateKey(source, BOX_PAYLOAD, item.object.id)
                if key in wanted:
                    if key in records:
                        raise ValueError(f"ambiguous filter candidate {key}")
                    records[key] = item
        candidates = tuple(Candidate(key, records[key]) for key in keys)
        selected = callback(candidates, context, **settings)
        if not isinstance(selected, (tuple, list)) or len(selected) > len(keys):
            raise ValueError("filter_candidates must return a list or tuple of eligible keys")
        kept = set(selected)
        if len(kept) != len(selected) or not kept <= wanted:
            raise ValueError("filter_candidates returned duplicate or unknown keys")
        return bytes(key in kept for key in keys)

    return select
