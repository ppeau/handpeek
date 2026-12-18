#!/usr/bin/env python3
"""Turn a rigged hand model (glTF, e.g. from `assimp export model.fbx model.gltf -fgltf2`) into a C++ header for
fht_handview: vertices (meters), normals, UVs, a wrist fade, skin weights moved onto the OpenXR hand joints, the rig's
joints in its modeled pose, and optionally the color texture (JPEG bytes, decoded at run time).

    python3 -I tools/convert_hand_model.py --rig ultraleap --name generic_hand --fade 0.01,0.04 \\
        hand.gltf tools/hand_models/generic_hand.h
    python3 -I tools/convert_hand_model.py --rig valve --name vr_glove --texture vr_glove_color.jpg \\
        vr_glove_model.gltf tools/hand_models/vr_glove.h
    python3 -I tools/convert_hand_model.py --rig valve --name vr_glove_slim --texture-from vr_glove \
        vr_glove_left_model_slim.gltf tools/hand_models/vr_glove_slim.h

Rigs (skin joint names -> OpenXR joints):
  ultraleap  Wrist, Elbow (onto the wrist), thumb_meta/a/b/end, <finger>_meta/a/b/c/end
  valve      Root and wrist_<l|r> (onto the wrist), finger_thumb_0/1/2/<l|r>_end,
             finger_<finger>_meta/0/1/2/<l|r>_end, finger_<finger>_<l|r>_aux (onto that finger's last joint)
Units: centimeters are noticed (wrist to middle knuckle over 1) and turned into meters. Which hand the model is
(left or right) is worked out from where its thumb sits.

--fade a,b: the mesh fades out down the wrist, fully shown up to a meters below the wrist, gone from b (and the
triangles past b removed). Without it nothing fades (gloves keep their cuff).
"""
import argparse
import io
import json
import os
import re

import numpy as np

FINGERS = (("index", 6), ("middle", 11), ("ring", 16), ("pinky", 21))


def ultraleap(name):
    m = {"Wrist": 1, "Elbow": 1, "thumb_meta": 2, "thumb_a": 3, "thumb_b": 4, "thumb_end": 5}
    for f, base in FINGERS:
        for k, s in enumerate(("meta", "a", "b", "c", "end")):
            m[f"{f}_{s}"] = base + k
    return m.get(name)


def valve(name):
    n = re.sub(r"_[lr](?=_end$|_aux$|$)", "", name)  # finger_index_l_end -> finger_index_end, wrist_l -> wrist
    if n in ("Root", "wrist"):
        return 1
    m = {"finger_thumb_0": 2, "finger_thumb_1": 3, "finger_thumb_2": 4, "finger_thumb_end": 5, "finger_thumb_aux": 4}
    for f, base in FINGERS:
        m[f"finger_{f}_meta"] = base
        for k in range(3):
            m[f"finger_{f}_{k}"] = base + 1 + k
        m[f"finger_{f}_end"] = base + 4
        m[f"finger_{f}_aux"] = base + 3
    return m.get(n)


RIGS = {"ultraleap": ultraleap, "valve": valve}


def fl(x):
    """A C++ float literal, short (0.5f, 1.f, 2e-05f)."""
    t = f"{x:.6g}"
    if "." not in t and "e" not in t:
        t += "."
    return t + "f"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--rig", choices=RIGS, required=True)
    ap.add_argument("--name", required=True, help="C++ namespace")
    ap.add_argument("--fade", help="a,b in meters below the wrist")
    ap.add_argument("--texture", help="color texture (any image; stored as a 512x512 JPEG)")
    ap.add_argument("--texture-from", metavar="NAME",
                    help="use another generated model's texture (its namespace, e.g. vr_glove) instead of a copy")
    ap.add_argument("--source", default="", help="one line saying where the model came from")
    ap.add_argument("gltf")
    ap.add_argument("out")
    a = ap.parse_args()
    g = json.load(open(a.gltf))
    buf = open(os.path.join(os.path.dirname(a.gltf), g["buffers"][0]["uri"]), "rb").read()

    def acc(i):
        x = g["accessors"][i]
        bv = g["bufferViews"][x["bufferView"]]
        n = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}[x["type"]]
        dt = {5126: np.float32, 5123: np.uint16, 5125: np.uint32, 5121: np.uint8}[x["componentType"]]
        off = bv.get("byteOffset", 0) + x.get("byteOffset", 0)
        return np.frombuffer(buf, dtype=dt, count=x["count"] * n, offset=off).reshape(x["count"], n)

    prim = g["meshes"][0]["primitives"][0]
    pos = acc(prim["attributes"]["POSITION"]).astype(np.float64)
    nrm = acc(prim["attributes"]["NORMAL"]).astype(np.float64)
    uv = acc(prim["attributes"]["TEXCOORD_0"]).astype(np.float64) if "TEXCOORD_0" in prim["attributes"] else np.zeros((len(pos), 2))
    uv = uv - np.floor(uv.min(axis=0))  # some exporters shift UVs by whole tiles (the texture repeats)
    joints = acc(prim["attributes"]["JOINTS_0"]).astype(np.int64)
    weights = acc(prim["attributes"]["WEIGHTS_0"]).astype(np.float64)
    idx = acc(prim["indices"]).reshape(-1).astype(np.int64)
    skin = g["skins"][0]
    names = [g["nodes"][j]["name"] for j in skin["joints"]]
    ibm = acc(skin["inverseBindMatrices"]).reshape(-1, 4, 4).transpose(0, 2, 1)
    to_xr = RIGS[a.rig]
    bind = np.full((26, 3), np.nan)
    bind_m = np.tile(np.eye(4), (26, 1, 1))  # each bone's frame as modeled (Valve's rig: SteamVR bone order)
    for n, m in zip(names, ibm):
        j = to_xr(n)
        if j is None or n in ("Root", "Elbow") or n.endswith("_aux"):
            continue
        bind[j] = np.linalg.inv(m)[:3, 3]
        bind_m[j] = np.linalg.inv(m)
    missing = [j for j in range(1, 26) if np.isnan(bind[j]).any()]
    if missing:
        raise SystemExit(f"joints not found in the rig: {missing}")
    scale = 0.01 if np.linalg.norm(bind[12] - bind[1]) > 1 else 1.0
    pos, bind = pos * scale, bind * scale
    bind_m[:, :3, 3] *= scale
    bind[0] = (bind[1] + bind[12]) / 2  # palm: halfway from the wrist to the middle knuckle

    # Weights onto OpenXR joints, merged, normalized, at most four.
    vj = np.zeros((len(pos), 4), dtype=np.int64)
    vw = np.zeros((len(pos), 4))
    unknown = set()
    for v in range(len(pos)):
        acc_w = {}
        for k in range(4):
            if weights[v, k] > 0:
                o = to_xr(names[joints[v, k]])
                if o is None:
                    unknown.add(names[joints[v, k]])
                    o = 1
                acc_w[o] = acc_w.get(o, 0) + weights[v, k]
        top = sorted(acc_w.items(), key=lambda kv: -kv[1])[:4] or [(1, 1.0)]
        s = sum(w for _, w in top) or 1
        for k, (o, w) in enumerate(top):
            vj[v, k], vw[v, k] = o, w / s
    if unknown:
        print("weights on unknown joints moved to the wrist:", sorted(unknown))

    fwd = (bind[12] - bind[1]) / np.linalg.norm(bind[12] - bind[1])
    if a.fade:
        f0, f1 = (float(x) for x in a.fade.split(","))
        along = (pos - bind[1]) @ fwd
        fade = np.clip((along + f1) / (f1 - f0), 0, 1)
        tri = idx.reshape(-1, 3)
        tri = tri[(fade[tri] > 0).any(axis=1)]
        used = np.unique(tri)
        remap = np.full(len(pos), -1)
        remap[used] = np.arange(len(used))
        idx = remap[tri].reshape(-1)
        pos, nrm, uv, fade, vj, vw = pos[used], nrm[used], uv[used], fade[used], vj[used], vw[used]
    else:
        fade = np.ones(len(pos))
    # Weld vertices that are the same in every way (exporters often split them per triangle).
    key = np.round(np.hstack([pos * 1e5, nrm * 1e3, uv * 1e4, fade[:, None] * 1e3, vj, vw * 1e3])).astype(np.int64)
    _, first, inverse = np.unique(key, axis=0, return_index=True, return_inverse=True)
    if len(first) < len(pos):
        idx = inverse.reshape(-1)[idx]
        pos, nrm, uv, fade, vj, vw = pos[first], nrm[first], uv[first], fade[first], vj[first], vw[first]
    if len(pos) > 65535:
        raise SystemExit("too many vertices for 16-bit indices")

    # Which hand: on a left hand the thumb sits on the side cross(forward, index -> little knuckle) points to.
    across = bind[7] - bind[22]
    right = float(np.dot(bind[5] - bind[1], np.cross(fwd, across))) < 0

    tex = b""
    if a.texture:
        from PIL import Image
        im = Image.open(a.texture).convert("RGB").resize((512, 512), Image.LANCZOS)
        out = io.BytesIO()
        im.save(out, "JPEG", quality=90)
        tex = out.getvalue()

    with open(a.out, "w") as f:
        f.write(f"// Generated by tools/convert_hand_model.py (--rig {a.rig}). {a.source}\n")
        f.write(f"// A {'right' if right else 'left'} hand in meters, as modeled; the other hand is its mirror.\n")
        f.write("#pragma once\n#include <cstdint>\n\n")
        if a.texture_from:
            f.write(f'#include "{a.texture_from}.h"\n\n')
        f.write(f"namespace {a.name} {{\n")
        f.write(f"constexpr int kVerts = {len(pos)}, kIndices = {len(idx)};\n")
        f.write(f"constexpr bool kRight = {'true' if right else 'false'};\n")
        f.write("// Per vertex: position (3), normal (3), texture u v, wrist fade, then four OpenXR joints and their weights.\n")
        f.write("const float kVertex[] = {\n")
        for v in range(len(pos)):
            vals = list(pos[v]) + list(nrm[v]) + list(uv[v]) + [fade[v]] + [float(x) for x in vj[v]] + list(vw[v])
            f.write("    " + ", ".join(fl(x) for x in vals) + ",\n")
        f.write("};\nconst uint16_t kIndex[] = {\n")
        for i in range(0, len(idx), 24):
            f.write("    " + ", ".join(str(int(x)) for x in idx[i:i + 24]) + ",\n")
        f.write("};\n// The rig's joints as modeled, OpenXR order (palm = halfway from the wrist to the middle knuckle).\n")
        f.write("const float kBind[26][3] = {\n")
        for j in range(26):
            f.write("    {" + ", ".join(fl(x) for x in bind[j]) + "},\n")
        f.write("};\n")
        if a.rig == "valve":
            # Valve's hand skeleton: the bones' frames as modeled, so the hand can follow SteamVR's skeleton exactly
            # as games draw it (fht_handview's hand_model_fit = skeleton). Column-major 4x4, meters; 0 unused.
            f.write("// Each bone's frame as modeled (SteamVR bone order 0-25, column-major, meters; 0 unused).\n")
            f.write("const float kBindMatrix[26][16] = {\n")
            for j in range(26):
                f.write("    {" + ", ".join(fl(x) for x in bind_m[j].T.reshape(-1)) + "},\n")
            f.write("};\n")
        if a.texture_from:
            f.write(f"// Color texture: {a.texture_from}'s (the same image, kept once).\n")
            f.write(f"constexpr unsigned kTextureBytes = {a.texture_from}::kTextureBytes;\n")
            f.write(f"inline const unsigned char* const kTexture = {a.texture_from}::kTexture;\n")
        else:
            f.write(f"// Color texture, JPEG ({len(tex)} bytes; none: 0).\n")
            f.write(f"constexpr unsigned kTextureBytes = {len(tex)};\n")
            f.write("const unsigned char kTexture[] = {")
            if tex:
                for i in range(0, len(tex), 32):
                    f.write("\n    " + ",".join(str(b) for b in tex[i:i + 32]) + ",")
            else:
                f.write("0")
            f.write("\n};\n")
        f.write(f"}}  // namespace {a.name}\n")
    print(f"{a.name}: {'right' if right else 'left'} hand, {len(pos)} vertices, {len(idx) // 3} triangles, "
          f"texture {a.texture_from + chr(39) + 's' if a.texture_from else str(len(tex)) + ' bytes'} -> {a.out}")


if __name__ == "__main__":
    main()
