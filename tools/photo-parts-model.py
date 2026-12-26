#!/usr/bin/env python3
"""Rebuilds the two model files of system/data/photo-parts-models.toml: photo-parts-model.py <MobileSAM checkout> <out folder>.

The checkout is https://github.com/ChaoningZhang/MobileSAM at REVISION (Apache-2.0), with its own weights in
weights/mobile_sam.pt. The model is unchanged: it is written down as ONNX in two halves, so that a photo is looked at once
and each press after that is quick.

  look.onnx  image [1, 3, 1024, 1024]                      -> features [1, 256, 64, 64]
  find.onnx  features, points [1, n, 2], labels [1, n]     -> masks [1, 4, 256, 256], scores [1, 4]
             labels: 1 belongs to it, 0 does not, 2 and 3 the corners of a box, -1 no point
"""

import hashlib
import pathlib
import sys

REVISION = "f706ad9c4eb7f219c00d9050e46328518ffb65d2"
WEIGHTS_SHA256 = "6dbb90523a35330fedd7f1d3dfc66f995213d81b29a5ca8108dbcdd4e37d6c2f"

source, out = (pathlib.Path(p) for p in sys.argv[1:])
weights = source / "weights/mobile_sam.pt"
if hashlib.sha256(weights.read_bytes()).hexdigest() != WEIGHTS_SHA256:
    sys.exit(f"{weights} is not the pinned file")
sys.path.insert(0, str(source))

import torch  # noqa: E402
from mobile_sam import sam_model_registry  # noqa: E402

sam = sam_model_registry["vit_t"](checkpoint=str(weights)).eval()


class Look(torch.nn.Module):
    def __init__(self):
        super().__init__()
        self.model = sam.image_encoder

    def forward(self, image):
        return self.model(image)


class Find(torch.nn.Module):
    """The prompt encoder and the mask decoder, with the kinds of points told apart by arithmetic and not by indexing."""

    def __init__(self):
        super().__init__()
        self.sam = sam
        self.register_buffer("where", sam.prompt_encoder.get_dense_pe())

    def forward(self, features, points, labels):
        prompt = self.sam.prompt_encoder
        labels = labels[..., None]
        said = prompt.pe_layer._pe_encoding((points + 0.5) / 1024)
        said = said * (labels != -1) + prompt.not_a_point_embed.weight * (labels == -1)
        for kind in range(4):
            said = said + prompt.point_embeddings[kind].weight * (labels == kind)
        nothing = prompt.no_mask_embed.weight.reshape(1, -1, 1, 1).expand(1, -1, 64, 64)
        return self.sam.mask_decoder.predict_masks(
            image_embeddings=features, image_pe=self.where, sparse_prompt_embeddings=said, dense_prompt_embeddings=nothing
        )


out.mkdir(parents=True, exist_ok=True)
with torch.no_grad():
    image = torch.zeros(1, 3, 1024, 1024)
    features = sam.image_encoder(image)
    options = {"opset_version": 17, "dynamo": False}
    torch.onnx.export(Look(), image, out / "look.onnx", input_names=["image"], output_names=["features"], **options)
    torch.onnx.export(
        Find(), (features, torch.zeros(1, 2, 2), torch.tensor([[1.0, -1.0]])), out / "find.onnx",
        input_names=["features", "points", "labels"], output_names=["masks", "scores"],
        dynamic_axes={"points": {1: "n"}, "labels": {1: "n"}}, **options,
    )
for name in ("look.onnx", "find.onnx"):
    data = (out / name).read_bytes()
    print(name, len(data), hashlib.sha256(data).hexdigest())
