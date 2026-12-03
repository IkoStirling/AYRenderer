// Analytic ray/plane regressions exercise the production SSR source.
// The oracle intersects a ray with a known plane; it does not replay SSR marching.
#if defined(_WIN32) && !defined(NOMINMAX)
#define NOMINMAX
#endif
#include <AYTest.h>
#include <AYRenderer.h>
#include <AYRenderer/SsrShaderSources.h>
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
using SsrPixel = std::array<float,4>;
#ifdef _WIN32
struct SsrAnalyticFixture {
    static constexpr uint16_t size = 64;
    static constexpr uint16_t sourceX = 32, sourceY = 32;
    HWND window = nullptr;
    BGFXAdapter adapter;
    ayt::shader::ShaderResourcePool pool;
    FullscreenPassGeometry geometry;
    std::vector<bgfx::TextureHandle> textures;
    bgfx::FrameBufferHandle target = BGFX_INVALID_HANDLE;
    bgfx::TextureHandle color = BGFX_INVALID_HANDLE, staging = BGFX_INVALID_HANDLE;
    // Outstanding GPU readback must outlive all test-local scope and shutdown.
    std::array<SsrPixel,size_t(size)*size> readbackPixels{};
    bool readbackFailed = false;
    ~SsrAnalyticFixture() {
        if(adapter.isInitialized()) {
            pool.shutdown(); geometry.destroy(adapter);
            if(bgfx::isValid(target)) bgfx::destroy(target);
            for(auto texture:textures) bgfx::destroy(texture);
            adapter.shutdown();
        }
        if(window) DestroyWindow(window);
    }
    bool initialize(const char* backend) {
        window=CreateWindowExW(0,L"STATIC",L"SSR analytic regression",WS_OVERLAPPED,
            0,0,size,size,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        if(!window) return false;
        BGFXInitParams init; init.nativeWindowHandle=window; init.width=init.height=size;
        init.vsync=false;init.msaa=0;
        init.backend=std::string(backend)=="d3d12"?Backend::Direct3D12:Backend::Direct3D11;
        if(!adapter.initialize(init)) return false;
        const auto expected=std::string(backend)=="d3d12"
            ?bgfx::RendererType::Direct3D12:bgfx::RendererType::Direct3D11;
        if(bgfx::getRendererType()!=expected) return false;
        const auto required=BGFX_CAPS_TEXTURE_READ_BACK|BGFX_CAPS_TEXTURE_BLIT;
        if((bgfx::getCaps()->supported&required)!=required) return false;
        pool.setShadercExecutable(AY_SHADER_SHADERC_HINT);
        pool.setBgfxIncludeDirs({AY_SHADER_BGFX_COMMON_HINT,AY_SHADER_BGFX_SRC_HINT});
        pool.resolvePlatformFromRenderer();
        if(!geometry.ensure(adapter)) return false;
        color=bgfx::createTexture2D(size,size,false,1,bgfx::TextureFormat::RGBA32F,
            BGFX_TEXTURE_RT|BGFX_SAMPLER_POINT|BGFX_SAMPLER_U_CLAMP|BGFX_SAMPLER_V_CLAMP);
        staging=bgfx::createTexture2D(size,size,false,1,bgfx::TextureFormat::RGBA32F,
            BGFX_TEXTURE_READ_BACK|BGFX_TEXTURE_BLIT_DST);
        for(auto handle:{color,staging}) if(bgfx::isValid(handle)) textures.push_back(handle);
        if(!bgfx::isValid(color)||!bgfx::isValid(staging)) return false;
        target=bgfx::createFrameBuffer(1,&color,false);
        return bgfx::isValid(target);
    }
    bgfx::TextureHandle grid(const std::vector<SsrPixel>& pixels) {
        const auto t=bgfx::createTexture2D(size,size,false,1,bgfx::TextureFormat::RGBA32F,
            BGFX_SAMPLER_POINT|BGFX_SAMPLER_U_CLAMP|BGFX_SAMPLER_V_CLAMP,
            bgfx::copy(pixels.data(),uint32_t(pixels.size()*sizeof(SsrPixel))));
        CHECK(bgfx::isValid(t));if(bgfx::isValid(t)) textures.push_back(t);return t;
    }
    bgfx::TextureHandle constant(SsrPixel pixel) {
        const auto t=bgfx::createTexture2D(1,1,false,1,bgfx::TextureFormat::RGBA32F,
            BGFX_SAMPLER_POINT,bgfx::copy(pixel.data(),sizeof(pixel)));
        CHECK(bgfx::isValid(t));if(bgfx::isValid(t)) textures.push_back(t);return t;
    }
    bool readColor() {
        if(readbackFailed)return false;
        bgfx::blit(255,staging,0,0,color);
        const auto ready=bgfx::readTexture(staging,readbackPixels.data());
        for(int frame=0;frame<120&&adapter.gpuFrameCounter()<ready;++frame)adapter.endFrame();
        const bool completed=adapter.gpuFrameCounter()>=ready;
        CHECK(completed);
        if(!completed)readbackFailed=true;
        return completed;
    }
};

// Distinct planes and colors provide a geometric oracle independent of the
// production loop/refinement count. All source coordinates are true projected
// texel-center positions for the selected camera projection.
constexpr float kOrthoExtent = 8.f;
enum class SsrCamera { Perspective, Orthographic, RotatedOrthographic };
enum class SsrPlaneMode { Solid, Sky, ForegroundFrame, ColumnColors, ForegroundStrip, UvColors };
struct SsrPlaneCase {
    const char* name;
    float z,maxDistance,thickness;
    uint8_t steps;
    bool expectedHit;
    SsrPlaneMode mode=SsrPlaneMode::Solid;
    SsrCamera camera=SsrCamera::Perspective;
};
struct SsrAnalyticHit { float distance,u,v;uint16_t x,y; };
SsrAnalyticHit planeOracle(const SsrPlaneCase& c,const FVector3& source,
    const FVector3& normal,const FVector3& direction) {
    const auto origin=source+normal*c.thickness;
    const float distance=(c.z-origin.z)/direction.z;
    const auto point=origin+direction*distance;
    const float extent=c.camera==SsrCamera::Perspective?point.z*std::tan(radians(30.f)):kOrthoExtent;
    const float u=.5f+.5f*point.x/extent;
    const float v=.5f-.5f*point.y/extent;
    return {distance,u,v,uint16_t(u*SsrAnalyticFixture::size),uint16_t(v*SsrAnalyticFixture::size)};
}

void runPlaneCases(const std::vector<SsrPlaneCase>& cases,
    std::vector<float>* measuredConfidence=nullptr) {
    const char* backend=std::getenv("AY_TAA_GPU_TEST");
    if(!backend||(std::string(backend)!="d3d11"&&std::string(backend)!="d3d12"))
        SKIP_TEST("Explicit isolated D3D11/12 required");
    SsrAnalyticFixture f;
    const bool initialized=f.initialize(backend);CHECK(initialized);if(!initialized)return;
    const auto program=f.pool.acquire(kSsrPhoskiaSource,kSsrCacheKey);
    CHECK(program.isValid());if(!program.isValid()) {
        for(const auto& error:f.pool.lastCompileErrors())std::cerr<<error<<'\n';return;
    }
    const auto albedo=f.constant({1,1,1,1}); // Metallic mirror makes BRDF oracle 1.
    const auto lut=f.constant({1,0,0,1});
    const auto noAo=f.constant({0,0,0,0});
    const std::array<uint8_t,24> black{};
    const auto cube=bgfx::createTextureCube(1,false,1,bgfx::TextureFormat::RGBA8,0,bgfx::copy(black.data(),24));
    CHECK(bgfx::isValid(cube));if(!bgfx::isValid(cube))return;f.textures.push_back(cube);
    constexpr uint16_t size=SsrAnalyticFixture::size;
    const float halfFov=std::tan(radians(30.f));
    const SsrPixel raw{.125f,.25f,.5f,1};
    for(const auto& c:cases) {
        const bool ortho=c.camera!=SsrCamera::Perspective;
        const bool rotated=c.camera==SsrCamera::RotatedOrthographic;
        const uint16_t sourceX=ortho?18:SsrAnalyticFixture::sourceX;
        const size_t sourceIndex=size_t(SsrAnalyticFixture::sourceY)*size+sourceX;
        const float sourceExtent=ortho?kOrthoExtent:2*halfFov;
        const FVector3 source{((sourceX+.5f)*2/size-1)*sourceExtent,-sourceExtent/size,2};
        const FVector3 direction=ortho?FVector3{.45f,0,std::sqrt(1.f-.45f*.45f)}
            :FVector3{.3f,0,std::sqrt(.91f)};
        const auto incident=ortho?FVector3{0,0,1}:source/source.length();
        const auto delta=direction-incident;
        const auto normal=delta/delta.length(); // reflect(incident, normal) == direction.
        const FVector3 eye=rotated?FVector3{100,-20,12}:FVector3{0,0,0};
        // The rotated camera faces +X with local right along -Z. Construct
        // world-space GBuffer measurements with the independent basis.
        const auto toWorldDirection=[&](FVector3 value) {
            return rotated?FVector3{value.z,value.y,-value.x}:value;
        };
        const auto view=lh::lookAt(eye,eye+toWorldDirection({0,0,1}),{0,1,0});
        const auto projection=ortho?lh::ortho(-kOrthoExtent,kOrthoExtent,-kOrthoExtent,kOrthoExtent,.1f,250)
            :lh::perspective(radians(60.f),1,.1f,250);
        const auto hit=planeOracle(c,source,normal,direction);
        // Intersection distance is independent of the production marching and
        // refinement loop. All new probes keep roughness, facing and border
        // factors at one, so the existing linear distance fade is isolated.
        const float expectedConfidence=c.expectedHit?1.f-hit.distance/c.maxDistance:0.f;
        // A converged high is at most half a thickness beyond the true hit.
        // Compare to that one-sided analytic interval, never to coarse bins.
        const float distanceError=c.expectedHit?c.thickness*.5f/c.maxDistance:0.f;
        CHECK(hit.distance>0&&hit.distance<c.maxDistance);
        CHECK(hit.u>.08f&&hit.u<.92f&&hit.v>.08f&&hit.v<.92f);
        if(c.mode==SsrPlaneMode::ColumnColors||c.mode==SsrPlaneMode::ForegroundStrip) CHECK(hit.x==40);
        std::vector<SsrPixel> positions(size_t(size)*size),normals(positions.size()),
            coverage(positions.size(),{0,0,0,1}),colors(positions.size(),{2,.5f,.125f,1});
        for(uint16_t y=0;y<size;++y)for(uint16_t x=0;x<size;++x) {
            const size_t i=size_t(y)*size+x;
            float z=c.mode==SsrPlaneMode::ForegroundFrame?1.f:c.z;
            if(c.mode==SsrPlaneMode::ForegroundStrip&&x==39)z=1;
            const float u=(x+.5f)/size,v=(y+.5f)/size;
            const float extent=ortho?kOrthoExtent:z*halfFov;
            const auto world=eye+toWorldDirection({(u*2-1)*extent,(1-v*2)*extent,z});
            const auto receiver=toWorldDirection({0,0,-1});
            positions[i]={world.x,world.y,world.z,1};
            normals[i]={receiver.x*.5f+.5f,receiver.y*.5f+.5f,receiver.z*.5f+.5f,.05f};
            if(c.mode==SsrPlaneMode::Sky){positions[i]={0,0,0,0};coverage[i]={0,0,0,0};}
            if(c.mode==SsrPlaneMode::ColumnColors||c.mode==SsrPlaneMode::ForegroundStrip)
                colors[i]=x==40?SsrPixel{0,2,0,1}:x==39?SsrPixel{2,0,0,1}:SsrPixel{0,0,2,1};
            if(c.mode==SsrPlaneMode::UvColors)
                colors[i]={(x+1.f)/size,(y+1.f)/size,.125f,1};
        }
        const auto worldSource=eye+toWorldDirection(source);
        const auto worldNormal=toWorldDirection(normal);
        positions[sourceIndex]={worldSource.x,worldSource.y,worldSource.z,1};
        normals[sourceIndex]={worldNormal.x*.5f+.5f,worldNormal.y*.5f+.5f,worldNormal.z*.5f+.5f,.05f};
        coverage[sourceIndex]={0,0,0,1};colors[sourceIndex]=raw;
        const SsrPixel hitColor=colors[size_t(hit.y)*size+hit.x];
        const auto world=f.grid(positions),normalTexture=f.grid(normals),surface=f.grid(coverage),scene=f.grid(colors);
        float confidenceMeasured=-1.f;
        for(int debug:{1,2,0}) {
            configureFullscreenPassView(f.adapter,0,f.target,0,0,size,size);
            f.geometry.bind(f.adapter);
            const auto texture=[&](const char* name,bgfx::TextureHandle t) {
                const auto b=program.getTextureBinding(name);CHECK(b!=ayt::shader::InvalidBinding);
                if(b!=ayt::shader::InvalidBinding)program.setTexture(program.getTextureStage(b),b,toShaderTexture(t));
            };
            const auto uniform=[&](const char* name,SsrPixel value) {
                const auto b=program.getUniformBinding(name);CHECK(b!=ayt::shader::InvalidBinding);
                if(b!=ayt::shader::InvalidBinding)program.setUniform(b,value.data(),16);
            };
            texture("worldPosition",world);texture("normalRoughness",normalTexture);
            texture("geometryCoverage",surface);texture("sceneColor",scene);texture("albedoMetallic",albedo);
            texture("brdfLut",lut);texture("ssaoTexture",noAo);texture("prefilteredSpecularCube",cube);
            float viewData[16],projectionData[16];
            toBgfxColumnMajor(view,viewData);toBgfxColumnMajor(projection,projectionData);
            program.setUniform(program.getUniformBinding("ssrViewMatrix"),viewData,64);
            program.setUniform(program.getUniformBinding("ssrProjectionMatrix"),projectionData,64);
            uniform("cameraPosition",{eye.x,eye.y,eye.z,0});uniform("traceParams",{1,c.maxDistance,c.thickness,float(c.steps)});
            uniform("materialParams",{0,.6f,float(debug),0});uniform("iblParams",{0,0,0,0});
            uniform("ssaoParams",{0,1.f/size,1.f/size,0});uniform("indirectParams",{0,1,.1f,4});
            uniform("indirectSamples",{1,0,0,0});
            f.adapter.setStateDepthTestAlways();program.submit({0,0});
            if(!f.readColor())return;
            const auto actual=f.readbackPixels[sourceIndex];SsrPixel expected{0,0,0,1};
            if(debug==1) {
                confidenceMeasured=actual[0];
                if(measuredConfidence)measuredConfidence->push_back(confidenceMeasured);
            }
            // Before asserting the improved fade, confirm nonzero hits sample
            // the independently projected texel. This rejects accidental
            // agreement caused by a wrong receiver, boundary or roughness gate.
            if(debug==2&&c.mode==SsrPlaneMode::UvColors&&confidenceMeasured>.0001f)
                for(int channel=0;channel<3;++channel)
                    CHECK_FLOAT_EQ(actual[channel]/confidenceMeasured,hitColor[channel],.0005f);
            for(int channel=0;channel<3;++channel) expected[channel]=debug==1?expectedConfidence:
                (debug==0?raw[channel]:0)+hitColor[channel]*expectedConfidence;
            std::cerr<<"[SSR plane oracle] "<<backend<<' '<<c.name<<" debug="<<debug
                <<" trueDistance="<<hit.distance<<" uv="<<hit.u<<','<<hit.v
                <<" pixel="<<hit.x<<','<<hit.y<<" expected="<<expected[0]<<','<<expected[1]<<','<<expected[2]
                <<" actual="<<actual[0]<<','<<actual[1]<<','<<actual[2]<<'\n';
            for(int channel=0;channel<4;++channel) {
                CHECK(std::isfinite(actual[channel]));
                if(channel==3) CHECK_FLOAT_EQ(actual[channel],expected[channel],.0005f);
                else {
                    const float interval=debug==1?distanceError:hitColor[channel]*distanceError;
                    CHECK(actual[channel]<=expected[channel]+.0005f);
                    CHECK(actual[channel]>=expected[channel]-interval-.0005f);
                }
            }
        }
    }
}
#endif

TEST_SUITE(AYRenderer_SsrAnalyticGpu)
TEST_CASE(near_far_and_thin_visible_planes_have_analytic_reflection_hits) {
#ifdef _WIN32
    runPlaneCases({{"near-thin",10.13f,30,.02f,48,true},
        {"far-thin",80.13f,200,.02f,48,true},
        {"max-stride-min-thickness",10.13f,200,.001f,8,true},
        {"wide-thickness-control",80.13f,200,.2f,48,true}});
#else
    SKIP_TEST("Windows real-device test");
#endif
}
TEST_CASE(empty_sky_and_foreground_frame_are_true_geometric_misses) {
#ifdef _WIN32
    runPlaneCases({{"empty-sky",10.13f,30,.02f,48,false,SsrPlaneMode::Sky},
        {"already-behind-foreground",10.13f,30,.02f,48,false,SsrPlaneMode::ForegroundFrame}});
#else
    SKIP_TEST("Windows real-device test");
#endif
}
TEST_CASE(refined_color_comes_from_the_same_ray_endpoint_as_hit_depth) {
#ifdef _WIN32
    runPlaneCases({{"high-endpoint-uv",2.393f,30,.2f,8,true,SsrPlaneMode::ColumnColors}});
#else
    SKIP_TEST("Windows real-device test");
#endif
}
// Separate candidate: a foreground silhouette at z=1 has no positive ray
// intersection because this reflection starts at z~2 and travels toward +Z.
// It must not erase the visible z=2.393 hit in column 40. Do not treat this
// broader depth-discontinuity case as fixed solely by increasing refinements.
TEST_CASE(foreground_depth_step_does_not_erase_a_visible_farther_hit) {
#ifdef _WIN32
    runPlaneCases({{"foreground-strip",2.393f,30,.2f,8,true,SsrPlaneMode::ForegroundStrip}});
#else
    SKIP_TEST("Windows real-device test");
#endif
}
TEST_CASE(reflection_distance_fade_is_independent_of_steps_and_continuous_at_step_boundaries) {
#ifdef _WIN32
    std::vector<float> observed;
    // Each of these planes has a positive, interior, front-facing analytic hit.
    // The two boundary planes differ by .009539 world Z and straddle t=7.5.
    // Their physical linear fade changes by .000333, not one whole 8-step bin.
    runPlaneCases({
        {"distance-steps-8",10.13f,30,.02f,8,true,SsrPlaneMode::UvColors},
        {"distance-steps-32",10.13f,30,.02f,32,true,SsrPlaneMode::UvColors},
        {"distance-steps-64",10.13f,30,.02f,64,true,SsrPlaneMode::UvColors},
        {"distance-boundary-before",9.14665419f,30,.02f,8,true,SsrPlaneMode::UvColors},
        {"distance-boundary-after",9.15619358f,30,.02f,8,true,SsrPlaneMode::UvColors},
        {"distance-last-interval-8",28.70717751f,30,.02f,8,true,SsrPlaneMode::UvColors},
        {"distance-last-interval-64",28.70717751f,30,.02f,64,true,SsrPlaneMode::UvColors}},
        &observed);
    CHECK(observed.size()==7);if(observed.size()!=7)return;
    // The initial five nonzero ranges should already pass on the old shader,
    // establishing actual hits separately from the intended red fade checks.
    for(size_t i=0;i<5;++i) CHECK(observed[i]>.5f&&observed[i]<.9f);
    CHECK(observed[6]>.03f&&observed[6]<.1f); // Confirm late hit with fine steps.
    CHECK_FLOAT_EQ(observed[0],observed[1],.001f);
    CHECK_FLOAT_EQ(observed[0],observed[2],.001f);
    CHECK(std::abs(observed[3]-observed[4])<.001f);
    CHECK(observed[5]>.03f&&observed[5]<.1f); // Coarse last bin must not erase it.
#else
    SKIP_TEST("Windows real-device test");
#endif
}
TEST_CASE(orthographic_off_axis_reflection_follows_parallel_camera_rays) {
#ifdef _WIN32
    runPlaneCases({
        {"off-axis-ortho",10.13f,30,.02f,32,true,SsrPlaneMode::UvColors,SsrCamera::Orthographic},
        {"rotated-off-axis-ortho",10.13f,30,.02f,32,true,SsrPlaneMode::UvColors,SsrCamera::RotatedOrthographic}});
#else
    SKIP_TEST("Windows real-device test");
#endif
}
TEST_SUITE_END
} // namespace

// Out-only append to Test_SsrAnalyticGpu.cpp; production source stays unchanged.
namespace {
#ifdef _WIN32
enum class IndirectPlaneMode { Solid, Sky, ColumnColors, ForegroundStrip, EmptyStrip };
struct IndirectPlaneCase { const char* name;float distance,thickness;IndirectPlaneMode mode; };
void runIndirectPlaneCases(const std::vector<IndirectPlaneCase>& cases)
{
    const char* backend=std::getenv("AY_TAA_GPU_TEST");
    if(!backend || (std::string(backend)!="d3d11" && std::string(backend)!="d3d12"))
        SKIP_TEST("Explicit isolated D3D11/12 required");
    SsrAnalyticFixture f;const bool initialized=f.initialize(backend);CHECK(initialized);if(!initialized)return;
    const auto program=f.pool.acquire(kSsrPhoskiaSource,kSsrCacheKey);
    CHECK(program.isValid());if(!program.isValid()){
        for(const auto& error:f.pool.lastCompileErrors())std::cerr<<error<<'\n';return;
    }
    const auto albedo=f.constant({1,1,1,0}),lut=f.constant({0,0,0,0}),noAo=f.constant({0,0,0,0});
    const std::array<uint8_t,24> black{};
    const auto cube=bgfx::createTextureCube(1,false,1,bgfx::TextureFormat::RGBA8,0,bgfx::copy(black.data(),24));
    CHECK(bgfx::isValid(cube));if(!bgfx::isValid(cube))return;f.textures.push_back(cube);
    constexpr uint16_t size=SsrAnalyticFixture::size;
    constexpr size_t sourceIndex=size_t(32)*size+32;
    constexpr float maxDistance=8;constexpr uint8_t steps=4;
    const float halfFov=std::tan(radians(30.f));
    const FVector3 source{2*halfFov/size,-2*halfFov/size,2};
    const FVector3 direction{.3f,0,std::sqrt(.91f)};
    // For ONE cosine sample: radius=sqrt(.5), angle=0, so D=(T+N)/sqrt2.
    // With reference +Y this analytic N gives exactly the chosen positive-Z D.
    const FVector3 normal{(direction.x-direction.z)/std::sqrt(2.f),0,
        (direction.x+direction.z)/std::sqrt(2.f)};
    for(const auto& c:cases){
        const auto origin=source+normal*c.thickness;
        const float planeZ=origin.z+direction.z*c.distance;
        const auto hit=origin+direction*c.distance;
        const float hitU=.5f+.5f*hit.x/(hit.z*halfFov),hitV=.5f-.5f*hit.y/(hit.z*halfFov);
        const uint16_t hitX=uint16_t(hitU*size),hitY=uint16_t(hitV*size);
        CHECK(c.distance>0 && c.distance<maxDistance);
        CHECK(hitU>.08f && hitU<.92f && hitV>.08f && hitV<.92f);
        CHECK(hitX>SsrAnalyticFixture::sourceX+1);
        if(c.mode==IndirectPlaneMode::ColumnColors)CHECK(hitX==39);
        if(c.mode==IndirectPlaneMode::ForegroundStrip || c.mode==IndirectPlaneMode::EmptyStrip)CHECK(hitX==41);
        std::vector<SsrPixel> positions(size_t(size)*size),normals(positions.size()),
            coverage(positions.size(),{0,0,0,1}),colors(positions.size(),{2,.5f,.125f,1});
        for(uint16_t y=0;y<size;++y)for(uint16_t x=0;x<size;++x){
            const auto i=size_t(y)*size+x;const float u=(x+.5f)/size,v=(y+.5f)/size;
            const bool stripe=x==40;
            float z=planeZ;
            if(c.mode==IndirectPlaneMode::ForegroundStrip && stripe)z=1;
            positions[i]={(2*u-1)*z*halfFov,(1-2*v)*z*halfFov,z,1};
            normals[i]={.5f,.5f,0,1}; // -Z faces the incoming positive-Z ray.
            if(c.mode==IndirectPlaneMode::Sky || (c.mode==IndirectPlaneMode::EmptyStrip && stripe)){
                coverage[i]={0,0,0,0};positions[i]={0,0,0,0};
            }
            if(c.mode==IndirectPlaneMode::ColumnColors)
                colors[i]=x==hitX?SsrPixel{0,2,0,1}:SsrPixel{2,0,0,1};
        }
        positions[sourceIndex]={source.x,source.y,source.z,1};
        normals[sourceIndex]={normal.x*.5f+.5f,.5f,normal.z*.5f+.5f,1};
        coverage[sourceIndex]={0,0,0,1};colors[sourceIndex]={0,0,0,1};
        const auto hitColor=colors[size_t(hitY)*size+hitX];
        const auto world=f.grid(positions),normalTexture=f.grid(normals),surface=f.grid(coverage),scene=f.grid(colors);
        configureFullscreenPassView(f.adapter,0,f.target,0,0,size,size);f.geometry.bind(f.adapter);
        const auto texture=[&](const char* name,bgfx::TextureHandle t){
            const auto b=program.getTextureBinding(name);CHECK(b!=ayt::shader::InvalidBinding);
            if(b!=ayt::shader::InvalidBinding)program.setTexture(program.getTextureStage(b),b,toShaderTexture(t));
        };
        const auto uniform=[&](const char* name,SsrPixel value){
            const auto b=program.getUniformBinding(name);CHECK(b!=ayt::shader::InvalidBinding);
            if(b!=ayt::shader::InvalidBinding)program.setUniform(b,value.data(),16);
        };
        texture("worldPosition",world);texture("normalRoughness",normalTexture);texture("geometryCoverage",surface);
        texture("sceneColor",scene);texture("albedoMetallic",albedo);texture("brdfLut",lut);
        texture("ssaoTexture",noAo);texture("prefilteredSpecularCube",cube);
        float view[16],projection[16];toBgfxColumnMajor(Float4x4::identity(),view);
        toBgfxColumnMajor(lh::perspective(radians(60.f),1,.1f,250),projection);
        program.setUniform(program.getUniformBinding("ssrViewMatrix"),view,64);
        program.setUniform(program.getUniformBinding("ssrProjectionMatrix"),projection,64);
        uniform("cameraPosition",{0,0,0,0});uniform("traceParams",{0,8,.2f,4}); // Specular OFF.
        uniform("materialParams",{0,.6f,0,0});uniform("iblParams",{0,0,0,0});
        uniform("ssaoParams",{0,1.f/size,1.f/size,0});uniform("indirectSamples",{1,0,0,0});
        uniform("indirectParams",{1,maxDistance,c.thickness,float(steps)});
        f.adapter.setStateDepthTestAlways();program.submit({0,0});if(!f.readColor())return;
        const auto actual=f.readbackPixels[sourceIndex];
        const bool visible=c.mode!=IndirectPlaneMode::Sky;
        const float fade=visible?1-c.distance/maxDistance:0;
        // A valid same-plane high must satisfy |deltaZ|<thickness. This gives
        // an independent geometric one-sided radiance interval; it does NOT
        // replay the production coarse step or refinement count in the oracle.
        const float fadeBound=visible?c.thickness/std::abs(direction.z)/maxDistance:0;
        std::cerr<<"[Indirect analytic] "<<backend<<' '<<c.name<<" t="<<c.distance<<" planeZ="<<planeZ
            <<" hit="<<hitX<<','<<hitY<<" uv="<<hitU<<','<<hitV<<" fade="<<fade
            <<" actual="<<actual[0]<<','<<actual[1]<<','<<actual[2]<<','<<actual[3]<<'\n';
        for(size_t channel=0;channel<3;++channel){
            const float expected=hitColor[channel]*.96f*fade;
            const float interval=hitColor[channel]*.96f*fadeBound;
            CHECK(std::isfinite(actual[channel]));
            CHECK(actual[channel]<=expected+.0005f);
            CHECK(actual[channel]>=expected-interval-.0005f);
        }
        CHECK_FLOAT_EQ(actual[3],1.f,.0005f);
    }
}
#endif
}
TEST_SUITE(AYRenderer_IndirectAnalyticGpu)
TEST_CASE(single_ray_distance_weight_preserves_the_last_coarse_interval){
#ifdef _WIN32
    runIndirectPlaneCases({{"last-bin-hit",7.13f,.2f,IndirectPlaneMode::Solid},
        {"interior-hit",3.13f,.2f,IndirectPlaneMode::Solid},
        {"empty-sky-control",7.13f,.2f,IndirectPlaneMode::Sky}});
#else
    SKIP_TEST("Windows real-device test");
#endif
}
TEST_CASE(single_ray_color_uses_the_valid_refined_endpoint){
#ifdef _WIN32
    runIndirectPlaneCases({{"high-endpoint-color",1.98f,.2f,IndirectPlaneMode::ColumnColors}});
#else
    SKIP_TEST("Windows real-device test");
#endif
}
TEST_CASE(single_ray_invalid_midpoints_do_not_replace_the_valid_receiver){
#ifdef _WIN32
    runIndirectPlaneCases({{"foreground-midpoint",2.6f,.1f,IndirectPlaneMode::ForegroundStrip},
        {"uncovered-midpoint",2.6f,.1f,IndirectPlaneMode::EmptyStrip}});
#else
    SKIP_TEST("Windows real-device test");
#endif
}
TEST_SUITE_END
