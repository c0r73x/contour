#version 440

// Bright pass of the glow for the rect pass (see GlowMath.hpp). Drawn with background.vert over the rect
// pass's own quads (coloured cell backgrounds, the cursor, decorations), into the same glow target as
// glow_bright.frag: each rectangle emits its colour weighted by how much brighter it is than ordinary text.
//
// The vertex stage reads background.vert's block `Buf` (binding 0), which this stage does not declare. The
// glow's parameters are glow_bright.frag's block (std140, binding = 2), of which only u_glowRamp is read:
//
//   field               | type   | std140 offset | size (bytes)
//   --------------------+--------+---------------+-------------
//   u_glowRamp          | vec4   |  0            | 16   (x = ramp low, y = ramp high, z = chroma weight)
//   u_atlasTexel        | vec4   | 16            | 16   (unused here)
//                       |        | (block size = 32)
layout(std140, binding = 2) uniform GlowBuf
{
    vec4 u_glowRamp;
    vec4 u_atlasTexel;
}
glow;

layout(location = 0) in vec4 fs_textColor;

layout(location = 0) out vec4 fragColor;

// glow::perceivedBrightness: Rec. 709 luma plus a chroma term (Helmholtz-Kohlrausch).
float perceivedBrightness(vec3 c)
{
    float luma = dot(c, vec3(0.2126, 0.7152, 0.0722));
    float chroma = max(max(c.r, c.g), c.b) - min(min(c.r, c.g), c.b);
    return luma + glow.u_glowRamp.z * chroma;
}

void main()
{
    float weight = smoothstep(glow.u_glowRamp.x, glow.u_glowRamp.y, perceivedBrightness(fs_textColor.rgb));
    float emitted = fs_textColor.a * weight;

    // Premultiplied, accumulated additively like the glyphs: a bright cell under bright text adds both.
    fragColor = vec4(fs_textColor.rgb * emitted, emitted);
}
