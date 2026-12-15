// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <contour/display/GlowMath.hpp>
#include <contour/display/RhiRenderer.hpp>
#include <contour/display/ScissorRect.hpp>

#include <QtGui/QMatrix4x4>
#include <QtGui/rhi/qrhi.h>

#include <array>
#include <optional>
#include <span>

namespace contour::display
{

/// The glow's GPU half (the decisions live in GlowMath.hpp).
///
/// Three offscreen passes run in prepare(), before the scene graph opens its render pass: the bright pass
/// replays the frame's glyph quads and filled rectangles (coloured backgrounds) into a half-resolution
/// target, keeping only what is brighter than ordinary text, and two blur passes spread that horizontally
/// then vertically. The composite then draws the blurred glow over the terminal inside the scene graph's
/// pass, screen-blended.
///
/// Settings and the palette reference are reconfigured live (a config reload, a theme switch, OSC 10/11),
/// which is why they have setters: the object is two states of one glow, not two glows.
class RhiGlow
{
  public:
    /// One of the terminal's passes, as the bright pass replays it.
    struct Source
    {
        QRhiBuffer* vertices = nullptr;                ///< The pass's uploaded vertices for this frame.
        QRhiVertexInputLayout const* layout = nullptr; ///< The pass's vertex input layout.
    };

    /// What the offscreen passes need from the frame the renderer just staged.
    struct Frame
    {
        QRhi* rhi = nullptr;                               ///< The scene graph's QRhi.
        QRhiCommandBuffer* commandBuffer = nullptr;        ///< This frame's command buffer.
        QRhiRenderPassDescriptor* sceneRpDesc = nullptr;   ///< The scene graph pass the composite joins.
        QSize itemPixelSize;                               ///< The item's extent in device pixels.
        QMatrix4x4 modelMatrix;                            ///< The renderer's model matrix.
        QMatrix4x4 itemToClip;                             ///< The scene pass's item-local -> clip transform.
        QRhiTexture* atlas = nullptr;                      ///< The glyph atlas.
        QRhiSampler* atlasSampler = nullptr;               ///< The atlas's sampler.
        std::array<Source, glow::GlowSourceCount> sources; ///< The replayed passes, by glow::GlowSource.
        std::span<glow::GlowDraw const> draws;             ///< The frame's rect and text draws, in order.
    };

    /// @param settings The profile's glow settings.
    explicit RhiGlow(config::GlowConfig settings) noexcept: _settings { settings } {}

    /// Live reconfiguration from a config reload.
    /// @param settings The new settings.
    void setSettings(config::GlowConfig settings) noexcept { _settings = settings; }

    /// @return True if the glow is switched on at all, before the palette is consulted.
    [[nodiscard]] bool isEnabled() const noexcept { return _settings.enabled; }

    /// Live reconfiguration of what the glow is measured against: the palette changes with the theme and
    /// with OSC 10/11, the cell height with the font size.
    /// @param foreground The default foreground colour.
    /// @param background The default background colour.
    /// @param cellHeight The cell height in device pixels.
    void setReference(glow::Rgb foreground, glow::Rgb background, float cellHeight) noexcept;

    /// @return True if this frame should run the glow at all (enabled, on a dark scheme).
    [[nodiscard]] bool isActive() const noexcept;

    /// Records the bright and blur passes and uploads the composite's uniforms. Must run in prepare(),
    /// outside any render pass. Leaves the glow inactive for this frame on any resource failure.
    /// @param frame The staged frame.
    void record(Frame const& frame);

    /// @return True if record() produced a glow this frame, so drawComposite() has something to draw.
    [[nodiscard]] bool hasComposite() const noexcept { return _hasComposite; }

    /// @return The composite pipeline, for the caller to compute the pane scissor against.
    [[nodiscard]] QRhiGraphicsPipeline* compositePipeline() const noexcept
    {
        return _composite.pipeline.get();
    }

    /// Draws the composite inside the scene graph's pass. The caller has bound compositePipeline() and set
    /// the viewport and scissor; this binds the glow texture and draws.
    /// @param commandBuffer The command buffer the scene graph pass records on.
    void drawComposite(QRhiCommandBuffer* commandBuffer);

    /// Releases every GPU resource (the QRhi is going away).
    void releaseResources() noexcept;

  private:
    /// One half-resolution glow target.
    struct Target
    {
        QRhiResourcePtr<QRhiTexture> texture;                  ///< The colour texture.
        QRhiResourcePtr<QRhiTextureRenderTarget> renderTarget; ///< Renders into @c texture.
    };

    [[nodiscard]] bool ensureTargets(QRhi* rhi, QSize itemPixelSize);
    [[nodiscard]] bool ensurePipelines(Frame const& frame);
    void recordBrightPass(Frame const& frame);
    void recordBlurPass(QRhiCommandBuffer* cb, int pass, QRhiResourceUpdateBatch* updates);
    void uploadBlurUniforms(QRhiResourceUpdateBatch* updates);

    config::GlowConfig _settings;
    glow::Rgb _foreground { .r = 0.8f, .g = 0.8f, .b = 0.8f };
    glow::Rgb _background {};
    float _cellHeight = 16.0f;

    QRhi* _rhi = nullptr;           ///< The QRhi every resource below belongs to.
    QSize _targetSize;              ///< The glow targets' size in texels.
    std::array<Target, 2> _targets; ///< [0] bright and final glow, [1] the horizontal blur.
    QRhiResourcePtr<QRhiRenderPassDescriptor> _targetRpDesc; ///< Shared by both targets (same format).
    QRhiResourcePtr<QRhiSampler> _linearSampler; ///< Bilinear, clamped: the blur's linear-sampling taps.

    /// The bright pipelines, by glow::GlowSource: background.vert + glow_bright_rect.frag for the rect pass,
    /// text.vert + glow_bright.frag for the text pass. Both additive, into the same target.
    std::array<RhiPipeline, glow::GlowSourceCount> _bright;
    QRhiResourcePtr<QRhiBuffer> _brightParameters; ///< The bright fragment stages' block (ramp, atlas texel).
    QRhiTexture* _brightAtlas = nullptr; ///< The atlas the text bright pipeline's srb was built against.
    QRhiResourcePtr<QRhiGraphicsPipeline> _blurPipeline; ///< glow_fullscreen.vert + glow_blur.frag.
    std::array<QRhiResourcePtr<QRhiShaderResourceBindings>, 2>
        _blurSrbs;                                            ///< [0] reads target 0, [1] target 1.
    std::array<QRhiResourcePtr<QRhiBuffer>, 2> _blurUniforms; ///< [0] horizontal, [1] vertical.
    float _blurSigma = 0.0f; ///< The sigma _blurUniforms hold (re-uploaded on change).
    QSize _blurUniformsSize; ///< The target size _blurUniforms hold.

    RhiPipeline _composite;                               ///< glow_composite.vert/.frag, screen blend.
    QRhiRenderPassDescriptor* _compositeRpDesc = nullptr; ///< The scene pass _composite was built for.

    bool _hasComposite = false;
};

} // namespace contour::display
