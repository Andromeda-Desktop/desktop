#!/usr/bin/env python3
"""Rebuilds the model file of andromeda-depth-model: quantize.py <model.onnx> <out.onnx>.

model.onnx is onnx/model.onnx of https://huggingface.co/onnx-community/depth-anything-v2-small at revision
4472b7362082ad9968fee890ca0f1e5aca36b93d (Apache-2.0, from depth-anything/Depth-Anything-V2-Small).
onnxruntime 1.32.0 with onnx 1.24.0 gives the exact file whose sha256 the PKGBUILD pins.
Only MatMul weights shrink, to signed 7 bits with one scale per channel. rten 0.24 multiplies no unsigned weights, and
one scale per tensor moves three times as many mask pixels away from the float model.
"""

import hashlib
import sys

from onnxruntime.quantization import QuantType, quantize_dynamic

SOURCE_SHA256 = "afb6a5c28f3b6bf1618c6e43f02073ef9dfdc70e937502d51603e57b0a1df10c"

source, out = sys.argv[1:]
with open(source, "rb") as file:
    if hashlib.file_digest(file, "sha256").hexdigest() != SOURCE_SHA256:
        sys.exit(f"{source} is not the pinned model")
quantize_dynamic(source, out, weight_type=QuantType.QInt8, op_types_to_quantize=["MatMul"], reduce_range=True, per_channel=True)
