#version 440

// Adds the blurred glow to the frame. Blended as a screen (One, OneMinusSrcColor), which can only
// lighten and never past white, so the glow vanishes on light backgrounds by construction.
//
// Uniform block layout: see glow_composite.vert.
layout(std140, binding = 0) uniform Buf
{
    mat4 u_transform;
    vec4 u_item;
    vec4 u_uvScale;
}
ubuf;

layout(binding = 1) uniform sampler2D u_glow;

layout(location = 0) in vec2 v_uv;

layout(location = 0) out vec4 fragColor;

void main()
{
    // glow::exposure: linear for faint glow, saturating where it piles up.
    vec3 light = vec3(1.0) - exp(-texture(u_glow, v_uv).rgb * ubuf.u_item.w);
    fragColor = vec4(light, max(max(light.r, light.g), light.b));
}
