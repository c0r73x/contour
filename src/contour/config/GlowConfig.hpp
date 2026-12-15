// SPDX-License-Identifier: Apache-2.0
#pragma once

namespace contour::config
{

/// Glow: a soft bloom around bright glyphs and coloured cell backgrounds, scaled by how much brighter each
/// is than the profile's own foreground. Only shown on dark color schemes.
struct GlowConfig
{
    bool enabled { false };    ///< Whether bright text glows at all.
    float intensity { 0.5f };  ///< Strength of the glow, 0.0 (none) to 1.0.
    float threshold { 0.85f }; ///< Where glow starts, 0.0 (background brightness) to 1.0 (foreground's).
    float radius { 0.5f };     ///< Reach of the glow, in cell heights, 0.0 to 1.0.

    bool operator==(GlowConfig const&) const = default;
};

} // namespace contour::config
