#version 440

// Bright pass of the text glow (see GlowMath.hpp). Drawn with text.vert over the text pass's own glyph
// quads, into a glow target at half the item's resolution: each glyph emits its colour weighted by how
// much brighter it is than ordinary text, and the blur passes then spread what it emitted.
//
// Uniform block layout (std140, binding=0). The first four members are text.vert's block, unchanged, so
// the vertex stage reads the transform from where it always does.
//
//   field               | type   | std140 offset | size (bytes)
//   --------------------+--------+---------------+-------------
//   u_transform         | mat4   |  0            | 64
//   u_time              | float  | 64            |  4
//   pixel_x             | float  | 68            |  4
//   (pad before vec4)   |        | 72            |  8
//   u_textOutlineColor  | vec4   | 80            | 16
//   u_glowRamp          | vec4   | 96            | 16   (x = ramp low, y = ramp high, z = chroma weight)
//   u_atlasTexel        | vec4   | 112           | 16   (xy = one atlas texel in uv; ESSL 100 lacks textureSize)
//                       |        | (block size = 128)
layout(std140, binding = 0) uniform Buf
{
    mat4 u_transform;
    float u_time;
    float pixel_x;
    vec4 u_textOutlineColor;
    vec4 u_glowRamp;
    vec4 u_atlasTexel;
}
ubuf;

layout(binding = 1) uniform sampler2D fs_textureAtlas;

layout(location = 0) in vec4 fs_TexCoord;
layout(location = 1) in vec4 fs_textColor;

layout(location = 0) out vec4 fragColor;

// Fragment render-mode selectors (vtrasterizer/shared_defines.h).
const int FRAGMENT_SELECTOR_IMAGE_BGRA = 1;
const int FRAGMENT_SELECTOR_GLYPH_LCD_SIMPLE = 2;
const int FRAGMENT_SELECTOR_GLYPH_LCD = 3;

// glow::perceivedBrightness: Rec. 709 luma plus a chroma term (Helmholtz-Kohlrausch).
float perceivedBrightness(vec3 c)
{
    float luma = dot(c, vec3(0.2126, 0.7152, 0.0722));
    float chroma = max(max(c.r, c.g), c.b) - min(min(c.r, c.g), c.b);
    return luma + ubuf.u_glowRamp.z * chroma;
}

// The atlas is sampled nearest. One fragment of the half-resolution target covers 2x2 atlas texels, so
// average all four: a single nearest fetch would drop thin strokes and make the glow shimmer as text
// moves by a pixel.
vec4 boxSample(vec2 uv)
{
    vec2 h = 0.5 * ubuf.u_atlasTexel.xy;
    return 0.25
           * (texture(fs_textureAtlas, uv + vec2(-h.x, -h.y)) + texture(fs_textureAtlas, uv + vec2(h.x, -h.y))
              + texture(fs_textureAtlas, uv + vec2(-h.x, h.y)) + texture(fs_textureAtlas, uv + vec2(h.x, h.y)));
}

void main()
{
    int selector = int(fs_TexCoord.w);

    // Colour glyphs (emoji) carry their own colours; a halo around them reads as a rendering fault.
    if (selector == FRAGMENT_SELECTOR_IMAGE_BGRA)
    {
        fragColor = vec4(0.0);
        return;
    }

    // Most text sits below the ramp: decide that from the vertex colour before paying four atlas fetches.
    float weight = smoothstep(ubuf.u_glowRamp.x, ubuf.u_glowRamp.y, perceivedBrightness(fs_textColor.rgb));
    if (weight <= 0.0)
    {
        fragColor = vec4(0.0);
        return;
    }

    vec4 pixel = boxSample(fs_TexCoord.xy);
    bool lcd = selector == FRAGMENT_SELECTOR_GLYPH_LCD || selector == FRAGMENT_SELECTOR_GLYPH_LCD_SIMPLE;
    // Grayscale and outlined glyphs keep their fill coverage in red; the outline itself does not glow.
    float coverage = lcd ? max(max(pixel.r, pixel.g), pixel.b) : pixel.r;

    float emitted = coverage * fs_textColor.a * weight;

    // Premultiplied, accumulated additively: overlapping glyphs add their light.
    fragColor = vec4(fs_textColor.rgb * emitted, emitted);
}
