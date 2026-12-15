// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <contour/config/GlowConfig.hpp>
#include <contour/display/ScissorRect.hpp>

#include <vtbackend/core/Color.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>

/// The decisions behind the text glow, kept free of Qt and the RHI so they are unit-testable.
///
/// The glow is a bloom over what the terminal coloured: a bright pass renders each glyph's and each
/// coloured background's colour weighted by how much brighter it is than ordinary text, a separable
/// Gaussian spreads it, and the result is screened over the frame. The default background never glows,
/// as the ramp starts at or above it. Three properties keep it from becoming a distraction, and each one
/// lives here:
///
/// - **Relative, not absolute, brightness.** What glows is decided against the palette: a colour's
///   perceived brightness is measured from the default background, in units of how far the default
///   foreground stands from it (brightPassRamp). Dim text (comments, SGR 2) stays crisp, ordinary text
///   gets a faint halo and highlights glow fully, whatever the colour scheme. On a light scheme the
///   foreground sits below the background, nothing clears the ramp, and the glow switches itself off.
/// - **Perceived, not computed, brightness.** Saturated colours look brighter than their luma
///   (the Helmholtz-Kohlrausch effect), so a bright red should glow although its luma is low
///   (perceivedBrightness).
/// - **Bounded output.** The composite applies an exposure curve, 1 - exp(-g·k), so a screen full of
///   bright text approaches a ceiling instead of washing out (exposure).
///
/// glow_bright.frag, glow_bright_rect.frag and glow_composite.frag carry GLSL copies of perceivedBrightness
/// and exposure; the constants they need arrive through their uniform blocks, so this header stays the one
/// place to tune.
namespace contour::display::glow
{

/// Which of the terminal's passes a bright-pass draw replays. Each has its own vertex layout and so its own
/// bright pipeline; images and colour emoji are not among them, as they carry their own colours.
enum class GlowSource : std::uint8_t
{
    Rect, ///< Filled rectangles: coloured cell backgrounds, the cursor, decorations.
    Text, ///< Glyph quads sampling the atlas.
};

/// Number of GlowSource enumerators, for tables indexed by one.
inline constexpr std::size_t GlowSourceCount = 2;

/// One draw of the frame, as the rect or text pass recorded it: what the bright pass replays.
struct GlowDraw
{
    GlowSource source = GlowSource::Text; ///< The pass whose vertex buffer the range indexes.
    std::uint32_t firstVertex = 0;        ///< First vertex in that pass's frame vertex buffer.
    std::uint32_t vertexCount = 0;        ///< Number of vertices.
    std::optional<ScissorRect> scissor;   ///< The draw's item-relative inner scissor, if any.
};

/// A colour with components in [0, 1], as the shaders see vertex colours.
struct Rgb
{
    float r = 0.0f; ///< Red.
    float g = 0.0f; ///< Green.
    float b = 0.0f; ///< Blue.
};

/// How strongly chroma adds to perceived brightness (Helmholtz-Kohlrausch). Fully saturated colours
/// gain this much on top of their luma; greys gain nothing.
inline constexpr float ChromaWeight = 0.3f;

/// The smallest foreground-to-background distance the ramp is scaled by. Guards low-contrast and light
/// schemes, where the distance is tiny or negative, against a ramp that would make everything glow.
inline constexpr float MinimumContrast = 0.25f;

/// Where the ramp tops out, in units of the foreground-to-background distance: 1.35 means a colour
/// a third brighter than the default foreground glows at full strength.
inline constexpr float FullGlowAt = 1.35f;

/// Perceived brightness of @p c: Rec. 709 luma plus a chroma term.
/// @param c The colour.
/// @return Brightness, 0 for black, 1 for white, up to 1 + ChromaWeight for saturated bright colours.
[[nodiscard]] constexpr float perceivedBrightness(Rgb c) noexcept
{
    auto const luma = (0.2126f * c.r) + (0.7152f * c.g) + (0.0722f * c.b);
    auto const chroma = std::max({ c.r, c.g, c.b }) - std::min({ c.r, c.g, c.b });
    return luma + (ChromaWeight * chroma);
}

/// The bright pass's smoothstep ramp, in perceivedBrightness units: a glyph below @c low emits nothing,
/// one above @c high emits its full colour.
struct BrightPassRamp
{
    float low = 0.0f;  ///< Where glow begins.
    float high = 1.0f; ///< Where glow reaches full strength. Always above @c low.

    bool operator==(BrightPassRamp const&) const = default;
};

/// Places the bright-pass ramp relative to the palette.
/// @param foreground The default foreground colour (what ordinary text is drawn in).
/// @param background The default background colour.
/// @param threshold  Where glow begins, as a fraction of the foreground's distance from the background:
///                   0 lets everything brighter than the background glow, 1 only what is brighter than
///                   ordinary text. Clamped to [0, FullGlowAt).
/// @return The ramp the bright pass weights glyph colours by.
[[nodiscard]] constexpr BrightPassRamp brightPassRamp(Rgb foreground,
                                                      Rgb background,
                                                      float threshold) noexcept
{
    auto const backgroundBrightness = perceivedBrightness(background);
    auto const span = std::max(perceivedBrightness(foreground) - backgroundBrightness, MinimumContrast);
    auto const start = std::clamp(threshold, 0.0f, FullGlowAt - 0.05f);
    return BrightPassRamp {
        .low = backgroundBrightness + (span * start),
        .high = backgroundBrightness + (span * FullGlowAt),
    };
}

/// Whether the palette is one a glow can show on: a dark scheme, whose ordinary text is brighter than
/// its background. On a light scheme the composite's screen blend could only lighten an already light
/// page, so the renderer skips the glow passes outright.
/// @param foreground The default foreground colour.
/// @param background The default background colour.
/// @return True when the foreground is the brighter of the two.
[[nodiscard]] constexpr bool isDarkScheme(Rgb foreground, Rgb background) noexcept
{
    return perceivedBrightness(foreground) > perceivedBrightness(background);
}

/// GLSL's smoothstep.
/// @param edge0 Lower edge.
/// @param edge1 Upper edge (above @p edge0).
/// @param x     The value.
/// @return 0 below @p edge0, 1 above @p edge1, a cubic Hermite ease between.
[[nodiscard]] constexpr float smoothstep(float edge0, float edge1, float x) noexcept
{
    auto const t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - (2.0f * t));
}

/// How much of a glyph drawn in @p color the bright pass lets through (the shader's weighting).
/// @param color The glyph colour.
/// @param ramp  The palette-relative ramp (brightPassRamp).
/// @return The weight in [0, 1].
[[nodiscard]] constexpr float glowWeight(Rgb color, BrightPassRamp ramp) noexcept
{
    return smoothstep(ramp.low, ramp.high, perceivedBrightness(color));
}

/// Scales the configured intensity into the exposure curve's gain: at intensity 1 a lone bright glyph's
/// halo peaks at roughly a fifth of white, which is already a strong glow.
inline constexpr float ExposureGain = 2.0f;

/// The exposure curve's gain for a configured intensity, as the composite shader receives it.
/// @param intensity The configured strength, clamped to [0, 1].
/// @return The gain.
[[nodiscard]] constexpr float exposureGain(float intensity) noexcept
{
    return std::clamp(intensity, 0.0f, 1.0f) * ExposureGain;
}

/// The composite's exposure curve: maps accumulated glow to added light, linear for faint glow and
/// saturating towards 1 where glow piles up, so dense bright text cannot wash out its surroundings.
/// @param glow Accumulated, blurred glow of one channel (unbounded above).
/// @param gain The gain (exposureGain).
/// @return The light added, in [0, 1).
[[nodiscard]] inline float exposure(float glow, float gain) noexcept
{
    return 1.0f - std::exp(-glow * gain);
}

/// The glow targets are rendered at 1/DownsampleFactor of the item's size in each axis: the blur hides
/// the lost detail, and the bright and blur passes cost a quarter of the pixels.
inline constexpr int DownsampleFactor = 2;

/// One sample of a linear-sampling Gaussian: a bilinear fetch at @c offset texels (either side of the
/// centre) weighted by @c weight, standing in for two adjacent discrete taps.
struct BlurTap
{
    float offset = 0.0f; ///< Distance from the centre in texels.
    float weight = 0.0f; ///< Weight of the fetch (applied on each side for every tap but the centre).
};

/// The most taps a kernel has, the centre included. Fixed by the blur shader's uniform array.
inline constexpr std::size_t MaxBlurTaps = 12;

/// A separable Gaussian, folded into linear-sampling taps.
struct BlurKernel
{
    std::array<BlurTap, MaxBlurTaps> taps {}; ///< taps[0] is the centre (offset 0), sampled once.
    std::size_t count = 1;                    ///< How many entries of @c taps are in use.
};

/// The largest sigma a kernel of MaxBlurTaps represents without truncating the Gaussian before 3 sigma.
inline constexpr float MaxBlurSigma = static_cast<float>(2 * (MaxBlurTaps - 1)) / 3.0f;

/// Builds a normalized one-dimensional Gaussian kernel for the blur passes. Adjacent discrete taps are
/// merged pairwise into one bilinear fetch at their weighted centre, which halves the fetches while
/// sampling the same curve exactly.
/// @param sigma Standard deviation in texels of the target being blurred, clamped to (0, MaxBlurSigma].
/// @return The kernel; the centre weight plus twice every other weight sums to 1.
[[nodiscard]] inline BlurKernel gaussianKernel(float sigma) noexcept
{
    auto const s = std::clamp(sigma, 0.1f, MaxBlurSigma);
    auto const radius =
        std::min(static_cast<int>(std::ceil(3.0f * s)), static_cast<int>(2 * (MaxBlurTaps - 1)));
    auto const discrete = [s](int i) noexcept {
        auto const x = static_cast<float>(i);
        return std::exp(-(x * x) / (2.0f * s * s));
    };

    auto kernel = BlurKernel {};
    kernel.taps[0] = BlurTap { .offset = 0.0f, .weight = discrete(0) };
    auto total = discrete(0);
    for (auto const pair: std::views::iota(0, (radius + 1) / 2))
    {
        auto const first = (2 * pair) + 1;
        auto const w1 = discrete(first);
        auto const w2 = first + 1 <= radius ? discrete(first + 1) : 0.0f;
        auto const weight = w1 + w2;
        kernel.taps[kernel.count++] = BlurTap {
            .offset = ((static_cast<float>(first) * w1) + (static_cast<float>(first + 1) * w2)) / weight,
            .weight = weight,
        };
        total += 2.0f * weight;
    }
    for (auto& tap: std::span(kernel.taps).first(kernel.count))
        tap.weight /= total;
    return kernel;
}

/// The blur's sigma for a given cell height.
/// @param radius     The configured glow radius, in cell heights: how far the visible halo reaches.
/// @param cellHeight The cell height in device pixels.
/// @return Sigma in texels of the downsampled glow target (the halo reaches about three sigma).
[[nodiscard]] constexpr float blurSigma(float radius, float cellHeight) noexcept
{
    return (radius * cellHeight) / (3.0f * static_cast<float>(DownsampleFactor));
}

/// Maps an item-relative scissor onto the downsampled glow target, rounding outward so a partly covered
/// texel stays inside. The target holds the item's top-left corner at its own top-left, so rows are
/// counted from the top edge, where both agree, and turned back into a bottom-left origin afterwards.
/// @param rect       The scissor in item device pixels, bottom-left origin.
/// @param itemHeight The item's height in device pixels.
/// @param target     The glow target's height in texels.
/// @return The scissor in glow-target texels, bottom-left origin.
[[nodiscard]] constexpr ScissorRect downsampledScissor(ScissorRect const& rect,
                                                       int itemHeight,
                                                       int target) noexcept
{
    auto const top = itemHeight - (rect.y + rect.height); // distance from the item's top edge
    auto const left = rect.x / DownsampleFactor;
    auto const right = (rect.x + rect.width + DownsampleFactor - 1) / DownsampleFactor;
    auto const topTexel = std::max(0, top) / DownsampleFactor;
    auto const bottomTexel = (std::max(0, top + rect.height) + DownsampleFactor - 1) / DownsampleFactor;
    return ScissorRect {
        .x = left,
        .y = target - bottomTexel,
        .width = right - left,
        .height = bottomTexel - topTexel,
    };
}

/// The size of one glow target for an item of the given extent.
/// @param extent The item's extent in device pixels along one axis.
/// @return The target's extent along that axis, at least 1.
[[nodiscard]] constexpr int downsampledExtent(int extent) noexcept
{
    return std::max(1, (extent + DownsampleFactor - 1) / DownsampleFactor);
}

/// Whether a frame runs the glow at all: switched on, with some strength, on a dark scheme.
/// @param config     The profile's @c glow entry.
/// @param foreground The palette's default foreground.
/// @param background The palette's default background.
/// @return True if the glow is drawn.
[[nodiscard]] constexpr bool isShown(config::GlowConfig const& config,
                                     Rgb foreground,
                                     Rgb background) noexcept
{
    return config.enabled && exposureGain(config.intensity) > 0.0f && isDarkScheme(foreground, background);
}

/// @return @p color with its 8-bit channels scaled to [0, 1].
[[nodiscard]] constexpr Rgb rgbOf(vtbackend::RGBColor color) noexcept
{
    constexpr auto Scale = 1.0f / 255.0f;
    return Rgb { .r = static_cast<float>(color.red) * Scale,
                 .g = static_cast<float>(color.green) * Scale,
                 .b = static_cast<float>(color.blue) * Scale };
}

} // namespace contour::display::glow
