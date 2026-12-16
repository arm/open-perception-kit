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

import json
import math

import numpy

from open_perception_kit.guest import Envelope, external_key
from opk_python_ops import Context, Tensor, python_script


# Model and decoding contract. These values match the pinned BlazeFace graph.
FACES_KEY = external_key("com.arm.example.blazeface.faces.v1")
INPUT_SIZE = 128
ANCHOR_STRIDES = (8, 16, 16, 16)
MIN_SCALE = 0.1484375
MAX_SCALE = 0.75
ANCHOR_OFFSET = 0.5
ASPECT_RATIOS = (1.0,)
INTERPOLATED_SCALE_ASPECT_RATIO = 1.0
CONFIDENCE_THRESHOLD = 0.75
IOU_THRESHOLD = 0.30
MAX_FACES = 10
BOX_SHAPE = (1, 896, 16)
SCORE_SHAPE = (1, 896, 1)
EXPECTED_TENSORS = {
    "regressors": BOX_SHAPE,
    "classificators": SCORE_SHAPE,
}


# BlazeFace uses a fixed MediaPipe SSD anchor grid for its 896 candidates.
def _scale_for_layer(layer: int) -> float:
    if len(ANCHOR_STRIDES) == 1:
        return (MIN_SCALE + MAX_SCALE) * 0.5
    return MIN_SCALE + (MAX_SCALE - MIN_SCALE) * layer / (len(ANCHOR_STRIDES) - 1)


def _anchor_sizes_for_layer(layer: int) -> list[tuple[float, float]]:
    scale = _scale_for_layer(layer)
    sizes = []
    for aspect_ratio in ASPECT_RATIOS:
        ratio_sqrt = math.sqrt(aspect_ratio)
        sizes.append((scale * ratio_sqrt, scale / ratio_sqrt))

    if INTERPOLATED_SCALE_ASPECT_RATIO <= 0.0:
        return sizes
    next_scale = 1.0 if layer == len(ANCHOR_STRIDES) - 1 else _scale_for_layer(layer + 1)
    interpolated_scale = math.sqrt(scale * next_scale)
    ratio_sqrt = math.sqrt(INTERPOLATED_SCALE_ASPECT_RATIO)
    sizes.append(
        (interpolated_scale * ratio_sqrt, interpolated_scale / ratio_sqrt)
    )
    return sizes


def _stride_group(first_layer: int) -> tuple[int, int]:
    stride = ANCHOR_STRIDES[first_layer]
    next_layer = first_layer
    anchors_per_cell = 0
    while next_layer < len(ANCHOR_STRIDES) and ANCHOR_STRIDES[next_layer] == stride:
        anchors_per_cell += len(_anchor_sizes_for_layer(next_layer))
        next_layer += 1
    return next_layer, anchors_per_cell


def _append_anchor_grid(
    anchors: list[tuple[float, float, float, float]],
    stride: int,
    anchors_per_cell: int,
) -> None:
    feature_map_size = math.ceil(INPUT_SIZE / stride)
    for y in range(feature_map_size):
        for x in range(feature_map_size):
            center_x = (x + ANCHOR_OFFSET) / feature_map_size
            center_y = (y + ANCHOR_OFFSET) / feature_map_size
            anchors.extend(
                (center_x, center_y, 1.0, 1.0) for _ in range(anchors_per_cell)
            )


def _generate_anchors() -> numpy.ndarray:
    anchors = []
    layer = 0
    while layer < len(ANCHOR_STRIDES):
        stride = ANCHOR_STRIDES[layer]
        layer, anchors_per_cell = _stride_group(layer)
        _append_anchor_grid(anchors, stride, anchors_per_cell)

    result = numpy.asarray(anchors, dtype=numpy.float32)
    if result.shape != (896, 4):
        raise RuntimeError(f"expected 896 BlazeFace anchors, got {result.shape}")
    return result


ANCHORS = _generate_anchors()


# Validate the inference boundary before interpreting any tensor bytes.
def _validate_tensor_storage(tensor: Tensor) -> None:
    if tensor.quantized:
        raise RuntimeError(f"BlazeFace output {tensor.name!r} must be floating-point")
    if tensor.array.dtype.kind != "f":
        raise RuntimeError(
            f"BlazeFace output {tensor.name!r} has non-floating dtype {tensor.array.dtype}"
        )


def _partition_outputs(
    tensors: tuple[Tensor, ...],
) -> tuple[dict[str, Tensor], list[Tensor]]:
    named = {}
    unnamed = []
    for tensor in tensors:
        _validate_tensor_storage(tensor)
        if tensor.name is None:
            unnamed.append(tensor)
            continue
        if tensor.name not in EXPECTED_TENSORS:
            raise RuntimeError(f"unexpected BlazeFace output name {tensor.name!r}")
        if tensor.name in named:
            raise RuntimeError(f"duplicate BlazeFace output name {tensor.name!r}")
        named[tensor.name] = tensor
    return named, unnamed


def _take_unnamed_output(
    unnamed: list[Tensor], expected_name: str, expected_shape: tuple[int, ...]
) -> Tensor:
    candidate_indexes = [
        index for index, tensor in enumerate(unnamed) if tensor.array.shape == expected_shape
    ]
    if len(candidate_indexes) != 1:
        raise RuntimeError(
            f"cannot unambiguously identify missing output {expected_name!r} "
            f"with shape {expected_shape}"
        )
    return unnamed.pop(candidate_indexes[0])


def _validate_output_array(
    tensor: Tensor, expected_name: str, expected_shape: tuple[int, ...]
) -> numpy.ndarray:
    values = tensor.array
    if values.shape != expected_shape:
        raise RuntimeError(
            f"BlazeFace output {expected_name!r} expected shape {expected_shape}, "
            f"got {values.shape}"
        )
    if not numpy.isfinite(values).all():
        raise RuntimeError(f"BlazeFace output {expected_name!r} contains non-finite values")
    return values.astype(numpy.float32, copy=False)


def _validated_outputs(tensors: tuple[Tensor, ...]) -> tuple[numpy.ndarray, numpy.ndarray]:
    if len(tensors) != 2:
        raise RuntimeError(f"expected exactly two BlazeFace outputs, got {len(tensors)}")

    named, unnamed = _partition_outputs(tensors)
    for expected_name, expected_shape in EXPECTED_TENSORS.items():
        if expected_name not in named:
            named[expected_name] = _take_unnamed_output(
                unnamed, expected_name, expected_shape
            )
    if unnamed:
        raise RuntimeError("unmatched unnamed BlazeFace output tensor")

    arrays = [
        _validate_output_array(named[name], name, shape)
        for name, shape in EXPECTED_TENSORS.items()
    ]
    return arrays[0], arrays[1]


# Decode candidate rectangles and merge overlapping detections.
def _iou(first: numpy.ndarray, second: numpy.ndarray) -> float:
    left = max(float(first[0]), float(second[0]))
    top = max(float(first[1]), float(second[1]))
    right = min(float(first[0] + first[2]), float(second[0] + second[2]))
    bottom = min(float(first[1] + first[3]), float(second[1] + second[3]))
    intersection = max(0.0, right - left) * max(0.0, bottom - top)
    union = float(first[2] * first[3] + second[2] * second[3]) - intersection
    return intersection / union if union > 0.0 else 0.0


def _weighted_nms(
    candidates: list[tuple[numpy.ndarray, float]],
) -> list[tuple[numpy.ndarray, float]]:
    candidates.sort(key=lambda candidate: candidate[1], reverse=True)
    remaining = candidates
    detections = []
    while remaining and len(detections) < MAX_FACES:
        reference_box, reference_score = remaining[0]
        cluster = []
        next_remaining = []
        for candidate in remaining:
            if _iou(reference_box, candidate[0]) > IOU_THRESHOLD:
                cluster.append(candidate)
            else:
                next_remaining.append(candidate)

        total_score = sum(score for _box, score in cluster)
        merged_box = sum((box * score for box, score in cluster), start=numpy.zeros(4))
        merged_box /= total_score
        detections.append((merged_box, reference_score))
        remaining = next_remaining
    return detections


def _decode_faces(boxes: numpy.ndarray, scores: numpy.ndarray, image) -> list[dict[str, float]]:
    left = image["letterbox_left"] / INPUT_SIZE
    top = image["letterbox_top"] / INPUT_SIZE
    right = 1.0 - image["letterbox_right"] / INPUT_SIZE
    bottom = 1.0 - image["letterbox_bottom"] / INPUT_SIZE
    padded = left > 0.0 or top > 0.0 or right < 1.0 or bottom < 1.0
    logits = numpy.clip(scores[0, :, 0], -100.0, 100.0)
    probabilities = numpy.empty_like(logits, dtype=numpy.float32)
    nonnegative = logits >= 0.0
    probabilities[nonnegative] = 1.0 / (1.0 + numpy.exp(-logits[nonnegative]))
    exponentials = numpy.exp(logits[~nonnegative])
    probabilities[~nonnegative] = exponentials / (1.0 + exponentials)
    selected = numpy.flatnonzero(probabilities >= CONFIDENCE_THRESHOLD)
    candidates = []
    for index in selected:
        raw = boxes[0, index]
        center_x = raw[0] / INPUT_SIZE + ANCHORS[index, 0]
        center_y = raw[1] / INPUT_SIZE + ANCHORS[index, 1]
        width = raw[2] / INPUT_SIZE
        height = raw[3] / INPUT_SIZE
        box = numpy.asarray(
            (center_x - width * 0.5, center_y - height * 0.5, width, height),
            dtype=numpy.float64,
        )
        if not (numpy.isfinite(box).all() and box[2] > 0.0 and box[3] > 0.0):
            continue
        # Invisible boxes must not affect suppression or consume the face budget.
        x, y = max(box[0], left), max(box[1], top)
        visible_width = min(box[0] + box[2], right) - x
        visible_height = min(box[1] + box[3], bottom) - y
        if visible_width <= 0.0 or visible_height <= 0.0:
            continue
        # Direct resize keeps raw coordinates for partially visible boxes.
        if padded:
            box = numpy.asarray((x, y, visible_width, visible_height))
        candidates.append((box, float(probabilities[index])))

    faces = []
    for box, confidence in _weighted_nms(candidates):
        left = min(max(float(box[0]), 0.0), 1.0)
        top = min(max(float(box[1]), 0.0), 1.0)
        right = min(max(float(box[0] + box[2]), 0.0), 1.0)
        bottom = min(max(float(box[1] + box[3]), 0.0), 1.0)
        width = right - left
        height = bottom - top
        values = (left, top, width, height, confidence)
        if width <= 0.0 or height <= 0.0 or not all(math.isfinite(value) for value in values):
            continue
        faces.append(
            {
                "x": left,
                "y": top,
                "width": width,
                "height": height,
                "confidence": confidence,
            }
        )
    faces.sort(key=lambda face: face["confidence"], reverse=True)
    return faces[:MAX_FACES]


def _validate_image(image) -> tuple[int, int]:
    fields = ("width", "height", "crop_x", "crop_y", "frame_width", "frame_height",
              "model_width", "model_height", "letterbox_left", "letterbox_right",
              "letterbox_top", "letterbox_bottom")
    if image is None or any(type(image.get(key)) is not int or image[key] < 0 for key in fields):
        raise RuntimeError("BlazeFace requires valid preprocessing image geometry")
    width, height = image["width"], image["height"]
    frame_width, frame_height = image["frame_width"], image["frame_height"]
    inner_width = image["model_width"] - image["letterbox_left"] - image["letterbox_right"]
    inner_height = image["model_height"] - image["letterbox_top"] - image["letterbox_bottom"]
    if (min(width, height, frame_width, frame_height, inner_width, inner_height) <= 0
            or image["model_width"] != INPUT_SIZE or image["model_height"] != INPUT_SIZE
            or image["crop_x"] + width > frame_width or image["crop_y"] + height > frame_height):
        raise RuntimeError("BlazeFace requires valid preprocessing image geometry")
    return inner_width, inner_height


def _source_faces(faces: list[dict[str, float]], image, inner_size: tuple[int, int]) -> list[dict[str, float]]:
    # faces.v1 uses full-source fractions, not model or crop coordinates.
    inner_width, inner_height = inner_size
    width, height = image["width"], image["height"]
    frame_width, frame_height = image["frame_width"], image["frame_height"]
    projected = []
    for face in faces:
        left = min(max((face["x"] * INPUT_SIZE - image["letterbox_left"]) / inner_width, 0.0), 1.0)
        top = min(max((face["y"] * INPUT_SIZE - image["letterbox_top"]) / inner_height, 0.0), 1.0)
        right = min(max(((face["x"] + face["width"]) * INPUT_SIZE - image["letterbox_left"]) / inner_width, 0.0), 1.0)
        bottom = min(max(((face["y"] + face["height"]) * INPUT_SIZE - image["letterbox_top"]) / inner_height, 0.0), 1.0)
        if right > left and bottom > top:
            projected.append({
                "x": (image["crop_x"] + left * width) / frame_width,
                "y": (image["crop_y"] + top * height) / frame_height,
                "width": (right - left) * width / frame_width,
                "height": (bottom - top) * height / frame_height,
                "confidence": face["confidence"],
            })
    return projected


# This is the only callback OPK invokes. It owns no state between frames.
@python_script
def process(
    env: Envelope,
    tensors: tuple[Tensor, ...],
    context: Context,
) -> None:
    boxes, scores = _validated_outputs(tensors)
    inner_size = _validate_image(context.image)
    json_bytes = json.dumps(
        {"faces": _source_faces(_decode_faces(boxes, scores, context.image), context.image, inner_size)},
        ensure_ascii=False,
        separators=(",", ":"),
    ).encode("utf-8")
    env.add(FACES_KEY, json_bytes)
