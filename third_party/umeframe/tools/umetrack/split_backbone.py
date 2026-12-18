# Splits the hand models into their image backbone (the convolutions that read each camera crop: most of the work)
# and the rest ("head"), so the backbone can run in ncnn, ~2x faster in 8 bits than ONNX Runtime on the Frame's cores
# (umetrack_backbone in handtracking.conf). The installers run it on the PC after building the models;
# frame_install.sh then makes the 8-bit backbones on the Frame with ncnn2int8.
#
# Usage: split_backbone.py <models_dir>
# Splits whichever of these it finds there, writing next to them:
#   - the tracking networks <name>_{2view,1view}.onnx (name fwdpe: Meta's, umetrack: UmeTrack's), which share one
#     backbone (checked: identical weights): <name>_backbone.*, <name>_{2view,1view}_head.onnx (float heads), with
#     the 8-bit scales from <name>_2view_int8.onnx;
#   - Meta's hand detector det_v81_int8.onnx: det_v81_backbone.*, det_v81_head.onnx (its 8-bit head), backbone
#     weights and scales from the int8 model itself (the float one isn't kept on the PC);
# where <x>_backbone.ncnn.param / .bin is the backbone for ncnn (float weights; one camera crop in, CxHxW out),
# <x>_backbone.table the int8 scales for ncnn2int8, and a head the rest of the network with the backbone's output as
# an extra input "backbone_features".
import os
import struct
import sys

import numpy as np
import onnx
import onnx.shape_inference
from onnx import numpy_helper
from onnx.utils import Extractor

FEATURES = "backbone_features"
TRUNK_OPS = {"Conv", "Relu", "Add", "MaxPool"}


def consts(m):
    c = {t.name: numpy_helper.to_array(t) for t in m.graph.initializer}
    for n in m.graph.node:
        if n.op_type == "Constant":
            c[n.output[0]] = numpy_helper.to_array(n.attribute[0].t)
    return c


def backbone_nodes(m):
    """The backbone: from the Reshape that makes "images" one camera crop per row, every Conv / Relu / Add / MaxPool fed
    only by it, up to the first other operation."""
    start = next((n.output[0] for n in m.graph.node if n.op_type == "Reshape" and n.input[0] == "images"), None)
    if start is None:
        sys.exit('no Reshape of "images" in the model')
    c = consts(m)
    have, nodes = {start}, []
    for n in m.graph.node:  # ONNX nodes are in order: inputs before their users
        ins = [i for i in n.input if i]
        if n.op_type in TRUNK_OPS and any(i in have for i in ins) and all(i in have or i in c for i in ins):
            nodes.append(n)
            have.update(n.output)
    users = {}
    for n in m.graph.node:
        for i in n.input:
            users.setdefault(i, []).append(n)
    inside = {id(n) for n in nodes}
    outs = [o for n in nodes for o in n.output if any(id(u) not in inside for u in users.get(o, []))]
    if not nodes or len(outs) != 1:
        sys.exit(f"backbone must have one output, found {outs}")
    return nodes, start, outs[0], users


def dequantized(m):
    """An int8 (QDQ) model as float: its 8-bit weights and biases turned back into floats and the activations'
    quantize/dequantize pairs taken out. The weights are exactly what the int8 model computes with, so ncnn2int8 gets
    the same 8-bit weights back."""
    c = consts(m)
    g = m.graph
    by_out = {o: n for n in g.node for o in n.output}
    rename, keep, floats = {}, [], []
    for n in g.node:
        if n.op_type == "DequantizeLinear" and n.input[0] in c:
            x = c[n.input[0]].astype(np.float32)
            s = c[n.input[1]].astype(np.float32)
            zp = c[n.input[2]].astype(np.float32) if len(n.input) > 2 and n.input[2] else np.float32(0)
            if s.ndim == 1 and s.size > 1:  # per channel
                shape = [1] * x.ndim
                shape[attr(n, "axis", 1) if x.ndim > 1 else 0] = -1
                s, zp = s.reshape(shape), (zp.reshape(shape) if np.ndim(zp) else zp)
            floats.append(numpy_helper.from_array(((x - zp) * s).astype(np.float32), n.output[0]))
        elif n.op_type == "DequantizeLinear" and n.input[0] in by_out and by_out[n.input[0]].op_type == "QuantizeLinear":
            rename[n.output[0]] = by_out[n.input[0]].input[0]
        elif n.op_type != "QuantizeLinear":
            keep.append(n)
    for n in keep:
        n.input[:] = [rename.get(i, i) for i in n.input]
    del g.node[:]
    g.node.extend(keep)
    g.initializer.extend(floats)
    return m


def attr(n, name, default):
    for a in n.attribute:
        if a.name == name:
            return list(a.ints) if a.ints else a.i
    return default


def write_ncnn(m, path):
    """Backbone -> ncnn param/bin. Supports what the backbone uses: Conv (+Relu fused), Relu, Add, MaxPool."""
    nodes, x_in, x_out, users = backbone_nodes(m)
    c = consts(m)
    layers, weights = [], bytearray()
    blob = {x_in: "in0", x_out: "out0"}
    name = lambda t: blob.setdefault(t, "b%d" % len(blob))
    fused = set()
    for n in nodes:
        if n.op_type == "Conv":
            if attr(n, "group", 1) != 1 or attr(n, "dilations", [1, 1]) != [1, 1]:
                sys.exit(f"{n.name}: grouped/dilated convolutions aren't supported")
            w = c[n.input[1]].astype(np.float32)
            b = c[n.input[2]].astype(np.float32) if len(n.input) > 2 and n.input[2] else None
            kh, kw = w.shape[2], w.shape[3]
            sh, sw = attr(n, "strides", [1, 1])
            pt, pl, pb, pr = attr(n, "pads", [0, 0, 0, 0])
            out, act = n.output[0], 0
            u = users.get(out, [])
            if len(u) == 1 and u[0].op_type == "Relu" and out != x_out:
                out, act = u[0].output[0], 1
                fused.add(u[0].name)
            p = (f"0={w.shape[0]} 1={kw} 11={kh} 3={sw} 13={sh} 4={pl} 15={pr} 14={pt} 16={pb} "
                 f"5={1 if b is not None else 0} 6={w.size}" + (" 9=1" if act else ""))
            layers.append(["Convolution", n.name, [n.input[0]], [out], p])
            weights += struct.pack("<I", 0) + w.tobytes()  # 0 = plain float32 weights follow
            if b is not None:
                weights += b.tobytes()
        elif n.op_type == "Relu":
            if n.name not in fused:
                layers.append(["ReLU", n.name, [n.input[0]], [n.output[0]], ""])
        elif n.op_type == "Add":
            layers.append(["BinaryOp", n.name, list(n.input), [n.output[0]], "0=0"])
        elif n.op_type == "MaxPool":
            if attr(n, "ceil_mode", 0) or attr(n, "pads", [0, 0, 0, 0]) != [0, 0, 0, 0]:
                sys.exit(f"{n.name}: only unpadded floor-mode max pooling is supported")
            kh, kw = attr(n, "kernel_shape", [2, 2])
            sh, sw = attr(n, "strides", [1, 1])
            layers.append(["Pooling", n.name, [n.input[0]], [n.output[0]],
                           f"0=0 1={kw} 11={kh} 2={sw} 12={sh} 3=0 5=1"])
        else:
            sys.exit(f"{n.name}: {n.op_type} isn't supported in the backbone")
    # A blob used by several layers goes through a Split (ncnn: one consumer per blob).
    consumers = {}
    for L in layers:
        for t in L[2]:
            consumers.setdefault(t, []).append(L)
    out_layers = [["Input", "input", [], [x_in], ""]]
    for L in layers:
        out_layers.append(L)
        for t in L[3]:
            if len(consumers.get(t, [])) > 1:
                parts = [f"{t}#{k}" for k in range(len(consumers[t]))]
                out_layers.append(["Split", f"split_{name(t)}", [t], parts, ""])
                for k, C in enumerate(consumers[t]):
                    C[2] = [parts[k] if i == t else i for i in C[2]]
    blobs = {t for L in out_layers for t in L[3]}
    lines = ["7767517", f"{len(out_layers)} {len(blobs)}"]
    for kind, lname, ins, outs, p in out_layers:
        lines.append(f"{kind:<16} {lname.strip('/').replace('/', '_'):<24} {len(ins)} {len(outs)} "
                     + " ".join(name(t) for t in ins + outs) + (" " + p if p else ""))
    open(path + ".ncnn.param", "w").write("\n".join(lines) + "\n")
    open(path + ".ncnn.bin", "wb").write(bytes(weights))
    return [n for n in nodes if n.op_type == "Conv"]


def write_table(convs, fc, int8_path, path):
    """ncnn2int8 scales for the convolutions the int8 model quantized (the others stay float in ncnn too): per output
    channel for the weights (127 / max |w|, from the float weights `fc`), per layer for its input blob (127 / the
    largest value the int8 model's quantizer for that input can represent)."""
    q = onnx.load(int8_path)
    c = consts(q)
    by_out = {o: n for n in q.graph.node for o in n.output}
    by_name = {n.name: n for n in q.graph.node}
    weight_lines, input_lines = [], []
    for conv in convs:
        qn = by_name.get(conv.name)
        dq = by_out.get(qn.input[0]) if qn is not None else None
        if dq is None or dq.op_type != "DequantizeLinear":
            continue
        lname = conv.name.strip("/").replace("/", "_")
        w = fc[conv.input[1]]
        wmax = np.maximum(np.abs(w).reshape(w.shape[0], -1).max(axis=1), 1e-12)
        weight_lines.append(f"{lname}_param_0 " + " ".join("%g" % s for s in 127.0 / wmax))
        scale = float(c[dq.input[1]])
        zp = c[dq.input[2]] if len(dq.input) > 2 else np.uint8(0)
        lo, hi = (-128, 127) if zp.dtype == np.int8 else (0, 255)
        lo, hi = lo - int(zp), hi - int(zp)
        input_lines.append(f"{lname} %g" % (127.0 / (max(abs(lo), abs(hi)) * scale)))
    if not weight_lines:
        sys.exit(f"{int8_path}: no quantized backbone convolutions")
    open(path + ".table", "w").write("\n".join(weight_lines + input_lines) + "\n")
    return len(weight_lines)


def write_head(m, path, x_out):
    """The model without its backbone: the backbone's output becomes the input "backbone_features"."""
    g = m.graph
    sizes = {v.name: [x.dim_param for x in v.type.tensor_type.shape.dim] for v in list(g.input) + list(g.output)}
    for i in g.input:  # concrete sizes for shape inference only; the saved head keeps the original inputs
        for d in i.type.tensor_type.shape.dim:
            if d.dim_param:
                d.dim_value = 2
    inferred = onnx.shape_inference.infer_shapes(m, data_prop=True)
    head = Extractor(inferred).extract_model([i.name for i in g.input] + [x_out], [o.name for o in g.output])
    used = {i for n in head.graph.node for i in n.input}
    keep = [i for i in head.graph.input if i.name in used]
    del head.graph.input[:]
    head.graph.input.extend(keep)
    for n in head.graph.node:
        n.input[:] = [FEATURES if i == x_out else i for i in n.input]
    for i in head.graph.input:
        if i.name == x_out:
            i.name = FEATURES
            first = i.type.tensor_type.shape.dim[0]
            first.ClearField("dim_value")
            first.dim_param = "crops"
    # Back to the original symbolic sizes ("hands"...), inputs and outputs: a fixed batch size left in an output makes
    # ONNX Runtime log a warning on every run with another one.
    for v in list(head.graph.input) + list(head.graph.output):
        for d, orig in zip(v.type.tensor_type.shape.dim, sizes.get(v.name, [])):
            if orig:
                d.ClearField("dim_value")
                d.dim_param = orig
    del head.graph.value_info[:]
    onnx.checker.check_model(head)
    onnx.save(head, path)


def split_tracking(d, nm):
    """<nm>_{2view,1view}.onnx: one shared backbone, a float head each, 8-bit scales from <nm>_2view_int8.onnx."""
    ref = None
    for part in ("2view", "1view"):
        src = os.path.join(d, f"{nm}_{part}.onnx")
        if not os.path.exists(src):
            continue
        m = onnx.load(src)
        nodes, _, x_out, _ = backbone_nodes(m)
        w = [consts(m)[n.input[1]] for n in nodes if n.op_type == "Conv"]
        if ref is None:
            ref = w
            convs = write_ncnn(m, os.path.join(d, f"{nm}_backbone"))
            q = os.path.join(d, f"{nm}_{part}_int8.onnx")
            if os.path.exists(q):
                n8 = write_table(convs, consts(m), q, os.path.join(d, f"{nm}_backbone"))
                print(f"{nm}_backbone: 8-bit scales for {n8} of {len(convs)} convolutions (as {os.path.basename(q)})")
        elif len(w) != len(ref) or any(not np.array_equal(a, b) for a, b in zip(w, ref)):
            sys.exit(f"{src}: its backbone differs from the {nm}_2view one")
        write_head(m, os.path.join(d, f"{nm}_{part}_head.onnx"), x_out)
        print(f"{nm}_{part}: head written")
    print(f"{nm}_backbone: {len(ref)} convolutions -> ncnn")


def split_detector(d, nm):
    """<nm>_int8.onnx alone: backbone weights and scales from it, and its own 8-bit head."""
    q = os.path.join(d, f"{nm}_int8.onnx")
    m = dequantized(onnx.load(q))
    _, _, x_out, _ = backbone_nodes(m)
    convs = write_ncnn(m, os.path.join(d, f"{nm}_backbone"))
    n8 = write_table(convs, consts(m), q, os.path.join(d, f"{nm}_backbone"))
    write_head(onnx.load(q), os.path.join(d, f"{nm}_head.onnx"), x_out)
    print(f"{nm}: backbone {len(convs)} convolutions -> ncnn ({n8} with 8-bit scales), head written")


if __name__ == "__main__":
    d = sys.argv[1] if len(sys.argv) > 1 else "."
    done = 0
    for nm in ("fwdpe", "umetrack"):
        if os.path.exists(os.path.join(d, f"{nm}_2view.onnx")):
            split_tracking(d, nm)
            done += 1
    if os.path.exists(os.path.join(d, "det_v81_int8.onnx")):
        split_detector(d, "det_v81")
        done += 1
    if not done:
        sys.exit(f"no models to split in {d}")
