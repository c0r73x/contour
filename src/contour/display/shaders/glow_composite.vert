#version 440

// The glow's composite quad: the item's rectangle, generated from the vertex index (no vertex buffer).
//
// Uniform block layout (std140, binding=0). Shared with glow_composite.frag.
//
//   field        | type  | std140 offset | size (bytes)
//   -------------+-------+---------------+-------------
//   u_transform  | mat4  |  0            | 64   (item-local -> clip, as the other passes use)
//   u_item       | vec4  | 64            | 16   (xy = item size in device pixels, z = 1 to flip v, w = gain)
//   u_uvScale    | vec4  | 80            | 16   (xy = the item's extent in glow-texture uv)
//                |       | (block size = 96)
layout(std140, binding = 0) uniform Buf
{
    mat4 u_transform;
    vec4 u_item;
    vec4 u_uvScale;
}
ubuf;

layout(location = 0) out vec2 v_uv;

void main()
{
    const vec2 corners[6] =
        vec2[6](vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(0.0, 1.0), vec2(0.0, 1.0), vec2(1.0, 0.0), vec2(1.0, 1.0));
    vec2 corner = corners[gl_VertexIndex];

    // The glow target was rendered with the item's top at NDC +1. Where the framebuffer is Y-up (OpenGL)
    // that is its last texel row, so v counts from the other end.
    vec2 uv = corner * ubuf.u_uvScale.xy;
    v_uv = vec2(uv.x, ubuf.u_item.z > 0.5 ? 1.0 - uv.y : uv.y);
    gl_Position = ubuf.u_transform * vec4(corner * ubuf.u_item.xy, 0.0, 1.0);
}
