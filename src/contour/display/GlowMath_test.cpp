// SPDX-License-Identifier: Apache-2.0
//
// Unit tests for the glow's pure decisions (GlowMath.hpp): which colours glow and how much, the
// blur kernel, the exposure curve, and the downsampled geometry the RHI passes are built from.

#include <contour/display/GlowMath.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <numeric>
#include <ranges>
#include <span>

using Catch::Approx;
using contour::display::ScissorRect;
using namespace contour::display::glow;

namespace
{

constexpr auto Black = Rgb { .r = 0.0f, .g = 0.0f, .b = 0.0f };
constexpr auto DarkBackground = Rgb { .r = 0.11f, .g = 0.11f, .b = 0.13f };
constexpr auto LightGreyText = Rgb { .r = 0.75f, .g = 0.75f, .b = 0.75f };
constexpr auto White = Rgb { .r = 1.0f, .g = 1.0f, .b = 1.0f };
constexpr auto DimRed = Rgb { .r = 0.5f, .g = 0.0f, .b = 0.0f };
constexpr auto BrightRed = Rgb { .r = 1.0f, .g = 0.33f, .b = 0.33f };
constexpr auto BrightCyan = Rgb { .r = 0.33f, .g = 1.0f, .b = 1.0f };
constexpr auto Grey = Rgb { .r = 0.5f, .g = 0.5f, .b = 0.5f };

} // namespace

TEST_CASE("glow: perceived brightness counts chroma", "[glow]")
{
    CHECK(perceivedBrightness(Black) == Approx(0.0f));
    CHECK(perceivedBrightness(White) == Approx(1.0f));

    // A saturated colour reads brighter than a grey of the same luma (Helmholtz-Kohlrausch).
    auto const red = Rgb { .r = 1.0f, .g = 0.0f, .b = 0.0f };
    auto const greyOfSameLuma = Rgb { .r = 0.2126f, .g = 0.2126f, .b = 0.2126f };
    CHECK(perceivedBrightness(red) > perceivedBrightness(greyOfSameLuma));
    CHECK(perceivedBrightness(red) - perceivedBrightness(greyOfSameLuma) == Approx(ChromaWeight));
}

TEST_CASE("glow: brighter colours glow more", "[glow]")
{
    auto const ramp = brightPassRamp(LightGreyText, DarkBackground, contour::config::GlowConfig {}.threshold);

    SECTION("the ramp is ordered and sits above the background")
    {
        CHECK(ramp.low < ramp.high);
        CHECK(ramp.low > perceivedBrightness(DarkBackground));
    }

    SECTION("the background and dim colours do not glow")
    {
        CHECK(glowWeight(DarkBackground, ramp) == 0.0f);
        CHECK(glowWeight(DimRed, ramp) == 0.0f);
    }

    SECTION("ordinary text glows only faintly")
    {
        auto const textWeight = glowWeight(LightGreyText, ramp);
        CHECK(textWeight > 0.0f);
        CHECK(textWeight < 0.3f);
    }

    SECTION("bright and saturated colours glow at or near full strength")
    {
        CHECK(glowWeight(White, ramp) == Approx(1.0f));
        CHECK(glowWeight(BrightCyan, ramp) > 0.9f);
        CHECK(glowWeight(BrightRed, ramp) > glowWeight(DimRed, ramp));
    }

    SECTION("the weight never decreases as a grey brightens")
    {
        auto previous = 0.0f;
        for (auto const step: std::views::iota(0, 21))
        {
            auto const v = static_cast<float>(step) / 20.0f;
            auto const weight = glowWeight(Rgb { .r = v, .g = v, .b = v }, ramp);
            CHECK(weight >= previous);
            previous = weight;
        }
    }
}

TEST_CASE("glow: threshold moves where glowing starts", "[glow]")
{
    auto const permissive = brightPassRamp(LightGreyText, DarkBackground, 0.0f);
    auto const strict = brightPassRamp(LightGreyText, DarkBackground, 1.0f);
    CHECK(permissive.low < strict.low);
    CHECK(permissive.high == Approx(strict.high));
    CHECK(glowWeight(Grey, permissive) > glowWeight(Grey, strict));

    // Clamped below the top of the ramp, so the ramp never collapses or inverts.
    auto const extreme = brightPassRamp(LightGreyText, DarkBackground, 10.0f);
    CHECK(extreme.low < extreme.high);
}

TEST_CASE("glow: backgrounds glow by their colour, the default one never", "[glow]")
{
    // The bright pass replays the rect pass too, so a cell background is weighted like a glyph.
    for (auto const threshold: { 0.0f, 0.5f, contour::config::GlowConfig {}.threshold, 1.0f })
    {
        auto const ramp = brightPassRamp(LightGreyText, DarkBackground, threshold);
        CHECK(glowWeight(DarkBackground, ramp) == 0.0f);
    }

    auto const ramp = brightPassRamp(LightGreyText, DarkBackground, contour::config::GlowConfig {}.threshold);
    auto const brightSelection = Rgb { .r = 0.9f, .g = 0.9f, .b = 0.3f };
    CHECK(glowWeight(brightSelection, ramp) > 0.5f);
}

TEST_CASE("glow: low-contrast palettes keep a usable ramp", "[glow]")
{
    // Foreground barely above the background: the span is floored at MinimumContrast, so ordinary text
    // does not end up at full glow.
    auto const ramp = brightPassRamp(Grey, Rgb { .r = 0.48f, .g = 0.48f, .b = 0.48f }, 0.5f);
    CHECK(ramp.high - ramp.low >= MinimumContrast * (FullGlowAt - 0.5f) - 1e-5f);
    CHECK(glowWeight(Grey, ramp) < 0.5f);
}

TEST_CASE("glow: only dark schemes glow", "[glow]")
{
    CHECK(isDarkScheme(LightGreyText, DarkBackground));
    CHECK_FALSE(isDarkScheme(DarkBackground, LightGreyText));
    CHECK_FALSE(isDarkScheme(Grey, Grey));
}

TEST_CASE("glow: exposure is gentle and bounded", "[glow]")
{
    CHECK(exposureGain(0.0f) == 0.0f);
    CHECK(exposureGain(2.0f) == exposureGain(1.0f));
    CHECK(exposureGain(-1.0f) == 0.0f);

    auto const gain = exposureGain(0.5f);
    CHECK(exposure(0.0f, gain) == 0.0f);
    CHECK(exposure(0.05f, gain) == Approx(0.05f * gain).epsilon(0.05)); // near-linear for faint glow
    CHECK(exposure(100.0f, gain) <= 1.0f);                              // never past white
    CHECK(exposure(0.5f, gain) < exposure(1.0f, gain));
}

TEST_CASE("glow: gaussian kernel", "[glow]")
{
    for (auto const sigma: { 0.0f, 0.5f, 1.0f, 2.5f, 4.0f, MaxBlurSigma, 100.0f })
    {
        auto const kernel = gaussianKernel(sigma);
        auto const taps = std::span(kernel.taps).first(kernel.count);

        INFO("sigma " << sigma);
        REQUIRE(kernel.count >= 1);
        REQUIRE(kernel.count <= MaxBlurTaps);
        CHECK(taps[0].offset == 0.0f);

        // Normalized: the centre once, every other tap on both sides.
        auto const total =
            std::accumulate(taps.begin() + 1, taps.end(), taps[0].weight, [](float sum, BlurTap const& tap) {
                return sum + (2.0f * tap.weight);
            });
        CHECK(total == Approx(1.0f));

        // Offsets increase, weights fall off.
        for (auto const index: std::views::iota(std::size_t { 1 }, taps.size()))
        {
            CHECK(taps[index].offset > taps[index - 1].offset);
            if (index > 1)
                CHECK(taps[index].weight < taps[index - 1].weight);
        }
    }

    CHECK(gaussianKernel(1.0f).count < gaussianKernel(4.0f).count);
    CHECK(gaussianKernel(100.0f).count == gaussianKernel(MaxBlurSigma).count);
}

TEST_CASE("glow: blur sigma follows the cell", "[glow]")
{
    CHECK(blurSigma(0.0f, 20.0f) == 0.0f);
    CHECK(blurSigma(0.5f, 40.0f) == Approx(2.0f * blurSigma(0.5f, 20.0f)));
    // Three sigma of the downsampled target cover radius * cellHeight device pixels.
    CHECK(3.0f * blurSigma(0.5f, 24.0f) * static_cast<float>(DownsampleFactor) == Approx(12.0f));
}

TEST_CASE("glow: downsampled geometry", "[glow]")
{
    CHECK(downsampledExtent(0) == 1);
    CHECK(downsampledExtent(1) == 1);
    CHECK(downsampledExtent(100) == 50);
    CHECK(downsampledExtent(101) == 51);

    SECTION("a scissor covering the whole item covers the whole target")
    {
        auto const rect =
            downsampledScissor(ScissorRect { .x = 0, .y = 0, .width = 101, .height = 99 }, 99, 50);
        CHECK(rect.x == 0);
        CHECK(rect.y == 0);
        CHECK(rect.width == 51);
        CHECK(rect.height == 50);
    }

    SECTION("an odd-aligned scissor rounds outward")
    {
        // Item 100 px tall; the rect spans rows 11..30 from the top (bottom-left y = 69, height 20).
        auto const rect =
            downsampledScissor(ScissorRect { .x = 3, .y = 69, .width = 6, .height = 20 }, 100, 50);
        CHECK(rect.x == 1);     // floor(3 / 2)
        CHECK(rect.width == 4); // ceil(9 / 2) - 1
        // Top texel floor(11 / 2) = 5, bottom texel ceil(31 / 2) = 16.
        CHECK(rect.height == 11);
        CHECK(rect.y == 50 - 16);
    }

    SECTION("the item's top edge maps to the target's top edge with odd heights")
    {
        // Item 99 px tall in a 50-texel target: the target's top-left is the item's top-left.
        auto const rect =
            downsampledScissor(ScissorRect { .x = 0, .y = 89, .width = 10, .height = 10 }, 99, 50);
        CHECK(rect.y + rect.height == 50);
        CHECK(rect.height == 5);
    }
}

TEST_CASE("glow: shown only when enabled, with strength, on a dark scheme", "[glow]")
{
    auto config = contour::config::GlowConfig {};
    CHECK_FALSE(isShown(config, LightGreyText, DarkBackground)); // disabled by default

    config.enabled = true;
    CHECK(isShown(config, LightGreyText, DarkBackground));
    CHECK_FALSE(isShown(config, DarkBackground, LightGreyText)); // light scheme

    config.intensity = 0.0f;
    CHECK_FALSE(isShown(config, LightGreyText, DarkBackground));
    config.intensity = -1.0f;
    CHECK_FALSE(isShown(config, LightGreyText, DarkBackground));
}

TEST_CASE("glow: palette colours scale to unit range", "[glow]")
{
    auto const rgb = rgbOf(vtbackend::RGBColor { 255, 0, 51 });
    CHECK(rgb.r == Approx(1.0f));
    CHECK(rgb.g == 0.0f);
    CHECK(rgb.b == Approx(0.2f));
}
