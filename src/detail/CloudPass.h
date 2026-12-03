#pragma once

#include "detail/OwnedProgram.h"
#include "detail/RenderPass.h"
#include "detail/FullscreenPassGeometry.h"
namespace ayt::render::detail {
class CloudPass final:public RenderPass {
public:
 static constexpr uint8_t kViewId=54;
 std::string_view name()const override{return "Clouds";}
 uint32_t execute(PassExecContext& ctx)override;
    void destroyResources(BGFXAdapter& adapter) override;
private:
 FullscreenPassGeometry _geometry;
 OwnedProgram _program;
 bgfx::TextureHandle _noise=BGFX_INVALID_HANDLE,_weather=BGFX_INVALID_HANDLE;
 uint32_t _weatherSeed=0;
 uint32_t _seed=0;
};
}
