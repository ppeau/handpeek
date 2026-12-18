#version 450
// The hand mesh as modeled, bent onto the tracked hand here: each vertex moved by its four bones' matrices (from
// tools/hand_skin.h: frame on the tracked joints x stretch x frame on the modeled joints inverted), mixed by weight.
layout(location = 0) in vec3 pos;
layout(location = 1) in vec3 nrm;
layout(location = 2) in float fade;  // 1 on the hand, 0 down the forearm stub
layout(location = 3) in vec2 uv;
layout(location = 4) in vec4 joints;
layout(location = 5) in vec4 weights;

layout(push_constant) uniform PC {
    mat4 vp;
    vec4 eye;
    vec4 color;
    vec4 params;  // x = body opacity, y = edge glow, z = 1 for the lit looks
    vec4 edge;    // outline color (ghost) or glow (lit) (mesh.frag)
} pc;

layout(set = 1, binding = 0) uniform Bones {
    mat4 m[26];  // positions
    mat4 n[26];  // normals
} bones;

layout(location = 0) out vec3 wn;
layout(location = 1) out vec3 wp;
layout(location = 2) out float f;
layout(location = 3) out vec2 t;

invariant gl_Position;  // the depth pass and the color pass must land on exactly the same depths

void main() {
    vec4 p = vec4(0.0);
    vec3 n = vec3(0.0);
    for (int i = 0; i < 4; ++i) {
        int j = int(joints[i] + 0.5);
        p += weights[i] * (bones.m[j] * vec4(pos, 1.0));
        n += weights[i] * (mat3(bones.n[j]) * nrm);
    }
    wp = p.xyz;
    wn = n;
    f = fade;
    t = uv;
    gl_Position = pc.vp * vec4(p.xyz, 1.0);
}
