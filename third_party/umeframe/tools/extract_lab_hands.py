#!/usr/bin/env python3
"""Pull The Lab's robot hands out of your own copy of The Lab into one glTF file (lab_hands.glb) for fht_handview.

The hands are Valve's, inside The Lab's game files: this only reads your installed copy, and the file it writes is for
your own headset. Never commit it or share it (lab_hands.glb is git-ignored).

    pip install UnityPy numpy pillow
    python extract_lab_hands.py "C:/Program Files (x86)/Steam/steamapps/common/The Lab"
    # then copy lab_hands.glb to the Frame: ~/.config/frame-hand-tracking/hands/lab_hands.glb
    # and set hand_model = lab_hands in the Frame's driver.txt

What it writes: the hand mesh (playerHands_GEO, the right hand; fht_handview mirrors it for the left) with its skin
(Valve's hand skeleton names), one primitive per material: the outer plates and the inner mechanics with their color
textures (resized to at most 1024 px), and the blue knuckle and fingertip lights as glowing parts. Unity's left-handed
space is turned into glTF's right-handed one (x negated, triangles turned round, v = 1 - v).
"""
import argparse
import io
import json
import os
import struct
import sys

import numpy as np

try:
    import UnityPy
    from UnityPy.helpers.MeshHelper import MeshHandler
except ImportError:
    sys.exit("needs UnityPy: pip install UnityPy numpy pillow")


def find_data(root):
    for sub in ("TheLab/win64/TheLab_Data", "win64/TheLab_Data", "TheLab_Data", "."):
        p = os.path.join(root, sub, "sharedassets0.assets")
        if os.path.exists(p):
            return os.path.join(root, sub)
    sys.exit(f"no TheLab_Data/sharedassets0.assets under {root}")


def jpeg(img, size=1024):
    img = img.convert("RGB")
    if max(img.size) > size:
        img = img.resize((size, size))
    out = io.BytesIO()
    img.save(out, "JPEG", quality=92)
    return out.getvalue()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("lab", help="The Lab's install folder")
    ap.add_argument("-o", "--out", default="lab_hands.glb")
    ap.add_argument("--no-interior", action="store_true", help="leave out the inner mechanics (99k of 126k triangles)")
    a = ap.parse_args()
    data = find_data(a.lab)
    env = UnityPy.load(os.path.join(data, "sharedassets0.assets"))
    smr = None
    for obj in env.objects:
        if obj.type.name == "SkinnedMeshRenderer":
            r = obj.read()
            if r.m_GameObject and r.m_GameObject.read().m_Name == "playerHands_GEO":
                smr = r
                break
    if smr is None:
        sys.exit("playerHands_GEO not found (another version of The Lab?)")
    mesh = smr.m_Mesh.read()
    h = MeshHandler(mesh)
    h.process()
    bones = [b.read().m_GameObject.read().m_Name for b in smr.m_Bones]
    S = np.diag([-1.0, 1.0, 1.0, 1.0])  # Unity (left-handed) -> glTF (right-handed)
    pos = (np.array(h.m_Vertices, dtype=np.float64).reshape(-1, 3) * [-1, 1, 1]).astype(np.float32)
    nrm = (np.array(h.m_Normals, dtype=np.float64).reshape(-1, 3) * [-1, 1, 1]).astype(np.float32)
    uv = np.array(h.m_UV0, dtype=np.float32).reshape(-1, 2)
    uv[:, 1] = 1 - uv[:, 1]
    joints = np.array(h.m_BoneIndices, dtype=np.uint16).reshape(-1, 4)
    weights = np.array(h.m_BoneWeights, dtype=np.float32).reshape(-1, 4)
    ibm = []
    for bp in mesh.m_BindPose:
        m = np.array([[bp.e00, bp.e01, bp.e02, bp.e03], [bp.e10, bp.e11, bp.e12, bp.e13],
                      [bp.e20, bp.e21, bp.e22, bp.e23], [bp.e30, bp.e31, bp.e32, bp.e33]])
        ibm.append((S @ m @ S).T.astype(np.float32))  # glTF matrices are column-major
    ibm = np.array(ibm, dtype=np.float32)
    ib = np.array(h.m_IndexBuffer, dtype=np.uint32)

    # Materials and their textures (Valve/vr_standard: _MainTex = albedo, _EmissionColor = glow).
    mats = []
    for mp in smr.m_Materials:
        m = mp.read()
        tex = None
        for k, v in m.m_SavedProperties.m_TexEnvs:
            if k == "_MainTex" and v.m_Texture and v.m_Texture.path_id:
                tex = jpeg(v.m_Texture.read().image)
        cols = {k: (c.r, c.g, c.b) for k, c in m.m_SavedProperties.m_Colors}
        mats.append({"name": m.m_Name, "tex": tex, "color": cols.get("_Color", (1, 1, 1)),
                     "emissive": cols.get("_EmissionColor", (0, 0, 0))})

    # glTF: one buffer, one mesh with a primitive per submesh, one skin.
    blob = bytearray()
    views, accessors = [], []

    def add(arr, target=None, typ="VEC3", comp=5126, minmax=False):
        nonlocal blob
        while len(blob) % 4:
            blob += b"\0"
        b = arr.tobytes()
        views.append({"buffer": 0, "byteOffset": len(blob), "byteLength": len(b), **({"target": target} if target else {})})
        blob += b
        acc = {"bufferView": len(views) - 1, "componentType": comp, "count": int(arr.shape[0]), "type": typ}
        if minmax:
            acc["min"] = arr.min(axis=0).tolist()
            acc["max"] = arr.max(axis=0).tolist()
        accessors.append(acc)
        return len(accessors) - 1

    # The parts' triangles, and only the vertices they use.
    parts = []
    for i, sm in enumerate(mesh.m_SubMeshes):
        mat = mats[i] if i < len(mats) else {"name": f"part{i}", "tex": None, "color": (1, 1, 1), "emissive": (0, 0, 0)}
        if a.no_interior and "Interior" in mat["name"]:
            continue
        first = sm.firstByte // (2 if mesh.m_IndexFormat == 0 else 4)
        tri = ib[first:first + sm.indexCount].reshape(-1, 3) + sm.baseVertex
        parts.append((mat, tri[:, [0, 2, 1]]))  # mirrored: turn the triangles round
    used = np.unique(np.concatenate([t.reshape(-1) for _, t in parts]))
    remap = np.full(len(pos), -1, dtype=np.int64)
    remap[used] = np.arange(len(used))
    pos, nrm, uv, joints, weights = pos[used], nrm[used], uv[used], joints[used], weights[used]
    attrs = {"POSITION": add(pos, 34962, minmax=True), "NORMAL": add(nrm, 34962),
             "TEXCOORD_0": add(uv, 34962, "VEC2"), "JOINTS_0": add(joints, 34962, "VEC4", 5123),
             "WEIGHTS_0": add(weights, 34962, "VEC4")}
    images, textures, materials, prims = [], [], [], []
    for mat, tri in parts:
        tri = remap[tri]
        m = {"name": mat["name"], "pbrMetallicRoughness": {"baseColorFactor": list(mat["color"]) + [1.0],
                                                             "metallicFactor": 0.0, "roughnessFactor": 0.8}}
        if mat["tex"]:
            while len(blob) % 4:
                blob += b"\0"
            views.append({"buffer": 0, "byteOffset": len(blob), "byteLength": len(mat["tex"])})
            blob += mat["tex"]
            images.append({"bufferView": len(views) - 1, "mimeType": "image/jpeg"})
            textures.append({"source": len(images) - 1})
            m["pbrMetallicRoughness"]["baseColorTexture"] = {"index": len(textures) - 1}
        if any(mat["emissive"]):
            m["emissiveFactor"] = list(mat["emissive"])
        materials.append(m)
        prims.append({"attributes": attrs, "indices": add(tri.reshape(-1).astype(np.uint32), 34963, "SCALAR", 5125),
                      "material": len(materials) - 1})
    ibm_acc = add(ibm.reshape(-1, 16), None, "MAT4")
    nodes = [{"name": n} for n in bones] + [{"name": "playerHands_GEO", "mesh": 0, "skin": 0}]
    gltf = {"asset": {"version": "2.0", "generator": "extract_lab_hands.py (from your own copy of The Lab)"},
            "scene": 0, "scenes": [{"nodes": list(range(len(nodes)))}], "nodes": nodes,
            "meshes": [{"name": "playerHands_GEO", "primitives": prims}],
            "skins": [{"joints": list(range(len(bones))), "inverseBindMatrices": ibm_acc}],
            "materials": materials, "accessors": accessors, "bufferViews": views,
            "buffers": [{"byteLength": len(blob)}]}
    if images:
        gltf["images"], gltf["textures"] = images, textures
    js = json.dumps(gltf, separators=(",", ":")).encode()
    js += b" " * (-len(js) % 4)
    blob += b"\0" * (-len(blob) % 4)
    with open(a.out, "wb") as f:
        f.write(struct.pack("<III", 0x46546C67, 2, 12 + 8 + len(js) + 8 + len(blob)))
        f.write(struct.pack("<II", len(js), 0x4E4F534A) + js)
        f.write(struct.pack("<II", len(blob), 0x004E4942) + bytes(blob))
    print(f"{a.out}: {len(pos)} vertices, {len(prims)} parts, {len(images)} textures, {os.path.getsize(a.out) // 1024} KB")
    name = os.path.splitext(os.path.basename(a.out))[0]
    if not os.environ.get("FHT_INSTALLER"):  # the installer copies it and sets hand_model itself
        print(f"Copy it to the Frame: ~/.config/frame-hand-tracking/hands/{name}.glb, then hand_model = {name}")


if __name__ == "__main__":
    main()
