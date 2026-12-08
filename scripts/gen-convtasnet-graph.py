#!/usr/bin/env python3
# The network's structure is transcribed from Asteroid 0.4.0, asteroid/models/conv_tasnet.py,
# asteroid/models/base_models.py (BaseEncoderMaskerDecoder), asteroid/masknn/convolutional.py (TDConvNet,
# Conv1DBlock), asteroid/masknn/norms.py (GlobLN) and asteroid_filterbanks (FreeFB, Encoder, Decoder),
# Copyright (c) 2019 Pariente Manuel, licensed under the MIT License (LICENSES/MIT-asteroid.txt);
# modified: rewritten as ONNX graph construction for Montage.
"""Generates src/media/convtasnet-libri2mix-16k.onnx: Conv-TasNet (Luo and Mesgarani, 2019) as Asteroid builds it,
with the settings of Joris Cosentino's Libri2Mix model (16 kHz, two speakers; trained on Libri2Mix's sep_clean task,
whose speech is LibriSpeech's, CC BY 4.0), as an ONNX graph without its weights. Each weight is external data naming
its bytes inside the author's own checkpoint (pytorch_model.bin from
https://huggingface.co/JorisCos/ConvTasNet_Libri2Mix_sepclean_16k, a PyTorch zip whose tensors are stored
uncompressed), which Montage downloads, so the weights come only from their author:

  python3 scripts/gen-convtasnet-graph.py <pytorch_model.bin> src/media/convtasnet-libri2mix-16k.onnx

Needs Python's standard library only: the checkpoint's pickle is read without PyTorch and the ONNX protobuf is
written by hand (opset 17, IR version 8). The network:

  input  "mixture" [N, 1, L]: N stretches of 16 kHz mono sound, L = 32 + 16 k samples
  output "sources" [N, 2, L]: each stretch's two speakers

  encoder   a free 512-filter bank of 32 taps every 16 samples (no activation)
  masker    global layer norm, a 1x1 bottleneck to 128 channels, then 3 repeats of 8 blocks (dilations 1 to 128):
            1x1 to 512, PReLU, global layer norm, a depthwise 3-tap dilated convolution, PReLU, global layer norm, and
            1x1 convolutions back to 128 (added to the input) and to the 128-channel skip path (summed over blocks);
            PReLU on the skips, a 1x1 to 2 x 512 and ReLU: a mask per speaker
  decoder   each masked representation through the transposed 512-filter bank (32 taps every 16 samples)
"""
import collections
import os
import pickle
import struct
import sys
import zipfile

N_FILTERS, KERNEL, STRIDE = 512, 32, 16
BN, HID, SKIP, P, BLOCKS, REPEATS, N_SRC = 128, 512, 128, 3, 8, 3, 2
GLN_EPS = 1e-8  # asteroid.masknn.norms.EPS

FLOAT, INT64 = 1, 7  # TensorProto.DataType
ATTR_FLOAT, ATTR_INT, ATTR_INTS = 1, 2, 7  # AttributeProto.AttributeType


# --- the checkpoint: a PyTorch zip; its pickle read without PyTorch ---

class Stub:
    def __init__(self, *a, **k):
        pass

    def __setstate__(self, state):
        pass

    def __call__(self, *a, **k):
        return Stub()


class Tensor:
    def __init__(self, storage, offset, size, stride):
        self.storage, self.offset, self.size, self.stride = storage, offset, tuple(size), tuple(stride)


def rebuild_tensor(storage, offset, size, stride, *rest):
    return Tensor(storage, offset, size, stride)


class Reader(pickle.Unpickler):
    def find_class(self, module, name):
        if module == "torch._utils" and name in ("_rebuild_tensor_v2", "_rebuild_tensor"):
            return rebuild_tensor
        if module == "collections" and name == "OrderedDict":
            return collections.OrderedDict
        if module == "torch" and name.endswith("Storage"):
            return name
        if module == "builtins" and name in ("set", "frozenset", "slice", "tuple", "list", "dict"):
            import builtins
            return getattr(builtins, name)
        return Stub  # (nothing else is called: the pickle is read as data, never run)

    def persistent_load(self, pid):
        # ("storage", storage type, key, location, numel)
        assert pid[0] == "storage", pid
        kind = pid[1] if isinstance(pid[1], str) else getattr(pid[1], "__name__", str(pid[1]))
        return {"type": kind, "key": str(pid[2]), "numel": pid[4]}


def read_checkpoint(path):
    z = zipfile.ZipFile(path)
    pkl = next(n for n in z.namelist() if n.endswith("/data.pkl") or n == "data.pkl")
    prefix = pkl[: -len("data.pkl")]
    ckpt = Reader(z.open(pkl)).load()
    raw = open(path, "rb")
    offsets = {}
    for info in z.infolist():
        if info.filename.startswith(prefix + "data/"):
            assert info.compress_type == zipfile.ZIP_STORED, info.filename
            raw.seek(info.header_offset)
            header = raw.read(30)
            assert header[:4] == b"PK\x03\x04", info.filename
            name_len, extra_len = struct.unpack_from("<HH", header, 26)
            offsets[info.filename[len(prefix) + 5:]] = (info.header_offset + 30 + name_len + extra_len, info.file_size)
    return ckpt, offsets


# --- protobuf, by hand (only what an ONNX model needs) ---

def varint(n):
    n &= (1 << 64) - 1  # (negative int64 as two's complement)
    out = bytearray()
    while True:
        b = n & 0x7F
        n >>= 7
        if n:
            out.append(b | 0x80)
        else:
            out.append(b)
            return bytes(out)


def key(field, wire):
    return varint(field << 3 | wire)


def f_int(field, n):
    return key(field, 0) + varint(n)


def f_bytes(field, data):
    if isinstance(data, str):
        data = data.encode()
    return key(field, 2) + varint(len(data)) + data


def f_float(field, x):
    return key(field, 5) + struct.pack("<f", x)


def f_packed_int64(field, values):
    return f_bytes(field, b"".join(varint(v) for v in values))


def attribute(name, value):
    a = f_bytes(1, name)
    if isinstance(value, float):
        return a + f_float(2, value) + f_int(20, ATTR_FLOAT)
    if isinstance(value, int):
        return a + f_int(3, value) + f_int(20, ATTR_INT)
    return a + b"".join(f_int(8, v) for v in value) + f_int(20, ATTR_INTS)  # (ints, unpacked as ONNX writes them)


def node(op, inputs, outputs, name, **attrs):
    n = b"".join(f_bytes(1, i) for i in inputs) + b"".join(f_bytes(2, o) for o in outputs) + f_bytes(3, name) + f_bytes(4, op)
    return n + b"".join(f_bytes(5, attribute(k, v)) for k, v in sorted(attrs.items()))


def tensor_int64(name, values, dims):
    return b"".join(f_int(1, d) for d in dims) + f_int(2, INT64) + f_packed_int64(7, values) + f_bytes(8, name)


def tensor_external(name, dims, location, offset, length):
    entry = lambda k, v: f_bytes(13, f_bytes(1, k) + f_bytes(2, v))
    return (b"".join(f_int(1, d) for d in dims) + f_int(2, FLOAT) + f_bytes(8, name) + entry("location", location) +
            entry("offset", str(offset)) + entry("length", str(length)) + f_int(14, 1))  # data_location EXTERNAL


def value_info(name, dims):
    shape = b"".join(f_bytes(1, f_bytes(2, d) if isinstance(d, str) else f_int(1, d)) for d in dims)
    tensor_type = f_int(1, FLOAT) + f_bytes(2, shape)
    return f_bytes(1, name) + f_bytes(2, f_bytes(1, tensor_type))


# --- the graph ---

class Graph:
    def __init__(self, state, offsets, location):
        self.state, self.offsets, self.location = state, offsets, location
        self.nodes, self.inits, self.n, self.used = [], [], 0, set()

    def name(self, prefix):
        self.n += 1
        return f"{prefix}_{self.n}"

    def op(self, kind, inputs, **attrs):
        out = self.name(kind.lower())
        self.nodes.append(node(kind, inputs, [out], out + "_node", **attrs))
        return out

    def const(self, values):
        name = self.name("const")
        self.inits.append(tensor_int64(name, values, [len(values)]))
        return name

    def weight(self, key, shape):
        """A float tensor of the checkpoint, read in place."""
        t = self.state[key]
        assert t.storage["type"] == "FloatStorage", key
        assert t.size == tuple(shape), (key, t.size, shape)
        expect = tuple(_prod(t.size[i + 1:]) for i in range(len(t.size)))
        assert t.stride == expect or _prod(t.size) == 1, (key, t.stride, expect)  # contiguous
        start, stored = self.offsets[t.storage["key"]]
        numel = _prod(t.size)
        assert (t.offset + numel) * 4 <= stored, key
        if key not in self.used:
            self.used.add(key)
            self.inits.append(tensor_external(key, t.size, self.location, start + 4 * t.offset, 4 * numel))
        return key

    def conv(self, x, base, c_out, c_in, k, **attrs):
        return self.op("Conv", [x, self.weight(base + ".weight", (c_out, c_in, k)), self.weight(base + ".bias", (c_out,))], **attrs)

    def prelu(self, x, base):
        return self.op("PRelu", [x, self.weight(base + ".weight", (1,))])

    def gln(self, x, base, width):
        """GlobLN: normalised over channels and time together, then a gain and bias per channel."""
        mean = self.op("ReduceMean", [x], axes=[1, 2], keepdims=1)
        d = self.op("Sub", [x, mean])
        var = self.op("ReduceMean", [self.op("Mul", [d, d])], axes=[1, 2], keepdims=1)
        eps = self.name("eps")
        self.inits.append(f_int(2, FLOAT) + f_bytes(4, struct.pack("<f", GLN_EPS)) + f_bytes(8, eps))  # (a scalar)
        y = self.op("Div", [d, self.op("Sqrt", [self.op("Add", [var, eps])])])
        gamma = self.op("Reshape", [self.weight(base + ".gamma", (width,)), self.const([width, 1])])
        beta = self.op("Reshape", [self.weight(base + ".beta", (width,)), self.const([width, 1])])
        return self.op("Add", [self.op("Mul", [y, gamma]), beta])


def _prod(xs):
    p = 1
    for x in xs:
        p *= x
    return p


def build(state, offsets, location):
    g = Graph(state, offsets, location)
    return build_into(g)


def build_into(g):
    w = g.op("Conv", ["mixture", g.weight("encoder.filterbank._filters", (N_FILTERS, 1, KERNEL))], strides=[STRIDE])  # [N, 512, F]
    x = g.gln(w, "masker.bottleneck.0", N_FILTERS)
    x = g.conv(x, "masker.bottleneck.1", BN, N_FILTERS, 1)
    skips = None
    for i in range(REPEATS * BLOCKS):
        base = f"masker.TCN.{i}"
        dilation = 2 ** (i % BLOCKS)
        h = g.conv(x, base + ".shared_block.0", HID, BN, 1)
        h = g.gln(g.prelu(h, base + ".shared_block.1"), base + ".shared_block.2", HID)
        h = g.conv(h, base + ".shared_block.3", HID, 1, P, group=HID, dilations=[dilation],
                   pads=[(P - 1) * dilation // 2, (P - 1) * dilation // 2])
        h = g.gln(g.prelu(h, base + ".shared_block.4"), base + ".shared_block.5", HID)
        x = g.op("Add", [x, g.conv(h, base + ".res_conv", BN, HID, 1)])
        s = g.conv(h, base + ".skip_conv", SKIP, HID, 1)
        skips = s if skips is None else g.op("Add", [skips, s])
    score = g.conv(g.prelu(skips, "masker.mask_net.0"), "masker.mask_net.1", N_SRC * N_FILTERS, SKIP, 1)  # [N, 1024, F]
    shape = g.op("Shape", [w])                                                         # [N, 512, F]
    n = g.op("Slice", [shape, g.const([0]), g.const([1])])
    frames = g.op("Slice", [shape, g.const([2]), g.const([3])])
    masks = g.op("Relu", [g.op("Reshape", [score, g.op("Concat", [n, g.const([N_SRC, N_FILTERS]), frames], axis=0)])])
    masked = g.op("Mul", [masks, g.op("Unsqueeze", [w, g.const([1])])])               # [N, 2, 512, F]
    masked = g.op("Reshape", [masked, g.op("Concat", [g.const([-1, N_FILTERS]), frames], axis=0)])
    dec = g.op("ConvTranspose", [masked, g.weight("decoder.filterbank._filters", (N_FILTERS, 1, KERNEL))], strides=[STRIDE])
    out = g.op("Reshape", [dec, g.op("Concat", [n, g.const([N_SRC, -1])], axis=0)])
    g.nodes.append(node("Identity", [out], ["sources"], "sources_node"))

    graph = (b"".join(f_bytes(1, n) for n in g.nodes) + f_bytes(2, "conv-tasnet") + b"".join(f_bytes(5, t) for t in g.inits) +
             f_bytes(11, value_info("mixture", ["N", 1, "L"])) + f_bytes(12, value_info("sources", ["N", N_SRC, "L"])))
    model = f_int(1, 8) + f_bytes(2, "montage gen-convtasnet-graph.py") + f_bytes(7, graph) + f_bytes(8, f_bytes(1, "") + f_int(2, 17))
    return model, len(g.nodes), len(g.inits)


def model_keys(state, offsets):
    g = Graph(state, offsets, "")
    _ = build_into(g)
    return g.used


def main():
    ckpt, out = sys.argv[1], sys.argv[2]
    data, offsets = read_checkpoint(ckpt)
    args = data["model_args"]
    for k, v in (("n_filters", N_FILTERS), ("kernel_size", KERNEL), ("stride", STRIDE), ("bn_chan", BN), ("hid_chan", HID),
                 ("skip_chan", SKIP), ("conv_kernel_size", P), ("n_blocks", BLOCKS), ("n_repeats", REPEATS), ("n_src", N_SRC),
                 ("norm_type", "gLN"), ("mask_act", "relu"), ("fb_name", "FreeFB"), ("encoder_activation", None)):
        assert args[k] == v, (k, args[k], v)
    state = data["state_dict"]
    model, nodes, inits = build(state, offsets, os.path.basename(ckpt))
    unused = [k for k in state if k not in model_keys(state, offsets)]
    assert not unused, unused  # every tensor of the checkpoint is in the graph
    with open(out, "wb") as f:
        f.write(model)
    print(f"{out}: {nodes} nodes, {inits} initializers, every one of the checkpoint's {len(state)} tensors used")


if __name__ == "__main__":
    main()
