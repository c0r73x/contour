#version 440

// One axis of the glow's separable Gaussian (see glow::gaussianKernel). Source and destination are the
// same size, so gl_FragCoord addresses the source texel under this fragment on every backend: both the
// fragment coordinate and texel row 0 follow the framebuffer's own origin.
//
// Uniform block layout (std140, binding=0).
//
//   field        | type      | std140 offset | size (bytes)
//   -------------+-----------+---------------+-------------
//   u_direction  | vec4      |  0            | 16   (xy = one texel along the blur axis in uv,
//                |           |               |       zw = one texel in uv on both axes)
//   u_taps       | vec4[12]  | 16            | 192  (x = offset in texels, y = weight; [0].z = tap count)
//
// Written for ESSL 100 too: no textureSize (the texel size is supplied) and a constant loop bound.
//                |           | (block size = 208)
layout(std140, binding = 0) uniform Buf
{
    vec4 u_direction;
    vec4 u_taps[12];
}
ubuf;

layout(binding = 1) uniform sampler2D u_source;

layout(location = 0) out vec4 fragColor;

void main()
{
    vec2 uv = gl_FragCoord.xy * ubuf.u_direction.zw;
    int count = int(ubuf.u_taps[0].z);

    vec4 sum = texture(u_source, uv) * ubuf.u_taps[0].y;
    for (int i = 1; i < 12; ++i)
    {
        if (i >= count)
            break;
        vec2 offset = ubuf.u_direction.xy * ubuf.u_taps[i].x;
        sum += (texture(u_source, uv + offset) + texture(u_source, uv - offset)) * ubuf.u_taps[i].y;
    }
    fragColor = sum;
}
