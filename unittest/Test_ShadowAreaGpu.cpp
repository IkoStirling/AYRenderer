// Production area-shadow shaders must distinguish far R32F occluders from clear.
#if defined(_WIN32) && !defined(NOMINMAX)
#define NOMINMAX
#endif
#include <AYTest.h>
#include <AYRenderer.h>
#include <AYRenderer/PerformanceShaderSources.h>
#include <AYRenderer/VolumetricShaderSources.h>
#include <AYShader/ShaderResourcePool.h>
#include "detail/BGFXAdapter.h"
#include "detail/BgfxMatrix.h"
#include "detail/FullscreenPassGeometry.h"
#include "detail/GpuResources.h"
#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#endif

namespace {
using namespace ayt::render;
using namespace ayt::render::detail;
using namespace ayt::math;
using AreaPixel=std::array<float,4>;
#ifdef _WIN32
struct ShadowAreaFixture {
    static constexpr uint16_t size=4,atlasSize=16;
    HWND window=nullptr;
    BGFXAdapter adapter;
    ayt::shader::ShaderResourcePool pool;
    FullscreenPassGeometry geometry;
    bgfx::TextureHandle color=BGFX_INVALID_HANDLE,staging=BGFX_INVALID_HANDLE;
    bgfx::FrameBufferHandle target=BGFX_INVALID_HANDLE;
    std::vector<bgfx::TextureHandle> textures;
    std::array<AreaPixel,size_t(size)*size> readbackPixels{};
    bool readbackFailed=false;
    ~ShadowAreaFixture() {
        if(adapter.isInitialized()) {
            geometry.destroy(adapter);pool.shutdown();
            if(bgfx::isValid(target))bgfx::destroy(target);
            for(auto texture:textures)bgfx::destroy(texture);
            adapter.shutdown(); // Member readbackPixels is still alive here.
        }
        if(window)DestroyWindow(window);
    }
    bool initialize(const char* backend) {
        window=CreateWindowExW(0,L"STATIC",L"Area shadow sentinel regression",WS_OVERLAPPED,
            0,0,64,64,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        if(!window)return false;
        BGFXInitParams init;init.nativeWindowHandle=window;init.width=init.height=64;
        init.vsync=false;init.msaa=0;
        init.backend=std::string(backend)=="d3d12"?Backend::Direct3D12:Backend::Direct3D11;
        if(!adapter.initialize(init))return false;
        const auto expected=std::string(backend)=="d3d12"
            ?bgfx::RendererType::Direct3D12:bgfx::RendererType::Direct3D11;
        if(bgfx::getRendererType()!=expected)return false;
        const auto required=BGFX_CAPS_TEXTURE_BLIT|BGFX_CAPS_TEXTURE_READ_BACK;
        if((bgfx::getCaps()->supported&required)!=required)return false;
        pool.setShadercExecutable(AY_SHADER_SHADERC_HINT);
        pool.setBgfxIncludeDirs({AY_SHADER_BGFX_COMMON_HINT,AY_SHADER_BGFX_SRC_HINT});
        pool.resolvePlatformFromRenderer();
        if(!geometry.ensure(adapter))return false;
        color=adapter.createRenderTargetTexture2D(size,size,bgfx::TextureFormat::RGBA32F,BGFX_SAMPLER_POINT);
        staging=bgfx::createTexture2D(size,size,false,1,bgfx::TextureFormat::RGBA32F,
            BGFX_TEXTURE_READ_BACK|BGFX_TEXTURE_BLIT_DST);
        for(auto t:{color,staging})if(bgfx::isValid(t))textures.push_back(t);
        if(!bgfx::isValid(color)||!bgfx::isValid(staging))return false;
        target=bgfx::createFrameBuffer(1,&color,false);
        return bgfx::isValid(target);
    }
    bgfx::TextureHandle constant(AreaPixel value) {
        const auto result=bgfx::createTexture2D(1,1,false,1,bgfx::TextureFormat::RGBA32F,
            BGFX_SAMPLER_POINT,bgfx::copy(value.data(),sizeof(value)));
        CHECK(bgfx::isValid(result));if(bgfx::isValid(result))textures.push_back(result);
        return result;
    }
    bgfx::TextureHandle atlas(int mode) {
        // Float value is authored directly; no production depth encoder is used.
        constexpr float farOccluder=.9999995f;
        static_assert(farOccluder<1.f&&farOccluder>.999999f);
        std::array<float,size_t(atlasSize)*atlasSize> values;
        values.fill(mode==0||mode==2?1.f:farOccluder);
        if(mode==2)values[8*atlasSize+8]=farOccluder; // Center blocker only.
        if(mode==3)values[8*atlasSize+8]=1.f; // Search-ring blockers only.
        constexpr uint64_t sampler=BGFX_SAMPLER_POINT|BGFX_SAMPLER_U_CLAMP|BGFX_SAMPLER_V_CLAMP;
        if(!bgfx::isTextureValid(0,false,1,bgfx::TextureFormat::R32F,sampler))return BGFX_INVALID_HANDLE;
        const auto result=bgfx::createTexture2D(atlasSize,atlasSize,false,1,bgfx::TextureFormat::R32F,
            sampler,bgfx::copy(values.data(),sizeof(values)));
        CHECK(bgfx::isValid(result));if(bgfx::isValid(result))textures.push_back(result);
        return result;
    }
    bool read() {
        if(readbackFailed)return false;
        bgfx::blit(255,staging,0,0,color);
        const auto ready=bgfx::readTexture(staging,readbackPixels.data());
        for(int i=0;i<120&&adapter.gpuFrameCounter()<ready;++i)adapter.endFrame();
        const bool completed=adapter.gpuFrameCounter()>=ready;CHECK(completed);
        if(!completed)readbackFailed=true;
        return completed;
    }
};
#endif

TEST_SUITE(AYRenderer_ShadowAreaGpu)
TEST_CASE(area_shadow_far_occluders_and_exact_clear_use_distinct_gpu_paths) {
#ifdef _WIN32
    const char* backend=std::getenv("AY_TAA_GPU_TEST");
    if(!backend||(std::string(backend)!="d3d11"&&std::string(backend)!="d3d12"))
        SKIP_TEST("Explicit isolated D3D11/12 required");
    ShadowAreaFixture f;const bool initialized=f.initialize(backend);CHECK(initialized);if(!initialized)return;
    const auto white=f.constant({1,1,1,1}),black=f.constant({0,0,0,1}),zero=f.constant({0,0,0,0});
    const auto albedo=f.constant({1,1,1,0}),normal=f.constant({.5f,.5f,0,1});
    for(auto t:{white,black,zero,albedo,normal})if(!bgfx::isValid(t))return;
    std::array<bgfx::TextureHandle,4> atlases;
    for(int mode=0;mode<4;++mode){atlases[mode]=f.atlas(mode);CHECK(bgfx::isValid(atlases[mode]));if(!bgfx::isValid(atlases[mode]))return;}
    // Controlled projection samples the center of atlas texel (8,8), avoiding
    // a half-texel boundary. Its homogeneous W gives receiver distance 100.
    Float4x4 shadow=Float4x4::identity();
    for(int r=0;r<4;++r)for(int c=0;c<4;++c)shadow(r,c)=0;
    shadow(0,3)=6.25f;shadow(1,3)=-6.25f;shadow(2,3)=100;shadow(3,3)=100;
    float shadowUpload[16],identity[16];toBgfxColumnMajor(shadow,shadowUpload);
    toBgfxColumnMajor(Float4x4::identity(),identity);
    // Independent perspective inverse: an authored .9999995 depth at
    // near=.1/far=100 lies below distance 100 by much more than bias .001.
    const double encoded=double(.9999995f);
    const double blocker=.1*100/(100-(encoded*2-1)*(100-.1));
    CHECK(blocker+.001<100);
    for(bool volume:{false,true}) {
        const auto program=volume?f.pool.acquire(kVolumetricPhoskiaSource,kVolumetricCacheKey)
            :f.pool.acquire(kPerformanceSurfaceSource,"area_sentinel_surface_probe_v1");
        CHECK(program.isValid());if(!program.isValid())return;
        for(int mode=0;mode<4;++mode) {
            configureFullscreenPassView(f.adapter,0,f.target,0,0,f.size,f.size);f.geometry.bind(f.adapter);
            const auto tex=[&](const char* name,bgfx::TextureHandle t){const auto b=program.getTextureBinding(name);
                CHECK(b!=ayt::shader::InvalidBinding);if(b!=ayt::shader::InvalidBinding)program.setTexture(program.getTextureStage(b),b,toShaderTexture(t));};
            const auto u=[&](const char* name,AreaPixel value){const auto b=program.getUniformBinding(name);
                CHECK(b!=ayt::shader::InvalidBinding);if(b!=ayt::shader::InvalidBinding)program.setUniform(b,value.data(),16);};
            const auto matrix=[&](const char* name,const float* value){const auto b=program.getUniformBinding(name);
                CHECK(b!=ayt::shader::InvalidBinding);if(b!=ayt::shader::InvalidBinding)program.setUniform(b,value,64);};
            const float minFilterRadius=mode==3?4.f:0.f;
            if(!volume) {
                tex("surfaceAlbedo",albedo);tex("surfaceNormal",normal);tex("surfacePosition",black);tex("surfaceCoverage",white);
                tex("contactPosition",black);tex("contactCoverage",zero);tex("shadowAtlas",atlases[mode]);tex("patternGobo",white);tex("iesAtlas",white);
                u("performancePosition",{0,0,-2,10});u("performanceDirection",{0,0,1,0});u("performanceColor",{10,0,0,0});
                u("performanceCone",{.95f,.8f,.75f,0});u("performanceRight",{1,0,0,0});u("performanceUp",{0,1,0,0});
                u("performancePatternSettings",{0,0,1,0});u("performanceLens",{0,1,0,0});u("performanceIesSettings",{0,0,0,0});
                u("performancePatternOptics",{0,1,0,0});u("performanceEye",{0,0,-1,0});u("performanceContact",{0,0,0,0});
                matrix("performanceViewProjection",identity);matrix("performanceView",identity);matrix("performanceShadow",shadowUpload);
                u("performanceShadowRect",{0,0,1,1});u("performanceShadowSettings",{1,0,minFilterRadius,1.f/f.atlasSize});
                u("performanceShadowArea",{.1f,.1f,100,1});u("performanceShadowAreaOptions",{8,1.f/f.atlasSize,.001f,4});
            } else {
                tex("sceneColor",black);tex("worldPosition",black);tex("geometryCoverage",zero);tex("shadowAtlas",atlases[mode]);
                tex("patternGobo",white);tex("iesAtlas",white);tex("fogDensityAtlas",zero);
                matrix("fogInverseViewProjection",identity);matrix("fogView",identity);
                for(const char* name:{"fogShadow0","fogShadow1","fogShadow2"})matrix(name,shadowUpload);
                for(const char* name:{"fogShadowRect0","fogShadowRect1","fogShadowRect2"})u(name,{0,0,1,1});
                u("fogDensityGrid",{0,0,0,0});u("fogIntegration",{0,0,0,0});u("fogCamera",{0,0,0,1});
                u("fogMedium",{.1f,.8f,0,100});u("fogOptions",{32,0,0,0});u("fogCenter",{0,0,0,0});u("fogExtent",{10,10,10,0});
                u("fogTint",{1,1,1,0});u("fogNoise",{0,0,0,0});u("fogLightPosition",{0,0,0,0});u("fogLightDirection",{0,0,1,0});
                u("fogLightColor",{12.5663706f,12.5663706f,12.5663706f,0});u("fogSpot",{0,0,0,0});
                u("fogPatternSettings",{0,0,1,0});u("fogLens",{0,1,0,0});u("fogIesSettings",{0,0,0,0});
                u("fogPatternOptics",{0,1,minFilterRadius,1.f/f.atlasSize});u("fogPatternRight",{1,0,0,0});u("fogPatternUp",{0,1,0,0});
                u("fogLightBoundsCenter",{0,0,0,0});u("fogLightBoundsExtent",{10000,10000,10000,0});
                u("fogShadowParams",{0,0,0,1});u("fogShadowArea",{.1f,.1f,100,1});u("fogShadowAreaOptions",{8,1.f/f.atlasSize,.001f,4});
            }
            f.adapter.setStateDepthTestAlways();program.submit({0,0});if(!f.read())return;
            const float lit=volume?.8f*(1.f-std::exp(-.1f)):float(.97/3.141592653589793*1.6);
            const float expected=mode==0?lit:0.f;
            for(const auto& pixel:f.readbackPixels) {
                for(float component:pixel)CHECK(std::isfinite(component));
                CHECK_FLOAT_EQ(pixel[0],expected,.0001f);
                CHECK_FLOAT_EQ(pixel[1],volume?expected:0.f,.0001f);CHECK_FLOAT_EQ(pixel[2],volume?expected:0.f,.0001f);
                CHECK_FLOAT_EQ(pixel[3],volume?1.f:0.f,.00001f);
            }
            std::cerr<<"[AreaShadowSentinel] "<<backend<<" volume="<<volume<<" mode="<<mode
                <<" authoredBlockerDistance="<<blocker<<" expected="<<expected<<" actual="<<f.readbackPixels[0][0]<<'\n';
        }
    }
#else
    SKIP_TEST("Windows real-device test");
#endif
}
TEST_SUITE_END
} // namespace
