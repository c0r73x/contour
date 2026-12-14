// SPDX-License-Identifier: Apache-2.0
#include <contour/display/Logging.hpp>
#include <contour/display/RhiGlow.hpp>
#include <contour/display/RhiVertexLayout.hpp>

#include <QtCore/QString>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
#include <vector>

namespace contour::display
{

namespace
{
    namespace rl = rhilayout;

    static_assert(rl::GlowBlurTapCount == glow::MaxBlurTaps, "glow_blur.frag's u_taps must hold every tap");

    QString const TextVertexShaderPath = QStringLiteral(":/contour/display/shaders/text.vert.qsb");
    QString const BrightFragmentShaderPath = QStringLiteral(":/contour/display/shaders/glow_bright.frag.qsb");
    QString const FullscreenVertexShaderPath =
        QStringLiteral(":/contour/display/shaders/glow_fullscreen.vert.qsb");
    QString const BlurFragmentShaderPath = QStringLiteral(":/contour/display/shaders/glow_blur.frag.qsb");
    QString const CompositeVertexShaderPath =
        QStringLiteral(":/contour/display/shaders/glow_composite.vert.qsb");
    QString const CompositeFragmentShaderPath =
        QStringLiteral(":/contour/display/shaders/glow_composite.frag.qsb");

    /// How a glow pipeline blends into its target.
    enum class GlowBlend : uint8_t
    {
        Replace,  ///< The blur passes overwrite every texel.
        Additive, ///< The bright pass: overlapping glyphs add their light.
        Screen,   ///< The composite: lightens, never past white.
    };

    /// How a glow pipeline relates to the depth buffer of the pass it runs in.
    enum class GlowDepth : uint8_t
    {
        None,          ///< Offscreen glow target: no depth attachment.
        SceneTerminal, ///< The scene graph pass: tested like the terminal's own draws, never written.
    };

    /// Everything that distinguishes one glow pipeline from another.
    struct GlowPipelineDesc
    {
        QString const* vertexShader = nullptr;
        QString const* fragmentShader = nullptr;
        GlowBlend blend = GlowBlend::Replace;
        GlowDepth depth = GlowDepth::None;
        QRhiVertexInputLayout const* inputLayout = nullptr; ///< Null for the generated-vertex passes.
        char const* debugName = "";
    };

    [[nodiscard]] QRhiGraphicsPipeline::TargetBlend targetBlend(GlowBlend mode) noexcept
    {
        auto blend = QRhiGraphicsPipeline::TargetBlend {};
        switch (mode)
        {
            case GlowBlend::Replace: blend.enable = false; break;
            case GlowBlend::Additive:
                blend.enable = true;
                blend.srcColor = QRhiGraphicsPipeline::One;
                blend.dstColor = QRhiGraphicsPipeline::One;
                blend.srcAlpha = QRhiGraphicsPipeline::One;
                blend.dstAlpha = QRhiGraphicsPipeline::One;
                break;
            case GlowBlend::Screen:
                blend.enable = true;
                blend.srcColor = QRhiGraphicsPipeline::One;
                blend.dstColor = QRhiGraphicsPipeline::OneMinusSrcColor;
                blend.srcAlpha = QRhiGraphicsPipeline::One;
                blend.dstAlpha = QRhiGraphicsPipeline::OneMinusSrcAlpha;
                break;
        }
        return blend;
    }

    /// Builds one glow pipeline.
    /// @return The pipeline, or null (logged) if a shader or the pipeline failed.
    [[nodiscard]] QRhiResourcePtr<QRhiGraphicsPipeline> createGlowPipeline(
        QRhi* rhi,
        QRhiRenderPassDescriptor* rpDesc,
        QRhiShaderResourceBindings* layoutSrb,
        GlowPipelineDesc const& desc)
    {
        auto const vertexShader = RhiRenderer::loadShader(*desc.vertexShader);
        auto const fragmentShader = RhiRenderer::loadShader(*desc.fragmentShader);
        if (!vertexShader.isValid() || !fragmentShader.isValid())
            return {};

        auto pipeline = QRhiResourcePtr<QRhiGraphicsPipeline> { rhi->newGraphicsPipeline() };
        pipeline->setTopology(QRhiGraphicsPipeline::Triangles);
        if (desc.depth == GlowDepth::SceneTerminal)
        {
            // Same depth state as the terminal's own pipelines (see RhiRenderer::createPipeline), so the
            // composite sits at the terminal's depth slot and anything the scene graph drew in front of
            // the item stays in front of its glow too.
            pipeline->setDepthTest(true);
            pipeline->setDepthWrite(false);
            pipeline->setDepthOp(QRhiGraphicsPipeline::LessOrEqual);
        }
        pipeline->setFlags(QRhiGraphicsPipeline::UsesScissor);
        pipeline->setTargetBlends({ targetBlend(desc.blend) });
        pipeline->setShaderStages({
            { QRhiShaderStage::Vertex, vertexShader },
            { QRhiShaderStage::Fragment, fragmentShader },
        });
        pipeline->setVertexInputLayout(desc.inputLayout != nullptr ? *desc.inputLayout
                                                                   : QRhiVertexInputLayout {});
        pipeline->setShaderResourceBindings(layoutSrb);
        pipeline->setRenderPassDescriptor(rpDesc);
        if (!pipeline->create())
        {
            errorLog()("Failed to create RHI glow {} pipeline.", desc.debugName);
            return {};
        }
        return pipeline;
    }

    /// @return A dynamic uniform buffer of @p size bytes, or null (logged) on failure.
    [[nodiscard]] QRhiResourcePtr<QRhiBuffer> createUniformBuffer(QRhi* rhi, quint32 size)
    {
        auto buffer = QRhiResourcePtr<QRhiBuffer> { rhi->newBuffer(
            QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, size) };
        if (!buffer->create())
        {
            errorLog()("Failed to create RHI glow uniform buffer.");
            return {};
        }
        return buffer;
    }

    /// @param fragmentUniforms A uniform block for the fragment stage alone, bound at
    ///                         rl::GlowBrightUniformBinding; null for none.
    /// @return Bindings for a uniform block at 0 and a sampled texture at 1, or null (logged) on failure.
    [[nodiscard]] QRhiResourcePtr<QRhiShaderResourceBindings> createSamplingSrb(
        QRhi* rhi,
        QRhiBuffer* uniforms,
        QRhiTexture* texture,
        QRhiSampler* sampler,
        QRhiBuffer* fragmentUniforms = nullptr)
    {
        auto bindings = std::vector {
            QRhiShaderResourceBinding::uniformBuffer(0,
                                                     QRhiShaderResourceBinding::VertexStage
                                                         | QRhiShaderResourceBinding::FragmentStage,
                                                     uniforms),
            QRhiShaderResourceBinding::sampledTexture(
                1, QRhiShaderResourceBinding::FragmentStage, texture, sampler),
        };
        if (fragmentUniforms != nullptr)
            bindings.push_back(QRhiShaderResourceBinding::uniformBuffer(
                rl::GlowBrightUniformBinding, QRhiShaderResourceBinding::FragmentStage, fragmentUniforms));
        auto srb = QRhiResourcePtr<QRhiShaderResourceBindings> { rhi->newShaderResourceBindings() };
        srb->setBindings(bindings.begin(), bindings.end());
        if (!srb->create())
        {
            errorLog()("Failed to create RHI glow shader resource bindings.");
            return {};
        }
        return srb;
    }

    /// The glow targets' format: half floats where the GPU renders to them, so stacked glow keeps its
    /// gradation instead of clipping at 1 before the exposure curve has seen it.
    [[nodiscard]] QRhiTexture::Format targetFormat(QRhi* rhi) noexcept
    {
        return rhi->isTextureFormatSupported(QRhiTexture::RGBA16F) ? QRhiTexture::RGBA16F
                                                                   : QRhiTexture::RGBA8;
    }

} // namespace

void RhiGlow::setReference(glow::Rgb foreground, glow::Rgb background, float cellHeight) noexcept
{
    _foreground = foreground;
    _background = background;
    _cellHeight = cellHeight;
}

bool RhiGlow::isActive() const noexcept
{
    return glow::isShown(_settings, _foreground, _background);
}

void RhiGlow::releaseResources() noexcept
{
    _composite = {};
    _compositeRpDesc = nullptr;
    _blurUniforms = {};
    _blurSrbs = {};
    _blurPipeline.reset();
    _blurSigma = 0.0f;
    _blurUniformsSize = {};
    _bright = {};
    _brightParameters.reset();
    _brightAtlas = nullptr;
    _linearSampler.reset();
    _targets = {};
    _targetRpDesc.reset();
    _targetSize = {};
    _rhi = nullptr;
    _hasComposite = false;
}

bool RhiGlow::ensureTargets(QRhi* rhi, QSize itemPixelSize)
{
    if (rhi != _rhi)
    {
        releaseResources();
        _rhi = rhi;
    }

    if (!_linearSampler)
    {
        _linearSampler.reset(rhi->newSampler(QRhiSampler::Linear,
                                             QRhiSampler::Linear,
                                             QRhiSampler::None,
                                             QRhiSampler::ClampToEdge,
                                             QRhiSampler::ClampToEdge));
        if (!_linearSampler->create())
        {
            errorLog()("Failed to create RHI glow sampler.");
            _linearSampler.reset();
            return false;
        }
    }

    auto const targetSize = QSize(glow::downsampledExtent(itemPixelSize.width()),
                                  glow::downsampledExtent(itemPixelSize.height()));
    if (targetSize == _targetSize && _targets[0].renderTarget && _targets[1].renderTarget)
        return true;

    // A new size: every view of the old textures (render targets, the blur and composite bindings) goes too.
    _targetSize = {};
    _blurSrbs = {};
    _composite.srb.reset();
    _blurUniformsSize = {};
    for (auto& target: _targets)
    {
        target = {};
        target.texture.reset(rhi->newTexture(
            targetFormat(rhi), targetSize, 1, QRhiTexture::RenderTarget | QRhiTexture::UsedAsTransferSource));
        if (!target.texture->create())
        {
            errorLog()(
                "Failed to create RHI glow texture of size {}x{}.", targetSize.width(), targetSize.height());
            target = {};
            return false;
        }
        target.renderTarget.reset(rhi->newTextureRenderTarget(
            QRhiTextureRenderTargetDescription(QRhiColorAttachment(target.texture.get()))));
        if (!_targetRpDesc)
            _targetRpDesc.reset(target.renderTarget->newCompatibleRenderPassDescriptor());
        target.renderTarget->setRenderPassDescriptor(_targetRpDesc.get());
        if (!target.renderTarget->create())
        {
            errorLog()("Failed to create RHI glow render target.");
            target = {};
            return false;
        }
    }
    _targetSize = targetSize;
    return true;
}

bool RhiGlow::ensurePipelines(Frame const& frame)
{
    auto* const rhi = frame.rhi;

    // Bright pass: the text pipeline's vertex stage and layout, the glow's fragment stage. Its bindings
    // name the atlas, which is replaced on every atlas resize.
    if (!_bright.uniformBuffer)
        _bright.uniformBuffer = createUniformBuffer(rhi, rl::TextUniformBlockSize);
    if (!_brightParameters)
        _brightParameters = createUniformBuffer(rhi, rl::GlowBrightUniformBlockSize);
    if (!_bright.uniformBuffer || !_brightParameters)
        return false;
    if (!_bright.srb || _brightAtlas != frame.atlas)
    {
        _bright.srb = createSamplingSrb(
            rhi, _bright.uniformBuffer.get(), frame.atlas, frame.atlasSampler, _brightParameters.get());
        _brightAtlas = _bright.srb ? frame.atlas : nullptr;
    }
    if (!_bright.srb)
        return false;
    if (!_bright.pipeline)
        _bright.pipeline = createGlowPipeline(rhi,
                                              _targetRpDesc.get(),
                                              _bright.srb.get(),
                                              GlowPipelineDesc {
                                                  .vertexShader = &TextVertexShaderPath,
                                                  .fragmentShader = &BrightFragmentShaderPath,
                                                  .blend = GlowBlend::Additive,
                                                  .depth = GlowDepth::None,
                                                  .inputLayout = frame.textLayout,
                                                  .debugName = "bright",
                                              });

    // Blur passes: target 0 -> target 1 horizontally, then back vertically.
    for (auto const pass: std::views::iota(0, 2))
    {
        if (!_blurUniforms[pass])
            _blurUniforms[pass] = createUniformBuffer(rhi, rl::GlowBlurUniformBlockSize);
        if (!_blurUniforms[pass])
            return false;
        if (!_blurSrbs[pass])
            _blurSrbs[pass] = createSamplingSrb(
                rhi, _blurUniforms[pass].get(), _targets[pass].texture.get(), _linearSampler.get());
        if (!_blurSrbs[pass])
            return false;
    }
    if (!_blurPipeline)
        _blurPipeline = createGlowPipeline(rhi,
                                           _targetRpDesc.get(),
                                           _blurSrbs[0].get(),
                                           GlowPipelineDesc {
                                               .vertexShader = &FullscreenVertexShaderPath,
                                               .fragmentShader = &BlurFragmentShaderPath,
                                               .blend = GlowBlend::Replace,
                                               .depth = GlowDepth::None,
                                               .inputLayout = nullptr,
                                               .debugName = "blur",
                                           });

    // Composite: built against the scene graph's pass, rebuilt when that changes.
    if (!_composite.uniformBuffer)
        _composite.uniformBuffer = createUniformBuffer(rhi, rl::GlowCompositeUniformBlockSize);
    if (!_composite.uniformBuffer)
        return false;
    if (!_composite.srb)
        _composite.srb = createSamplingSrb(
            rhi, _composite.uniformBuffer.get(), _targets[0].texture.get(), _linearSampler.get());
    if (!_composite.srb)
        return false;
    if (!_composite.pipeline || _compositeRpDesc != frame.sceneRpDesc)
    {
        _composite.pipeline = createGlowPipeline(rhi,
                                                 frame.sceneRpDesc,
                                                 _composite.srb.get(),
                                                 GlowPipelineDesc {
                                                     .vertexShader = &CompositeVertexShaderPath,
                                                     .fragmentShader = &CompositeFragmentShaderPath,
                                                     .blend = GlowBlend::Screen,
                                                     .depth = GlowDepth::SceneTerminal,
                                                     .inputLayout = nullptr,
                                                     .debugName = "composite",
                                                 });
        _compositeRpDesc = _composite.pipeline ? frame.sceneRpDesc : nullptr;
    }

    return _bright.pipeline && _blurPipeline && _composite.pipeline;
}

void RhiGlow::uploadBlurUniforms(QRhiResourceUpdateBatch* updates)
{
    auto const sigma = glow::blurSigma(_settings.radius, _cellHeight);
    if (sigma == _blurSigma && _targetSize == _blurUniformsSize)
        return;
    _blurSigma = sigma;
    _blurUniformsSize = _targetSize;

    auto const kernel = glow::gaussianKernel(sigma);
    auto taps = std::array<float, 4 * rl::GlowBlurTapCount> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, kernel.count))
    {
        taps[(4 * index) + 0] = kernel.taps[index].offset;
        taps[(4 * index) + 1] = kernel.taps[index].weight;
    }
    taps[2] = static_cast<float>(kernel.count); // u_taps[0].z

    auto const texelX = 1.0f / static_cast<float>(_targetSize.width());
    auto const texelY = 1.0f / static_cast<float>(_targetSize.height());
    auto const directions = std::array {
        std::array { texelX, 0.0f, texelX, texelY },
        std::array { 0.0f, texelY, texelX, texelY },
    };
    for (auto const pass: std::views::iota(0, 2))
    {
        updates->updateDynamicBuffer(
            _blurUniforms[pass].get(), rl::GlowBlurDirectionOffset, rl::Vec4Size, directions[pass].data());
        updates->updateDynamicBuffer(
            _blurUniforms[pass].get(), rl::GlowBlurTapsOffset, sizeof(taps), taps.data());
    }
}

void RhiGlow::record(Frame const& frame)
{
    _hasComposite = false;
    if (!isActive() || frame.glyphs.empty() || frame.rhi == nullptr || frame.commandBuffer == nullptr
        || frame.sceneRpDesc == nullptr || frame.textVertices == nullptr || frame.atlas == nullptr
        || frame.itemPixelSize.isEmpty())
        return;

    if (!ensureTargets(frame.rhi, frame.itemPixelSize) || !ensurePipelines(frame))
        return;

    auto* const cb = frame.commandBuffer;
    auto* const updates = frame.rhi->nextResourceUpdateBatch();

    // Bright pass: the text pass's own transform, over a target whose texel is DownsampleFactor pixels.
    auto const coveredWidth = static_cast<float>(_targetSize.width() * glow::DownsampleFactor);
    auto const coveredHeight = static_cast<float>(_targetSize.height() * glow::DownsampleFactor);
    auto projection = frame.rhi->clipSpaceCorrMatrix();
    projection.ortho(0.0f, coveredWidth, coveredHeight, 0.0f, -1.0f, 1.0f);
    auto const brightMvp = projection * frame.modelMatrix;
    updates->updateDynamicBuffer(
        _bright.uniformBuffer.get(), rl::TextUniformTransformOffset, rl::Mat4Size, brightMvp.constData());
    auto const ramp = glow::brightPassRamp(_foreground, _background, _settings.threshold);
    auto const rampData = std::array { ramp.low, ramp.high, glow::ChromaWeight, 0.0f };
    updates->updateDynamicBuffer(
        _brightParameters.get(), rl::GlowBrightRampOffset, rl::Vec4Size, rampData.data());
    auto const atlasSize = frame.atlas->pixelSize();
    auto const atlasTexel = std::array { 1.0f / static_cast<float>(std::max(1, atlasSize.width())),
                                         1.0f / static_cast<float>(std::max(1, atlasSize.height())),
                                         0.0f,
                                         0.0f };
    updates->updateDynamicBuffer(
        _brightParameters.get(), rl::GlowBrightAtlasTexelOffset, rl::Vec4Size, atlasTexel.data());

    uploadBlurUniforms(updates);

    // Composite: the scene pass's transform; the item's extent within the (rounded-up) glow texture.
    auto const compositeMvp = frame.itemToClip * frame.modelMatrix;
    auto const itemData = std::array {
        static_cast<float>(frame.itemPixelSize.width()),
        static_cast<float>(frame.itemPixelSize.height()),
        frame.rhi->isYUpInFramebuffer() ? 1.0f : 0.0f,
        glow::exposureGain(_settings.intensity),
    };
    auto const uvScale = std::array {
        static_cast<float>(frame.itemPixelSize.width()) / coveredWidth,
        static_cast<float>(frame.itemPixelSize.height()) / coveredHeight,
        0.0f,
        0.0f,
    };
    updates->updateDynamicBuffer(_composite.uniformBuffer.get(),
                                 rl::GlowCompositeTransformOffset,
                                 rl::Mat4Size,
                                 compositeMvp.constData());
    updates->updateDynamicBuffer(
        _composite.uniformBuffer.get(), rl::GlowCompositeItemOffset, rl::Vec4Size, itemData.data());
    updates->updateDynamicBuffer(
        _composite.uniformBuffer.get(), rl::GlowCompositeUvScaleOffset, rl::Vec4Size, uvScale.data());

    auto const fullViewport = QRhiViewport(
        0.0f, 0.0f, static_cast<float>(_targetSize.width()), static_cast<float>(_targetSize.height()));
    auto const fullScissor = QRhiScissor(0, 0, _targetSize.width(), _targetSize.height());

    // Bright pass.
    cb->beginPass(_targets[0].renderTarget.get(), QColor(0, 0, 0, 0), { 1.0f, 0 }, updates);
    cb->setGraphicsPipeline(_bright.pipeline.get());
    cb->setViewport(fullViewport);
    cb->setShaderResources(_bright.srb.get());
    for (auto const& glyph: frame.glyphs)
    {
        cb->setScissor(glyph.scissor
                           ? toRhiScissor(glow::downsampledScissor(
                                 *glyph.scissor, frame.itemPixelSize.height(), _targetSize.height()))
                           : fullScissor);
        auto const input =
            QRhiCommandBuffer::VertexInput(frame.textVertices, glyph.firstVertex * rl::TextVertexStride);
        cb->setVertexInput(0, 1, &input);
        cb->draw(glyph.vertexCount);
    }
    cb->endPass();

    // Blur passes: 0 -> 1 horizontally, 1 -> 0 vertically.
    for (auto const pass: std::views::iota(0, 2))
    {
        cb->beginPass(_targets[1 - pass].renderTarget.get(), QColor(0, 0, 0, 0), { 1.0f, 0 });
        cb->setGraphicsPipeline(_blurPipeline.get());
        cb->setViewport(fullViewport);
        cb->setScissor(fullScissor);
        cb->setShaderResources(_blurSrbs[pass].get());
        cb->draw(3);
        cb->endPass();
    }

    _hasComposite = true;
}

void RhiGlow::drawComposite(QRhiCommandBuffer* commandBuffer)
{
    if (!_hasComposite)
        return;
    commandBuffer->setShaderResources(_composite.srb.get());
    commandBuffer->draw(6);
    _hasComposite = false;
}

} // namespace contour::display
