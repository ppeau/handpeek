#version 450
layout(location = 0) in vec3 wn;
layout(location = 1) in vec3 wp;
layout(location = 2) in vec4 c;

layout(push_constant) uniform PC {
    mat4 vp;
    vec4 eye;
} pc;

layout(location = 0) out vec4 o;

void main() {
    vec3 N = normalize(wn);
    vec3 V = normalize(pc.eye.xyz - wp);
    if (dot(N, V) < 0.0) N = -N;
    vec3 L = normalize(vec3(0.3, 1.0, 0.45));             // soft key light from above
    float sky = 0.5 + 0.5 * N.y;                           // brighter facing up
    float diff = max(dot(N, L), 0.0);
    vec3 H = normalize(L + V);
    float spec = pow(max(dot(N, H), 0.0), 40.0) * 0.18;    // a faint sheen, like the controllers' plastic
    float rim = pow(1.0 - max(dot(N, V), 0.0), 3.0) * 0.22;
    vec3 lit = c.rgb * (0.30 + 0.45 * diff + 0.35 * sky) + vec3(spec + rim);
    o = vec4(mix(c.rgb, lit, c.a), 1.0);
}
