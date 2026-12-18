#!/usr/bin/env python3
"""Inspect Meta TorchScript-mobile (.ptl) hand tracking models WITHOUT torch or BoltNN.

Usage:  python3 ptl_inspect.py <model.ptl> <out_dir>

Writes to <out_dir>:
  summary.json          module tree: attributes, ints/floats/strings, tensor shapes
  compile_specs.json    BoltNN lowered-module compile specs (input shapes, quant scale, target)
  boltnn/<path>.bin     raw BoltNN flatbuffer for each lowered module (the DSP payload)
  weights/<name>.npy    fp32 weights of XNNPACK prepacked ops (LinearOpContext / Conv2dOpContext)
  buffers/<path>.npy    plain fp32/uint8 tensors stored in data.pkl (e.g. wrist sample points)
  training_info.json    embedded _model_training_info (DPE only)
  attributes.json       decoded attributes_msgpack buffer (DPE only; needs `pip install msgpack`)

Why custom: data.pkl contains binary blobs pickled as BINUNICODE (invalid UTF-8), which
stock pickle refuses. We rewrite those opcodes to BINBYTES before unpickling, and stub
every TorchScript class so nothing from the model executes.
"""
import io, json, os, pickle, pickletools, sys, zipfile
import numpy as np

class Stub:
    name = "?"
    def __init__(self, *a, **k): self.args = a; self.state = None
    def __setstate__(self, st): self.state = st

DT = {"FloatStorage": np.float32, "ByteStorage": np.uint8, "IntStorage": np.int32,
      "LongStorage": np.int64, "HalfStorage": np.float16, "CharStorage": np.int8}

class U(pickle.Unpickler):
    def find_class(self, mod, name):
        if (mod, name) == ("torch._utils", "_rebuild_tensor_v2"):
            return lambda st, off, size, stride, *a: {"__tensor__": st, "offset": off, "shape": list(size), "stride": list(stride)}
        if (mod, name) == ("torch.jit._pickle", "restore_type_tag"):
            return lambda v, t: v
        if mod == "torch" and name.endswith("Storage"):
            return name
        if (mod, name) == ("collections", "OrderedDict"):
            import collections; return collections.OrderedDict
        return type(name, (Stub,), {"name": f"{mod}.{name}"})
    def persistent_load(self, pid):
        return {"__storage__": pid[1], "key": pid[2], "numel": pid[4]}

def _patch(b):
    b = bytearray(b); i = 0; c2o = pickletools.code2op
    while i < len(b):
        op = c2o[chr(b[i])]; a = op.arg; p = i; i += 1
        if a is None:
            if op.name == "STOP": break
            continue
        n = a.n
        if n >= 0: i += n
        elif n == pickletools.UP_TO_NEWLINE:
            i = b.index(b"\n", i) + 1
            if op.name in ("GLOBAL", "INST"): i = b.index(b"\n", i) + 1
        elif n == pickletools.TAKEN_FROM_ARGUMENT1: i += 1 + b[i]
        elif n == pickletools.TAKEN_FROM_ARGUMENT4: i += 4 + int.from_bytes(b[i:i+4], "little", signed=True)
        elif n == pickletools.TAKEN_FROM_ARGUMENT4U:
            L = int.from_bytes(b[i:i+4], "little")
            if op.name == "BINUNICODE":
                try: bytes(b[i+4:i+4+L]).decode("utf-8")
                except UnicodeDecodeError: b[p] = ord("B")
            i += 4 + L
        elif n == pickletools.TAKEN_FROM_ARGUMENT8U: i += 8 + int.from_bytes(b[i:i+8], "little")
        else: raise ValueError(op.name)
    return bytes(b)

def unpickle(raw): return U(io.BytesIO(_patch(raw)), encoding="latin1").load()

def main(ptl, out):
    z = zipfile.ZipFile(ptl); names = z.namelist()
    root = names[0].split("/")[0]
    rd = lambda n: z.read(f"{root}/{n}")
    os.makedirs(out, exist_ok=True)
    def tensor(t, folder):
        st = t["__tensor__"]; dt = DT.get(st["__storage__"])
        if dt is None: return None
        path = f"{root}/{folder}/{st['key']}"
        if path not in names: path += ".storage" if not path.endswith(".storage") else ""
        if path not in names: return None
        arr = np.frombuffer(z.read(path), dtype=dt)
        n = int(np.prod(t["shape"])) if t["shape"] else 1
        return arr[t["offset"]:t["offset"] + n].reshape(t["shape"]) if n else arr[:0]
    specs = {}; summary = {}
    def walk(o, path, node):
        if isinstance(o, Stub):
            node["__class__"] = type(o).name
            st = o.state
            if "LoweredModule" in type(o).name and isinstance(st, (tuple, list)):
                spec, proc = st[0], st[1]
                specs[path] = json.loads(json.dumps(spec, default=str))
                fb = proc.get("flatbuffer") if isinstance(proc, dict) else None
                if isinstance(fb, (bytes, str)):
                    fb = fb if isinstance(fb, bytes) else fb.encode("latin1")
                    os.makedirs(f"{out}/boltnn", exist_ok=True)
                    fn = f"{out}/boltnn/{path.strip('.').replace('.', '_') or 'root'}.bin"
                    open(fn, "wb").write(fb); node["__boltnn_blob__"] = os.path.basename(fn) + f" ({len(fb)} B)"
                return
            if isinstance(st, dict):
                for k, v in st.items():
                    if k == "_model_training_info" and isinstance(v, str):
                        open(f"{out}/training_info.json", "w").write(json.dumps(json.loads(v), indent=1)); node[k] = "-> training_info.json"; continue
                    sub = {}; r = walk(v, f"{path}.{k}", sub)
                    node[k] = sub if sub else r
            return
        if isinstance(o, dict) and "__tensor__" in o:
            a = tensor(o, "data")
            if a is not None:
                os.makedirs(f"{out}/buffers", exist_ok=True)
                np.save(f"{out}/buffers/{path.strip('.').replace('.', '_')}.npy", a)
                if path.endswith("attributes_msgpack"):
                    try:
                        import msgpack
                        open(f"{out}/attributes.json", "w").write(json.dumps(msgpack.unpackb(a.tobytes(), raw=False, strict_map_key=False), indent=1, default=str))
                    except Exception as e: print("attributes_msgpack:", e)
            return f"tensor{o['shape']} {o['__tensor__']['__storage__']}"
        if isinstance(o, (bytes,)) and len(o) > 256: return f"<bytes {len(o)}>"
        if isinstance(o, str) and len(o) > 2000: return f"<str {len(o)}>"
        if isinstance(o, (list, tuple)):
            return [walk(x, f"{path}[{i}]", {}) for i, x in enumerate(o)][:64]
        if isinstance(o, dict): return {str(k): walk(v, f"{path}.{k}", {}) for k, v in o.items()}
        return o
    walk(unpickle(rd("data.pkl")), "", summary)
    # XNNPACK prepacked constants (fp32 weights survive as the op-context state)
    if f"{root}/constants.pkl" in names:
        consts = unpickle(rd("constants.pkl"))
        clist = []
        for i, c in enumerate(consts if isinstance(consts, tuple) else ()):
            if isinstance(c, Stub) and isinstance(c.state, (tuple, list)):
                ent = {"index": i, "op": type(c).name.split(".")[-1]}
                for j, part in zip(("weight", "bias"), c.state[:2]):
                    if isinstance(part, dict) and "__tensor__" in part:
                        a = tensor(part, "constants")
                        if a is not None:
                            os.makedirs(f"{out}/weights", exist_ok=True)
                            np.save(f"{out}/weights/c{i}_{j}.npy", a); ent[j] = list(a.shape)
                ent["conv_params"] = [s.args[0] if isinstance(s, Stub) and s.args else s for s in c.state[2:]] if len(c.state) > 2 else None
                clist.append(ent)
            elif isinstance(c, dict) and "__tensor__" in c:
                a = tensor(c, "constants")
                if a is not None:
                    os.makedirs(f"{out}/weights", exist_ok=True); np.save(f"{out}/weights/c{i}.npy", a)
                clist.append({"index": i, "tensor": c["shape"]})
        summary["__constants__"] = json.loads(json.dumps(clist, default=str))
    for n in names:
        if n.endswith("producer_info.json") or n.endswith("model_version_metadata"):
            summary.setdefault("__extra__", {})[n.split("/")[-1]] = z.read(n).decode("utf-8", "replace")
    json.dump(summary, open(f"{out}/summary.json", "w"), indent=1, default=str)
    json.dump(specs, open(f"{out}/compile_specs.json", "w"), indent=1, default=str)
    print(f"{ptl}: {len(specs)} BoltNN module(s), outputs in {out}")

if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
