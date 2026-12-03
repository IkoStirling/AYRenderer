#pragma once

#include "detail/OwnedProgram.h"
#include "detail/RenderPass.h"
#include "detail/FullscreenPassGeometry.h"
#include "AYShader/ShaderResource.h"
namespace ayt::render::detail {
class SsrPass final : public RenderPass {
public:
    static constexpr uint8_t kViewId = 32;
    std::string_view name() const override { return "SSR"; }
    uint32_t execute(PassExecContext& ctx) override;
    void destroyResources(BGFXAdapter& adapter) override;
private:
    FullscreenPassGeometry _geometry;
    OwnedProgram _program;
    bgfx::TextureHandle _blackCube = BGFX_INVALID_HANDLE;
    bgfx::TextureHandle _fallbackBrdf = BGFX_INVALID_HANDLE;
};
}
