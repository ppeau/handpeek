#!/usr/bin/env python3
"""Make handpeek's variant of one of vrcompositor's shaders: the PC-stream picture (distort_ps_achromatic_se2,
and its _ck variant used without the colour camera accessory) or the foveal inset (fsharp_vr_se2_ps, _ck_ps).

The stock shader writes the streamed picture with alpha = 1. With the SteamVR setting
camera/forceSceneAlphaBlending on, the compositor draws Valve's own camera passthrough
underneath wherever that alpha is below 1. This variant lowers the alpha inside two
ellipses per eye (the hands), read from push constants that handpeek's Vulkan layer
pushes each time the pipeline is bound:

    layout(push_constant) uniform Holes {
        vec4 hand[4];   // [eye*2 + k] = (centre u, centre v, 1/radius u, 1/radius v), uv 0..1 of the eye picture
        vec4 params;    // x = where the soft edge starts (0..1 of the radius), y = opacity of the hole
    };

usage: gen_holes_spv.py <orig.spvasm> <out.spvasm>
Assemble with: spirv-as --target-env vulkan1.1 out.spvasm -o out.spv && spirv-val --target-env vulkan1.1 out.spv
"""
import re
import sys

FUNC = "%4 = OpFunction %void None %3"
EXT = '%1 = OpExtInstImport "GLSL.std.450"'


def find_layout(asm):
    """Find what the patch needs in the stock shader, by structure rather than by id, so it keeps working across
    SteamVR updates that only renumber the shader, and on its _ck variants (no colour camera accessory)."""
    ep = re.search(r'OpEntryPoint Fragment %\w+ "(\w+)"', asm)
    if not ep:
        sys.exit("gen_holes_spv: no fragment entry point")
    kind = {"PS_DISTORT": "stream", "PS_main": "fovea"}.get(ep.group(1))
    if not kind:
        sys.exit("gen_holes_spv: unknown shader " + ep.group(1))

    def var(location, storage, typ):
        ids = [v for v in re.findall(r"OpDecorate (%\w+) Location {}\n".format(location), asm)
               if re.search(r"^\s*{} = OpVariable %_ptr_{}_{} {}$".format(re.escape(v), storage, typ, storage), asm, re.M)]
        if len(ids) != 1:
            sys.exit("gen_holes_spv: {} variable at location {} not found".format(storage, location))
        return ids[0]

    out = var(0, "Output", "v4float")
    stores = re.findall(r"^\s*OpStore {} (%\w+)$".format(re.escape(out)), asm, re.M)
    if len(stores) != 1:
        sys.exit("gen_holes_spv: expected one store to the output, found %d" % len(stores))
    lay = dict(kind=kind, out=out, value=stores[0], store="OpStore {} {}".format(out, stores[0]))
    if kind == "stream":
        pin = var(1, "Input", "v4float")  # per-eye position in -1..1 in .zw, from distort_vs_achromatic_se2*
        loads = re.findall(r"^\s*(%\w+) = OpLoad %v4float {}$".format(re.escape(pin)), asm, re.M)
        if len(loads) != 1:
            sys.exit("gen_holes_spv: expected one load of the position input, found %d" % len(loads))
        lay["pos"] = loads[0]
    return lay


def main():
    src, out = sys.argv[1], sys.argv[2]
    asm = open(src).read()
    lay = find_layout(asm)
    if asm.count(lay["store"]) != 1:
        sys.exit("gen_holes_spv: output store not unique")
    markers = [FUNC, EXT, "%int = OpTypeInt 32 1", "%uint = OpTypeInt 32 0", "%v2float = OpTypeVector %float 2",
               "%v3float = OpTypeVector %float 3"]
    if lay["kind"] == "stream":
        markers.append("%gl_Layer = OpVariable %_ptr_Input_uint Input")
    for marker in markers:
        if asm.count(marker) != 1:
            sys.exit("gen_holes_spv: marker not found: " + marker)

    deco = [
        "OpDecorate %hp_arr ArrayStride 16",
        "OpMemberDecorate %hp_pcs 0 Offset 0",
        "OpMemberDecorate %hp_pcs 1 Offset 64",
        "OpDecorate %hp_pcs Block",
    ]
    types = [
        "%hp_f1 = OpConstant %float 1",
        "%hp_half = OpConstant %float 0.5",
        "%hp_hv = OpConstantComposite %v2float %hp_half %hp_half",
        "%hp_u0 = OpConstant %uint 0",
        "%hp_u1 = OpConstant %uint 1",
        "%hp_u2 = OpConstant %uint 2",
        "%hp_u4 = OpConstant %uint 4",
        "%hp_i0 = OpConstant %int 0",
        "%hp_i1 = OpConstant %int 1",
        "%hp_arr = OpTypeArray %v4float %hp_u4",
        "%hp_pcs = OpTypeStruct %hp_arr %v4float",
        "%hp_ppcs = OpTypePointer PushConstant %hp_pcs",
        "%hp_pv4 = OpTypePointer PushConstant %v4float",
        "%hp_pc = OpVariable %hp_ppcs PushConstant",
    ]
    if lay["kind"] == "fovea":
        # Premultiplied output (rgb * alpha, alpha); handpeek's layer blends it with (DST_ALPHA, ONE_MINUS_SRC_ALPHA)
        # and keeps the destination alpha, so nothing is painted where the stream pass left the hole (alpha 0).
        code = [
            "%hp_src_a = OpCompositeExtract %float {v} 3".format(v=lay["value"]),
            "%hp_rgb = OpVectorShuffle %v3float {v} {v} 0 1 2".format(v=lay["value"]),
            "%hp_pm = OpVectorTimesScalar %v3float %hp_rgb %hp_src_a",
            "%hp_o0 = OpCompositeExtract %float %hp_pm 0",
            "%hp_o1 = OpCompositeExtract %float %hp_pm 1",
            "%hp_o2 = OpCompositeExtract %float %hp_pm 2",
            "%hp_out = OpCompositeConstruct %v4float %hp_o0 %hp_o1 %hp_o2 %hp_src_a",
            "OpStore {o} %hp_out".format(o=lay["out"]),
        ]
        return finish(asm, deco, types, code, lay, out)
    if "uv" in lay:
        code = ["%hp_uv = OpCopyObject %v2float {u}".format(u=lay["uv"])]
    else:
        code = [
            "%hp_zw = OpVectorShuffle %v2float {p} {p} 2 3".format(p=lay["pos"]),
            "%hp_uvh = OpVectorTimesScalar %v2float %hp_zw %hp_half",
            "%hp_uv = OpFAdd %v2float %hp_uvh %hp_hv",
        ]
    code += [
        ("%hp_eye = OpLoad %uint %gl_Layer" if lay["kind"] == "stream" else "%hp_eye = OpCopyObject %uint %hp_u0"),
        "%hp_e2 = OpIMul %uint %hp_eye %hp_u2",
        "%hp_e2b = OpIAdd %uint %hp_e2 %hp_u1",
        "%hp_pp = OpAccessChain %hp_pv4 %hp_pc %hp_i1",
        "%hp_par = OpLoad %v4float %hp_pp",
        "%hp_in = OpCompositeExtract %float %hp_par 0",
        "%hp_op = OpCompositeExtract %float %hp_par 1",
    ]
    for x, idx in (("a", "%hp_e2"), ("b", "%hp_e2b")):
        code += [
            "%hp_p{x} = OpAccessChain %hp_pv4 %hp_pc %hp_i0 {i}".format(x=x, i=idx),
            "%hp_h{x} = OpLoad %v4float %hp_p{x}".format(x=x),
            "%hp_c{x} = OpVectorShuffle %v2float %hp_h{x} %hp_h{x} 0 1".format(x=x),
            "%hp_k{x} = OpVectorShuffle %v2float %hp_h{x} %hp_h{x} 2 3".format(x=x),
            "%hp_d{x} = OpFSub %v2float %hp_uv %hp_c{x}".format(x=x),
            "%hp_s{x} = OpFMul %v2float %hp_d{x} %hp_k{x}".format(x=x),
            "%hp_l{x} = OpExtInst %float %1 Length %hp_s{x}".format(x=x),
            "%hp_a{x} = OpExtInst %float %1 SmoothStep %hp_in %hp_f1 %hp_l{x}".format(x=x),
        ]
    code += [
        "%hp_amin = OpExtInst %float %1 FMin %hp_aa %hp_ab",
        "%hp_a = OpExtInst %float %1 FMix %hp_f1 %hp_amin %hp_op",
    ]
    # Stream picture: Valve's (rgb, alpha) times the hole alpha. Alpha is 1 with the colour camera; the _ck variant
    # (no accessory) computes its own, which is kept outside the holes.
    code += [
        "%hp_vm = OpVectorTimesScalar %v4float {v} %hp_a".format(v=lay["value"]),
        "%hp_rgb = OpVectorShuffle %v3float %hp_vm %hp_vm 0 1 2",
        "%hp_o0 = OpCompositeExtract %float %hp_rgb 0",
        "%hp_o1 = OpCompositeExtract %float %hp_rgb 1",
        "%hp_o2 = OpCompositeExtract %float %hp_rgb 2",
        "%hp_o3 = OpCompositeExtract %float %hp_vm 3",
        "%hp_out = OpCompositeConstruct %v4float %hp_o0 %hp_o1 %hp_o2 %hp_o3",
        "OpStore {o} %hp_out".format(o=lay["out"]),
    ]
    finish(asm, deco, types, code, lay, out)


def finish(asm, deco, types, code, lay, out):
    # Decorations go with the others (before the first type), types and constants before the function.
    first_type = asm.index("%void = OpTypeVoid") if "%void = OpTypeVoid" in asm else None
    if first_type is None:
        sys.exit("gen_holes_spv: no OpTypeVoid")
    line_start = asm.rfind("\n", 0, first_type) + 1
    asm = asm[:line_start] + "\n".join(deco) + "\n" + asm[line_start:]
    asm = asm.replace(FUNC, "\n".join(types) + "\n" + FUNC)
    asm = asm.replace(lay["store"], "\n".join(code))
    open(out, "w").write(asm)


if __name__ == "__main__":
    main()
