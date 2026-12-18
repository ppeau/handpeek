#version 450
// One tapered capsule per instance: end centers a.xyz / b.xyz with radii a.w / b.w. The mesh is a unit sphere split at
// its equator: vertices with side 0 sit on end a, side 1 on end b, so the equator rings stretch into the capsule's side.
layout(location = 0) in vec3 n;      // direction on the unit sphere, capsule frame (z along a -> b)
layout(location = 1) in float side;  // 0 = end a, 1 = end b
layout(location = 2) in vec4 a;
layout(location = 3) in vec4 b;
layout(location = 4) in vec4 col;    // rgb, a = how much lighting (1 = shaded, 0 = flat)

layout(push_constant) uniform PC {
    mat4 vp;   // tracking space -> this eye's clip space on the overlay
    vec4 eye;  // eye position (tracking space)
} pc;

layout(location = 0) out vec3 wn;
layout(location = 1) out vec3 wp;
layout(location = 2) out vec4 c;

void main() {
    vec3 ax = b.xyz - a.xyz;
    float len = length(ax);
    vec3 z = len > 1e-6 ? ax / len : vec3(0.0, 0.0, 1.0);
    vec3 t = abs(z.x) < 0.9 ? vec3(1.0, 0.0, 0.0) : vec3(0.0, 1.0, 0.0);
    vec3 x = normalize(cross(t, z));
    vec3 y = cross(z, x);
    vec3 dir = x * n.x + y * n.y + z * n.z;
    bool atb = side > 0.5;
    wp = (atb ? b.xyz : a.xyz) + dir * (atb ? b.w : a.w);
    // A tapered side leans its normal along the axis by the taper.
    float k = len > 1e-6 ? (a.w - b.w) / len : 0.0;
    wn = normalize(dir + z * k * (1.0 - abs(n.z)));
    c = col;
    gl_Position = pc.vp * vec4(wp, 1.0);
}
