#version 450
// Two looks, premultiplied alpha:
//  ghost: a faint body that brightens towards the silhouette (the surface turning away from you) and takes on the
//         outline color there, so the hand reads as a glassy shell; only the front surface is drawn (a depth pass
//         runs first).
//  solid: matte: soft key light, sky fill, a faint broad sheen and rim; the color times the model's texture (white
//         for a model without one), plus the part's glow (edge.rgb), unlit.
// Both fade out down the wrist.
layout(location = 0) in vec3 wn;
layout(location = 1) in vec3 wp;
layout(location = 2) in float f;
layout(location = 3) in vec2 t;
layout(set = 0, binding = 0) uniform sampler2D tex;

layout(push_constant) uniform PC {
    mat4 vp;
    vec4 eye;
    vec4 color;
    vec4 params;
    vec4 edge;  // ghost: outline color, a = how far the outline turns to it. Lit: the part's glow
} pc;

layout(location = 0) out vec4 o;

void main() {
    vec3 N = normalize(wn);
    vec3 V = normalize(pc.eye.xyz - wp);
    float ndv = abs(dot(N, V));
    if (pc.params.z > 0.5) {
        if (dot(N, V) < 0.0) N = -N;
        vec3 L = normalize(vec3(0.3, 1.0, 0.45));
        float sky = 0.5 + 0.5 * N.y;
        float diff = max(dot(N, L), 0.0);
        vec3 H = normalize(L + V);
        float spec = pow(max(dot(N, H), 0.0), 12.0) * 0.05;  // broad and faint: matte
        float rim = pow(1.0 - ndv, 3.0) * 0.08;
        vec3 albedo = pc.color.rgb * texture(tex, t).rgb;
        vec3 lit = albedo * (0.30 + 0.50 * diff + 0.30 * sky) + vec3(spec + rim) + pc.edge.rgb;
        float a = f;
        o = vec4(lit * a, a);
    } else {
        float edge = pow(1.0 - ndv, 2.5);
        float a = clamp(pc.params.x + pc.params.y * edge, 0.0, 1.0) * f;
        vec3 c = mix(pc.color.rgb, pc.edge.rgb, edge * pc.edge.a);
        o = vec4(c * a, a);
    }
}
