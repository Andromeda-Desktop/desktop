#!/usr/bin/env python3
"""Makes the two model files of system/data/photo-parts-models.toml from Meta's SAM 2.1 tiny:
photo-parts-model.py <sam2 checkout> <sam2.1_hiera_tiny.pt> <out folder>. Needs torch, onnx and numpy.

The checkout is https://github.com/facebookresearch/sam2 at REVISION, the weights are its own download (both Apache-2.0).
What the model says is unchanged but for rounding: only its half for single pictures is written down, as ONNX in two files,
so that a photo is looked at once and each press after that is quick.

  look.onnx  image [1, 3, 1024, 1024]                          -> features [1, 256, 64, 64], s1 [1, 64, 128, 128],
             s0 [1, 32, 256, 256]; and stop0 to stop9, between its blocks, from which a run can go on. A run from stop to
             stop, in the bands and slices below, needs a third of the memory.
  find.onnx  features, s1, s0, points [1, n, 2], labels [1, n] -> masks [1, 4, 256, 256], scores [1, 4]
             labels: 1 belongs to it, 0 does not, 2 and 3 the corners of a box, -1 no point

The weights are stored in 8 bits, a scale for each channel, which makes the download a quarter as large.
"""

import hashlib
import importlib
import pathlib
import subprocess
import sys
import types

REVISION = "2b90b9f5ceec907a1c18123530e92e794ad901a4"
WEIGHTS_SHA256 = "7402e0d864fa82708a20fbd15bc84245c2f26dff0eb43a4b5b93452deb34be69"
SIDE = 1024
STOPS = 10
BAND = 32
SLICES = 32


def smaller(path):
    """The large weights in 8 bits, put back to 32 when the file is loaded."""
    import numpy as np
    import onnx
    from onnx import helper, numpy_helper

    model = onnx.load(path)
    graph, kept, back = model.graph, [], []
    used = {name: node.op_type for node in reversed(graph.node) for name in node.input}
    for tensor in graph.initializer:
        value = numpy_helper.to_array(tensor)
        if value.dtype != np.float32 or value.size < 4096 or value.ndim < 2:
            kept.append(tensor)
            continue
        kind = used.get(tensor.name)
        axis = value.ndim - 1 if kind == "MatMul" or (kind != "Conv" and value.ndim == 2) else 1 if kind == "ConvTranspose" else 0
        scale = np.abs(value).max(axis=tuple(i for i in range(value.ndim) if i != axis)) / 127
        scale[scale == 0] = 1
        along = [-1 if i == axis else 1 for i in range(value.ndim)]
        small = np.clip(np.round(value / scale.reshape(along)), -127, 127).astype(np.int8)
        kept += [numpy_helper.from_array(small, tensor.name + "_q"), numpy_helper.from_array(scale.astype(np.float32), tensor.name + "_s")]
        back.append(helper.make_node("DequantizeLinear", [tensor.name + "_q", tensor.name + "_s"], [tensor.name], axis=axis))
    nodes = back + list(graph.node)
    del graph.initializer[:], graph.node[:]
    graph.initializer.extend(kept)
    graph.node.extend(nodes)
    onnx.save(model, path)


# In a process of its own: some builds of onnx and torch do not go together.
if sys.argv[1] == "--smaller":
    smaller(sys.argv[2])
    sys.exit()

import torch  # noqa: E402
from torch.nn import functional  # noqa: E402

source, weights, out = (pathlib.Path(p) for p in sys.argv[1:])
if hashlib.sha256(weights.read_bytes()).hexdigest() != WEIGHTS_SHA256:
    sys.exit(f"{weights} is not the pinned file")
# The parts used here need neither the package's own start nor these two.
package = types.ModuleType("sam2")
package.__path__ = [str(source / "sam2")]
stubs = {"sam2": package, "tqdm": types.ModuleType("tqdm"), "iopath": types.ModuleType("iopath")}
stubs["iopath.common"] = types.ModuleType("iopath.common")
stubs["iopath.common.file_io"] = types.ModuleType("iopath.common.file_io")
stubs["iopath.common.file_io"].g_pathmgr = None
stubs["tqdm"].tqdm = None
sys.modules.update(stubs)

from sam2.modeling.backbones import hieradet  # noqa: E402
from sam2.modeling.backbones.image_encoder import FpnNeck, ImageEncoder  # noqa: E402
from sam2.modeling.position_encoding import PositionEmbeddingSine  # noqa: E402
from sam2.modeling.sam.mask_decoder import MaskDecoder  # noqa: E402
from sam2.modeling.sam.prompt_encoder import PromptEncoder  # noqa: E402
from sam2.modeling.sam.transformer import TwoWayTransformer  # noqa: E402

whole = functional.scaled_dot_product_attention


def attention(q, k, v):
    """The three blocks that look at the whole photo go through a slice of it at a time."""
    if q.shape[2] < 4096:
        return whole(q, k, v)
    k = k.transpose(-1, -2) * q.shape[-1] ** -0.5
    return torch.cat([torch.softmax(part @ k, -1) @ v for part in q.split(q.shape[2] // SLICES, 2)], 2)


hieradet.F = types.SimpleNamespace(**{**vars(functional), "scaled_dot_product_attention": attention})


class Sam(torch.nn.Module):
    """The half of SAM 2.1 tiny for single pictures, as configs/sam2.1/sam2.1_hiera_t.yaml has it."""

    def __init__(self):
        super().__init__()
        trunk = hieradet.Hiera(embed_dim=96, num_heads=1, stages=[1, 2, 7, 2], global_att_blocks=[5, 7, 9],
                               window_pos_embed_bkg_spatial_size=[7, 7])
        neck = FpnNeck(position_encoding=PositionEmbeddingSine(num_pos_feats=256), d_model=256,
                       backbone_channel_list=[768, 384, 192, 96], fpn_top_down_levels=[2, 3], fpn_interp_model="nearest")
        self.image_encoder = ImageEncoder(trunk=trunk, neck=neck, scalp=1)
        self.sam_prompt_encoder = PromptEncoder(embed_dim=256, image_embedding_size=(64, 64), input_image_size=(SIDE, SIDE),
                                                mask_in_chans=16)
        self.sam_mask_decoder = MaskDecoder(
            num_multimask_outputs=3, transformer=TwoWayTransformer(depth=2, embedding_dim=256, mlp_dim=2048, num_heads=8),
            transformer_dim=256, iou_head_depth=3, iou_head_hidden_dim=256, use_high_res_features=True,
            iou_prediction_use_sigmoid=True, pred_obj_scores=True, pred_obj_scores_mlp=True,
            use_multimask_token_for_obj_ptr=True)
        self.no_mem_embed = torch.nn.Parameter(torch.zeros(1, 1, 256))


def one(first, then):
    """Two convolutions of a single pixel as one, without the wide picture between them."""
    a, b = first.weight.data[:, :, 0, 0], then.weight.data[:, :, 0, 0]
    both = torch.nn.Conv2d(a.shape[1], b.shape[0], 1)
    both.weight.data = (b @ a)[:, :, None, None]
    both.bias.data = b @ first.bias.data + then.bias.data
    return both


class Look(torch.nn.Module):
    def __init__(self, sam):
        super().__init__()
        self.sam = sam
        convs = [m.conv for m in sam.image_encoder.neck.convs]
        self.small, self.middle = convs[0], convs[1]
        self.s1, self.s0 = one(convs[2], sam.sam_mask_decoder.conv_s1), one(convs[3], sam.sam_mask_decoder.conv_s0)

    def forward(self, x):
        trunk = self.sam.image_encoder.trunk
        x = trunk.patch_embed(x)
        x = x + trunk._get_pos_embed(x.shape[1:3])
        stages, stops = [], []
        for i, block in enumerate(trunk.blocks):
            # The first blocks look only within windows of 8 or 4 pixels, so band after band gives the same.
            x = torch.cat([block(band) for band in x.split(BAND, 1)], 1) if i < 3 else block(x)
            if i in trunk.stage_ends:
                stages.append(x.permute(0, 3, 1, 2))
            if i < STOPS:
                stops.append(x)
        up = functional.interpolate(self.small(stages[3]), scale_factor=2.0, mode="nearest")
        features = self.middle(stages[2]) + up + self.sam.no_mem_embed.reshape(1, -1, 1, 1)
        return features, self.s1(stages[1]), self.s0(stages[0]), *stops


class Find(torch.nn.Module):
    def __init__(self, sam):
        super().__init__()
        self.sam = sam
        self.register_buffer("where", sam.sam_prompt_encoder.get_dense_pe())

    def forward(self, features, s1, s0, points, labels):
        prompt = self.sam.sam_prompt_encoder
        labels = labels[..., None]
        said = prompt.pe_layer._pe_encoding((points + 0.5) / SIDE)
        said = said * (labels != -1) + prompt.not_a_point_embed.weight * (labels == -1)
        for kind, embedding in enumerate(prompt.point_embeddings):
            said = said + embedding.weight * (labels == kind)
        nothing = prompt.no_mask_embed.weight.reshape(1, -1, 1, 1).expand(1, -1, 64, 64)
        masks, scores, _, _ = self.sam.sam_mask_decoder.predict_masks(
            image_embeddings=features, image_pe=self.where, sparse_prompt_embeddings=said,
            dense_prompt_embeddings=nothing, repeat_image=False, high_res_features=[s0, s1])
        return masks, scores


def write(name, module, example, inputs, outputs, **more):
    path = out / name
    torch.onnx.export(module, example, str(path), input_names=inputs, output_names=outputs, opset_version=17, dynamo=False, **more)
    subprocess.run([sys.executable, __file__, "--smaller", str(path)], check=True)
    data = path.read_bytes()
    print(f'file = "{name}"\nsize = {len(data)}\nsha256 = "{hashlib.sha256(data).hexdigest()}"')


# torch 2.9 asks for onnxscript here, though nothing in these files uses it.
for module in ("torch.onnx._internal.torchscript_exporter.onnx_proto_utils", "torch.onnx._internal.onnx_proto_utils"):
    try:
        importlib.import_module(module)._add_onnxscript_fn = lambda model, _: model
    except ImportError:
        pass

sam = Sam().eval().requires_grad_(False)
theirs = torch.load(weights, map_location="cpu", weights_only=True)["model"]
sam.load_state_dict({name: value for name, value in theirs.items() if name in sam.state_dict()})
out.mkdir(parents=True, exist_ok=True)
seen = ["features", "s1", "s0"]
with torch.no_grad():
    write("look.onnx", Look(sam), torch.zeros(1, 3, SIDE, SIDE), ["image"], [*seen, *(f"stop{i}" for i in range(STOPS))])
    write("find.onnx", Find(sam),
          (torch.zeros(1, 256, 64, 64), torch.zeros(1, 64, 128, 128), torch.zeros(1, 32, 256, 256), torch.zeros(1, 2, 2),
           torch.tensor([[1.0, -1.0]])),
          [*seen, "points", "labels"], ["masks", "scores"], dynamic_axes={"points": {1: "n"}, "labels": {1: "n"}})
