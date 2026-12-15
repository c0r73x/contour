// SPDX-License-Identifier: Apache-2.0
//
// Pins the agreement between the two stages of every RHI pipeline, read from the baked `.qsb` shaders'
// reflection data, so it needs no GPU or RHI context.
//
// OpenGL links a pipeline's stages into one program, and there a uniform block of one name must be
// declared identically in every stage that declares it; a mismatch fails the link ("uniform `ubuf'
// declared as type `Buf' and type `Buf'"). Vulkan, Metal and D3D compile each stage on its own and accept
// the mismatch, so a pipeline can work everywhere except on OpenGL, where it is never created. The text
// glow's bright pass shipped like that once. A stage that needs uniforms of its own declares a block of
// its own, at a binding of its own, as image.frag and glow_bright.frag do.

#include <QtCore/QFile>
#include <QtCore/QString>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <ranges>
#include <string_view>

#include <rhi/qshader.h>

namespace
{

/// One pipeline's pair of shader stages, as RhiRenderer and RhiGlow build them.
struct PipelineStages
{
    std::string_view name;     ///< The pipeline, for the failure message.
    std::string_view vertex;   ///< The vertex stage's baked shader, relative to the shader prefix.
    std::string_view fragment; ///< The fragment stage's baked shader, relative to the shader prefix.
};

constexpr auto Pipelines = std::array {
    PipelineStages { .name = "background", .vertex = "background.vert", .fragment = "background.frag" },
    PipelineStages { .name = "text", .vertex = "text.vert", .fragment = "text.frag" },
    PipelineStages { .name = "image", .vertex = "text.vert", .fragment = "image.frag" },
    PipelineStages { .name = "glow bright", .vertex = "text.vert", .fragment = "glow_bright.frag" },
    PipelineStages {
        .name = "glow bright rect", .vertex = "background.vert", .fragment = "glow_bright_rect.frag" },
    PipelineStages { .name = "glow blur", .vertex = "glow_fullscreen.vert", .fragment = "glow_blur.frag" },
    PipelineStages {
        .name = "glow composite", .vertex = "glow_composite.vert", .fragment = "glow_composite.frag" },
};

/// @return The reflection data of the baked shader @p name.
[[nodiscard]] QShaderDescription reflect(std::string_view name)
{
    auto const path = QStringLiteral(":/contour/display/shaders/%1.qsb")
                          .arg(QString::fromUtf8(name.data(), static_cast<qsizetype>(name.size())));
    QFile file(path);
    INFO("shader resource " << path.toStdString());
    REQUIRE(file.open(QIODevice::ReadOnly));
    auto const shader = QShader::fromSerialized(file.readAll());
    REQUIRE(shader.isValid());
    return shader.description();
}

} // namespace

TEST_CASE("rhi shaders: a uniform block both stages declare is declared identically", "[rhi][shader]")
{
    for (auto const& pipeline: Pipelines)
    {
        INFO("pipeline " << pipeline.name << " (" << pipeline.vertex << " + " << pipeline.fragment << ")");
        auto const vertexBlocks = reflect(pipeline.vertex).uniformBlocks();
        auto const fragmentBlocks = reflect(pipeline.fragment).uniformBlocks();
        for (auto const& vertexBlock: vertexBlocks)
        {
            auto const sameName = [&](QShaderDescription::UniformBlock const& block) {
                return block.blockName == vertexBlock.blockName;
            };
            auto const fragmentBlock = std::ranges::find_if(fragmentBlocks, sameName);
            if (fragmentBlock == fragmentBlocks.end())
                continue;
            INFO("uniform block " << vertexBlock.blockName.toStdString());
            CHECK(fragmentBlock->size == vertexBlock.size);
            CHECK(fragmentBlock->binding == vertexBlock.binding);
            CHECK(fragmentBlock->structName == vertexBlock.structName);
            CHECK(fragmentBlock->members == vertexBlock.members);
        }
    }
}

TEST_CASE("rhi shaders: stages bind distinct uniform blocks at distinct bindings", "[rhi][shader]")
{
    for (auto const& pipeline: Pipelines)
    {
        INFO("pipeline " << pipeline.name << " (" << pipeline.vertex << " + " << pipeline.fragment << ")");
        auto const vertexBlocks = reflect(pipeline.vertex).uniformBlocks();
        auto const fragmentBlocks = reflect(pipeline.fragment).uniformBlocks();
        for (auto const& vertexBlock: vertexBlocks)
            for (auto const& fragmentBlock: fragmentBlocks)
                if (fragmentBlock.binding == vertexBlock.binding)
                {
                    INFO("binding " << vertexBlock.binding);
                    CHECK(fragmentBlock.blockName == vertexBlock.blockName);
                }
    }
}
