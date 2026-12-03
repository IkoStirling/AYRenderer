#include "AYTest.h"
#include "detail/TAAPass.h"
#include "detail/MotionVectorPass.h"
#include "detail/GBufferPass.h"
#include "detail/GBufferLayout.h"
#include "detail/SkyboxPass.h"
#include "detail/LightingPass.h"
#include "detail/PassExecContext.h"
#include "detail/BgfxMatrix.h"
#include "AYShader/ShaderResourcePool.h"
#include "detail/RigidInstancing.h"
#include "detail/ShadowCaster.h"
#include "detail/RenderViewOrder.h"
#include <cstring>

#include <array>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <vector>
#include <bx/uint32_t.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace {

using namespace ayt::render::detail;
constexpr uint16_t kSize = 32;
using Pixel = std::array<float, 4>;

// Author the documented temporal wire format. Depth/visibility/color oracles
// still come from the independent scene geometry and previous test inputs.
float fixtureMotionCode(float ndcDepth, float ndcFootprint, bool perspective=false) {
    if(ndcDepth<0 || ndcDepth>1 || ndcFootprint>=.05f)return 0;
    const float encoded=perspective?1-ndcDepth:ndcDepth;
    const float root=std::sqrt(ndcFootprint/std::max(std::abs(encoded),4.f/16777215.f));
    return 1+std::min(root/(1+root),.9978f);
}

// Isolated, opt-in real-GPU test. Run only AYRenderer_TAAGpu in a fresh
// process: the portable suite intentionally keeps bgfx Noop alive.
// AY_TAA_GPU_TEST=d3d11 (or d3d12). No visible window or editor input.
struct TaaGpuFixture {
    HWND window = nullptr;
    BGFXAdapter adapter;
    ayt::shader::ShaderResourcePool pool;
    ayt::shader::ShaderResource program;
    FullscreenPassGeometry geometry;
    std::vector<bgfx::TextureHandle> textures;
    bgfx::FrameBufferHandle target = BGFX_INVALID_HANDLE;
    bgfx::TextureHandle targetTexture = BGFX_INVALID_HANDLE;
    bgfx::TextureHandle readback = BGFX_INVALID_HANDLE;
    bool productionPrecision = false;
    uint16_t extent = kSize;
    // Pending GPU reads keep their storage through explicit adapter.shutdown.
    // Successful reads copy out; a timeout latches and unwinds the test before
    // any storage can be resized or reused by another read.
    std::vector<Pixel> readbackPixels;
    std::vector<uint16_t> readbackHalves;
    std::vector<uint8_t> readbackBytes;
    std::vector<std::vector<uint16_t>> residentReadbackHalves;
    bool readbackFailed = false;

    ~TaaGpuFixture() {
        if (adapter.isInitialized()) {
            program.reset();
            pool.shutdown();
            geometry.destroy(adapter);
            if (bgfx::isValid(target)) bgfx::destroy(target);
            for (auto texture : textures) bgfx::destroy(texture);
            adapter.shutdown();
        }
        if (window) DestroyWindow(window);
    }

    bool initialize(const char* backend, bool halfPrecision = false, uint16_t size = kSize) {
        productionPrecision = halfPrecision;
        extent = size;
        window = CreateWindowExW(0, L"STATIC", L"TAA GPU regression",
            WS_OVERLAPPED, 0, 0, 64, 64, nullptr, nullptr,
            GetModuleHandleW(nullptr), nullptr);
        if (!window) return false;
        BGFXInitParams init;
        init.nativeWindowHandle = window;
        init.width = init.height = 64;
        init.vsync = false;
        init.msaa = 0;
        init.backend = std::string(backend) == "d3d12"
            ? ayt::render::Backend::Direct3D12
            : ayt::render::Backend::Direct3D11;
        if (!adapter.initialize(init)) return false;
        const uint64_t required = BGFX_CAPS_TEXTURE_READ_BACK | BGFX_CAPS_TEXTURE_BLIT;
        if ((bgfx::getCaps()->supported & required) != required) return false;
        pool.setShadercExecutable(AY_SHADER_SHADERC_HINT);
        pool.setBgfxIncludeDirs({AY_SHADER_BGFX_COMMON_HINT, AY_SHADER_BGFX_SRC_HINT});
        pool.resolvePlatformFromRenderer();
        program = pool.acquire(taaPhoskiaSourceForTests());
        if (!program.isValid()) {
            for (const auto& error : pool.lastCompileErrors()) std::cerr << error << '\n';
            return false;
        }
        if (!geometry.ensure(adapter)) return false;
        targetTexture = bgfx::createTexture2D(extent, extent, false, 1,
            halfPrecision ? bgfx::TextureFormat::RGBA16F : bgfx::TextureFormat::RGBA32F,
            BGFX_TEXTURE_RT | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP | BGFX_SAMPLER_POINT);
        if (!bgfx::isValid(targetTexture)) return false;
        textures.push_back(targetTexture);
        target = bgfx::createFrameBuffer(1, &targetTexture, false);
        readback = bgfx::createTexture2D(extent, extent, false, 1,
            halfPrecision ? bgfx::TextureFormat::RGBA16F : bgfx::TextureFormat::RGBA32F,
            BGFX_TEXTURE_READ_BACK | BGFX_TEXTURE_BLIT_DST);
        if (!bgfx::isValid(readback)) return false;
        textures.push_back(readback);
        return bgfx::isValid(target);
    }

    bgfx::TextureHandle input(const std::vector<Pixel>& pixels, bool point, bool byteColor = false) {
        const auto flags = BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP
            | (point ? BGFX_SAMPLER_POINT : 0);
        auto format = bgfx::TextureFormat::RGBA32F;
        const bgfx::Memory* memory = nullptr;
        if (productionPrecision && byteColor) {
            std::vector<uint8_t> bytes(pixels.size() * 4);
            for (size_t i = 0; i < pixels.size(); ++i)
                for (size_t c = 0; c < 4; ++c)
                    bytes[i * 4 + c] = static_cast<uint8_t>(std::clamp(pixels[i][c], 0.0f, 1.0f) * 255.0f + 0.5f);
            memory = bgfx::copy(bytes.data(), static_cast<uint32_t>(bytes.size()));
            format = bgfx::TextureFormat::RGBA8;
        } else if (productionPrecision) {
            std::vector<uint16_t> halves(pixels.size() * 4);
            for (size_t i = 0; i < pixels.size(); ++i)
                for (size_t c = 0; c < 4; ++c) halves[i * 4 + c] = bx::halfFromFloat(pixels[i][c]);
            memory = bgfx::copy(halves.data(), static_cast<uint32_t>(halves.size() * 2));
            format = bgfx::TextureFormat::RGBA16F;
        } else {
            memory = bgfx::copy(pixels.data(), static_cast<uint32_t>(pixels.size() * sizeof(Pixel)));
        }
        auto texture = bgfx::createTexture2D(extent, extent, false, 1, format, flags, memory);
        if (bgfx::isValid(texture)) textures.push_back(texture);
        return texture;
    }

    std::vector<Pixel> resolve(TaaJitter jitter, float previousDepth,
                              bool velocityValid, bool mixedSky, float bias,
                              float storedDepth = -2.0f, bool historyValid = true,
                              float velocityPixels = 0.0f, float debugMode = 0.0f) {
        std::vector<Pixel> current(kSize * kSize), history(current.size());
        std::vector<Pixel> world(current.size(), Pixel{0, 0, 0.2f, 1});
        std::vector<Pixel> surface(current.size(), Pixel{0, 0, 0, 1});
        std::vector<Pixel> velocity(current.size(), Pixel{velocityPixels / kSize, 0, previousDepth, velocityValid ? 1.0f : 0.0f});
        for (int y = 0; y < kSize; ++y) {
            for (int x = 0; x < kSize; ++x) {
                const float fixed = 0.2f + 0.3f * (x + 0.5f) / kSize
                                        + 0.2f * (y + 0.5f) / kSize;
                const float raw = fixed - (0.3f * jitter.x + 0.2f * jitter.y) / kSize;
                current[y * kSize + x] = {raw, raw, raw, 1};
                history[y * kSize + x] = {fixed + bias, fixed + bias, fixed + bias,
                    storedDepth == -2.0f ? previousDepth : storedDepth};
                if (mixedSky && (x & 1)) {
                    history[y * kSize + x] = {1, 0, 0, -1};
                }
            }
        }
        // A quarter-texel velocity exercises four-tap depth validation.
        if (mixedSky) for (auto& v : velocity) v[0] = 0.25f / kSize;
        return dispatch(jitter, current, history, world, surface, velocity, historyValid, debugMode);
    }

    std::vector<Pixel> dispatch(TaaJitter jitter,
        const std::vector<Pixel>& current, const std::vector<Pixel>& history,
        const std::vector<Pixel>& world, const std::vector<Pixel>& surface,
        const std::vector<Pixel>& velocity, bool historyValid, float debugMode = 0) {
        std::vector<Pixel> sceneDepth(current.size());
        for (size_t i = 0; i < sceneDepth.size(); ++i)
            sceneDepth[i] = {surface[i][3] > .5f ? world[i][2] : 1.0f, 0, 0, 0};
        const std::array<const std::vector<Pixel>*, 6> inputs = {
            &current, &history, &world, &surface, &velocity, &sceneDepth};
        const auto firstInput = textures.size();
        std::array<bgfx::TextureHandle,6> bindings;
        for (uint8_t i = 0; i < inputs.size(); ++i) {
            bindings[i] = input(*inputs[i], i >= 1, i == 0 || i == 3);
            CHECK(bgfx::isValid(bindings[i]));
        }
        submitResolve(jitter,bindings,historyValid,debugMode,target);
        auto result = readTarget();
        for (auto i = firstInput; i < textures.size(); ++i) bgfx::destroy(textures[i]);
        textures.resize(firstInput);
        return result;
    }

    void submitResolve(TaaJitter jitter, const std::array<bgfx::TextureHandle,6>& bindings,
                       bool historyValid, float debugMode, bgfx::FrameBufferHandle output,
                       const ayt::math::Float4x4& viewProjection=ayt::math::Float4x4::identity(),
                       bool perspectiveDepth=false) {
        const std::array<const char*, 6> names = {
            "currentColor", "historyColor", "worldPosition", "geometryData", "motionVectors", "sceneDepth"};
        configureFullscreenPassView(adapter, 0, output, 0, 0, extent, extent);
        geometry.bind(adapter);
        for (uint8_t i=0;i<bindings.size();++i)
            program.setTexture(i, program.getTextureBinding(names[i]), toShaderTexture(bindings[i]));
        const float metrics[4] = {1.0f / extent, 1.0f / extent, float(extent), float(extent)};
        const float params[4] = {0.92f, 0.65f, 0.025f, historyValid ? 1.0f : 0.0f};
        const float offset[4] = {jitter.x / extent, jitter.y / extent, 1, 1};
        const float depth[4] = {TAAPass::kHistoryDepthTolerance, debugMode,
            perspectiveDepth?1.f:0.f,TAAPass::kHistoryDepthRelativeTolerance};
        float currentVp[16];toBgfxColumnMajor(viewProjection,currentVp);
        program.setUniform(program.getUniformBinding("taaMetrics"), metrics, sizeof(metrics));
        program.setUniform(program.getUniformBinding("taaParams"), params, sizeof(params));
        program.setUniform(program.getUniformBinding("taaJitter"), offset, sizeof(offset));
        program.setUniform(program.getUniformBinding("taaDepthParams"), depth, sizeof(depth));
        program.setUniform(program.getUniformBinding("currentViewProjection"), currentVp, sizeof(currentVp));
        adapter.setStateDepthTestAlways();
        program.submit({0, 0});
    }

    void requireReadbackAvailable() const {
        if (readbackFailed) throw std::runtime_error("TAA fixture readback already failed");
    }

    void waitForReadback(uint32_t ready) {
        for (int i = 0; i < 120 && adapter.gpuFrameCounter() < ready; ++i) adapter.endFrame();
        const bool complete = adapter.gpuFrameCounter() >= ready;
        CHECK(complete);
        if (!complete) {
            readbackFailed = true;
            throw std::runtime_error("TAA fixture GPU readback timed out");
        }
    }

    std::vector<uint16_t> readHalves(bgfx::TextureHandle staging,
        bgfx::TextureHandle source, uint8_t blitView) {
        requireReadbackAvailable();
        readbackHalves.resize(size_t(extent) * extent * 4);
        bgfx::blit(blitView, staging, 0, 0, source);
        waitForReadback(bgfx::readTexture(staging, readbackHalves.data()));
        return readbackHalves;
    }

    std::vector<uint8_t> readBytes(bgfx::TextureHandle staging,
        bgfx::TextureHandle source, uint8_t blitView) {
        requireReadbackAvailable();
        readbackBytes.resize(size_t(extent) * extent * 4);
        bgfx::blit(blitView, staging, 0, 0, source);
        waitForReadback(bgfx::readTexture(staging, readbackBytes.data()));
        return readbackBytes;
    }

    std::vector<Pixel> readTarget(uint8_t blitView = 1) {
        requireReadbackAvailable();
        readbackPixels.resize(size_t(extent) * extent);
        readbackHalves.resize(readbackPixels.size() * 4);
        bgfx::blit(blitView, readback, 0, 0, targetTexture);
        waitForReadback(bgfx::readTexture(readback, productionPrecision
            ? static_cast<void*>(readbackHalves.data()) : static_cast<void*>(readbackPixels.data())));
        if (productionPrecision) {
            for (size_t i = 0; i < readbackPixels.size(); ++i)
                for (size_t c = 0; c < 4; ++c)
                    readbackPixels[i][c] = bx::halfToFloat(readbackHalves[i * 4 + c]);
        }
        return readbackPixels;
    }
};

} // namespace
#endif

TEST_SUITE(AYRenderer_PbrReplayGpu)
TEST_CASE(mask_uv_and_three_opacity_sources_share_gbuffer_shadow_and_motion_coverage)
{
#ifdef _WIN32
    const char* backend=std::getenv("AY_TAA_GPU_TEST");
    if(!backend || !backend[0])SKIP_TEST("Isolated D3D11/12 device required");
    TaaGpuFixture f;CHECK(f.initialize(backend));if(!f.adapter.isInitialized())return;
    configureRenderViewOrder(f.adapter);
    struct Vertex {float p[3],n[3],uv[2],t[4],ids[4],weights[4];};
    const Vertex vertices[]={
        {{-1,-1,.25f},{0,0,-1},{0,1},{1,0,0,1},{0,0,0,0},{1,0,0,0}},
        {{1,-1,.25f},{0,0,-1},{1,1},{1,0,0,1},{0,0,0,0},{1,0,0,0}},
        {{1,1,.25f},{0,0,-1},{1,0},{1,0,0,1},{0,0,0,0},{1,0,0,0}},
        {{-1,1,.25f},{0,0,-1},{0,0},{1,0,0,1},{0,0,0,0},{1,0,0,0}}};
    const uint16_t indices[]={0,2,1,0,3,2};
    bgfx::VertexLayout layout;
    layout.begin().add(bgfx::Attrib::Position,3,bgfx::AttribType::Float)
        .add(bgfx::Attrib::Normal,3,bgfx::AttribType::Float).add(bgfx::Attrib::TexCoord0,2,bgfx::AttribType::Float)
        .add(bgfx::Attrib::Tangent,4,bgfx::AttribType::Float).add(bgfx::Attrib::Indices,4,bgfx::AttribType::Float)
        .add(bgfx::Attrib::Weight,4,bgfx::AttribType::Float).end();
    GpuMesh mesh;mesh.vertexBuffer=f.adapter.createVertexBuffer(vertices,sizeof(vertices),layout);
    mesh.indexBuffer=f.adapter.createIndexBuffer(indices,sizeof(indices));mesh.indexCount=6;
    std::unordered_map<uint64_t,GpuMesh> meshes{{1,mesh}};
    std::vector<Pixel> alpha(kSize*kSize),opacity(alpha.size()),white(alpha.size(),Pixel{1,1,1,1});
    for(int y=0;y<kSize;++y)for(int x=0;x<kSize;++x){const float a=((x/4+y/4)%2)?1.f:0.f;
        alpha[y*kSize+x]={1,1,1,a};opacity[y*kSize+x]={a,a,a,a};}
    const auto alphaTexture=f.input(alpha,true),opacityTexture=f.input(opacity,true),whiteTexture=f.input(white,true);
    std::unordered_map<uint64_t,GpuTexture> textures;
    textures[1].handle=alphaTexture;textures[2].handle=opacityTexture;textures[3].handle=whiteTexture;
    for(auto& [id,texture]:textures){texture.width=kSize;texture.height=kSize;}
    std::unordered_map<uint64_t,GpuMaterial> materials;
    auto& material=materials[1];material.shader=f.program;material.doubleSided=true;
    material.alphaCutout=true;material.alphaCutoff=.5f;material.hasColorOverride=true;material.colorOverride={1,1,1,1};
    material.textures.push_back({"baseColorTexture",ayt::shader::InvalidBinding,{1}});
    material.textures.push_back({"opacityTexture",ayt::shader::InvalidBinding,{2}});
    GpuMaterial::UniformSlot uvSlot;uvSlot.name="uvTransform";uvSlot.size=16;material.uniformSlots.push_back(uvSlot);
    GpuMaterial::UniformSlot sourceSlot;sourceSlot.name="opacitySource";sourceSlot.size=16;material.uniformSlots.push_back(sourceSlot);
    ayt::render::RenderScene scene;
    ayt::render::DrawItem item;item.mesh.id=1;item.material.id=1;item.motionObjectId=1;scene.add(item);
    FrameContext frame;frame.view=frame.projection=ayt::math::Float4x4::identity();frame.cameraPosition={0,0,-2};
    PassExecContext ctx{f.adapter,f.pool,scene,meshes,textures,materials,0,0,kSize,kSize,frame};
    GBufferPass gbuffer;gbuffer.setGbufferSize(kSize,kSize);ctx.gbufferPass=&gbuffer;
    MotionVectorPass motion;motion.setOutputSize(kSize,kSize);motion.setRequestedThisFrame(true);
    ShadowCaster shadow;shadow.ensureProgram(f.pool);CHECK(shadow.isProgramReady());
    auto colorRead=bgfx::createTexture2D(kSize,kSize,false,1,
        GBufferLayout::kColorFormats[GBufferLayout::kEmissiveCoverageAttachment],
        BGFX_TEXTURE_READ_BACK|BGFX_TEXTURE_BLIT_DST);f.textures.push_back(colorRead);
    auto motionRead=bgfx::createTexture2D(kSize,kSize,false,1,bgfx::TextureFormat::RGBA16F,
        BGFX_TEXTURE_READ_BACK|BGFX_TEXTURE_BLIT_DST);f.textures.push_back(motionRead);
    std::array<std::vector<bool>,2> footprints;
    for(int source=0;source<3;++source)for(int mode=0;mode<2;++mode){
        const float uv[4]={mode?1.5f:1.f,mode?.75f:1.f,mode?.17f:0.f,mode?.13f:0.f};
        const float opacitySource[4]={float(source),0,0,0};
        std::memcpy(material.uniformSlots[0].data,uv,16);std::memcpy(material.uniformSlots[1].data,opacitySource,16);
        material.textures[0].texture.id=source?3:1;
        CHECK(gbuffer.execute(ctx)==1);
        const auto gbufferPixels=f.readHalves(colorRead,gbuffer.gbufferMaterialRt(),200);
        // Seed motion history, then replay against the current borrowed GBuffer depth.
        CHECK(motion.execute(ctx)==1);f.adapter.endFrame();
        CHECK(gbuffer.execute(ctx)==1);CHECK(motion.execute(ctx)==1);
        const auto motionPixels=f.readHalves(motionRead,motion.velocityTexture(),200);
        f.adapter.setViewFrameBuffer(0,f.target);f.adapter.setViewRect(0,0,0,kSize,kSize);
        f.adapter.setViewTransform(0,frame.view,frame.projection);f.adapter.setViewClearRaw(0,BGFX_CLEAR_COLOR,0);
        CHECK(shadow.drawCasters(f.adapter,0,BGFX_STATE_WRITE_RGB|BGFX_STATE_WRITE_A,scene,meshes,textures,materials)==1);
        const auto shadowPixels=f.readTarget(200);
        int mismatchedShadow=0,mismatchedMotion=0,covered=0,holes=0;std::vector<bool> footprint;
        for(int y=1;y<kSize-1;++y)for(int x=1;x<kSize-1;++x){const size_t p=y*kSize+x;
            const bool expected=bx::halfToFloat(gbufferPixels[p*4+3])>.5f;
            if(expected)++covered;else ++holes;footprint.push_back(expected);
            if((shadowPixels[p][3]>.5f)!=expected)++mismatchedShadow;
            if((bx::halfToFloat(motionPixels[p*4+3])>.5f)!=expected)++mismatchedMotion;}
        std::cout<<"[PbrReplay] "<<backend<<" source="<<source<<" mode="<<mode<<" covered="<<covered
            <<" holes="<<holes<<" shadowErrors="<<mismatchedShadow<<" motionErrors="<<mismatchedMotion<<'\n';
        CHECK(covered>100);CHECK(holes>100);CHECK(mismatchedShadow==0);CHECK(mismatchedMotion==0);
        if(!source)footprints[mode]=footprint;else CHECK(footprint==footprints[mode]);
    }
    CHECK(footprints[0]!=footprints[1]);
    shadow.destroy(f.adapter);motion.destroyResources(f.adapter);gbuffer.destroyResources(f.adapter);
    f.adapter.destroy(mesh.vertexBuffer);f.adapter.destroy(mesh.indexBuffer);
#else
    SKIP_TEST("Windows D3D device required");
#endif
}
TEST_SUITE_END

TEST_SUITE(AYRenderer_InstancingGpu)

TEST_CASE(rigid_gbuffer_and_shadow_batches_match_individual_draws)
{
#ifdef _WIN32
    const char* backend=std::getenv("AY_TAA_GPU_TEST");
    if (!backend || !backend[0]) SKIP_TEST("Requires isolated AY_TAA_GPU_TEST=d3d11/d3d12");
    TaaGpuFixture f;
    const bool ready=f.initialize(backend);
    CHECK(ready); if (!ready) return;
    CHECK(f.adapter.availableInstances(6,sizeof(RigidInstanceData)) >= 6);
    struct Vertex { float p[3], n[3], uv[2], t[4], ids[4], weights[4]; };
    const Vertex vertices[]={
      {{-.25f,-.25f,.25f},{0,0,1},{0,0},{1,0,0,1},{0,0,0,0},{1,0,0,0}},
      {{ .25f,-.25f,.25f},{0,0,1},{1,0},{1,0,0,1},{0,0,0,0},{1,0,0,0}},
      {{0,.25f,.25f},{0,0,1},{.5f,1},{1,0,0,1},{0,0,0,0},{1,0,0,0}}};
    const uint16_t indices[]={0,1,2};
    bgfx::VertexLayout layout;
    layout.begin().add(bgfx::Attrib::Position,3,bgfx::AttribType::Float)
        .add(bgfx::Attrib::Normal,3,bgfx::AttribType::Float)
        .add(bgfx::Attrib::TexCoord0,2,bgfx::AttribType::Float)
        .add(bgfx::Attrib::Tangent,4,bgfx::AttribType::Float)
        .add(bgfx::Attrib::Indices,4,bgfx::AttribType::Float)
        .add(bgfx::Attrib::Weight,4,bgfx::AttribType::Float).end();
    GpuMesh mesh;
    mesh.vertexBuffer=f.adapter.createVertexBuffer(vertices,sizeof(vertices),layout);
    mesh.indexBuffer=f.adapter.createIndexBuffer(indices,sizeof(indices));
    mesh.indexCount=3;
    CHECK(bgfx::isValid(mesh.vertexBuffer)); CHECK(bgfx::isValid(mesh.indexBuffer));
    std::unordered_map<uint64_t,GpuMesh> meshes{{1,mesh}};
    std::unordered_map<uint64_t,GpuMaterial> materials;
    materials[1].shader=f.program; materials[1].doubleSided=true;
    materials[1].hasColorOverride=true; materials[1].colorOverride={.8f,.2f,.1f,1};
    std::unordered_map<uint64_t,GpuTexture> textures;
    ayt::render::RenderScene scene;
    for (int i=0;i<6;++i) {
        ayt::render::DrawItem item;
        item.mesh.id=1; item.material.id=1; item.motionObjectId=i+1;
        item.world(0,0)=i<3 ? .7f : -.7f;
        item.world(1,1)=.9f; item.world(0,1)=.1f;
        item.world(2,0)=.1f;
        item.world(0,3)=float(i%3-1)*.65f;
        item.world(1,3)=i<3 ? -.45f : .45f;
        scene.add(item);
    }
    FrameContext frame;
    frame.view=frame.projection=ayt::math::Float4x4::identity();
    frame.cameraPosition={0,0,-3};
    PassExecContext ctx{f.adapter,f.pool,scene,meshes,textures,materials,0,0,kSize,kSize,frame};
    GBufferPass gbuffer; gbuffer.setGbufferSize(kSize,kSize);
    const auto normalReadback=bgfx::createTexture2D(kSize,kSize,false,1,
        bgfx::TextureFormat::RGBA8,BGFX_TEXTURE_READ_BACK|BGFX_TEXTURE_BLIT_DST);
    f.textures.push_back(normalReadback);
    CHECK(bgfx::isValid(normalReadback));
    auto readNormals=[&]() {
        return f.readBytes(normalReadback,gbuffer.gbufferNormalRt(),8);
    };
    CHECK(gbuffer.execute(ctx)==6);
    const auto baseline=readNormals();
    ctx.rigidInstancing=true;
    InstancingStats stats{}; ctx.instancingStats=&stats;
    CHECK(gbuffer.execute(ctx)==2);
    const auto batched=readNormals();
    CHECK(stats.draws==2); CHECK(stats.objects==6);
    size_t colored=0, differing=0;
    for(size_t i=0;i<baseline.size();++i) {
        if(baseline[i]) ++colored;
        if(std::abs(int(baseline[i])-int(batched[i]))>1) ++differing;
    }
    CHECK(colored>100); CHECK(differing==0);

    std::vector<const ayt::render::DrawItem*> casters;
    for(const auto& item : scene.items()) casters.push_back(&item);
    ShadowCaster shadow; shadow.ensureProgram(f.pool);
    CHECK(shadow.isProgramReady());
    auto drawShadows=[&](bool instanced) {
        f.adapter.setViewFrameBuffer(0,f.target);
        f.adapter.setViewRect(0,0,0,kSize,kSize);
        f.adapter.setViewTransform(0,frame.view,frame.projection);
        f.adapter.setViewClearRaw(0,BGFX_CLEAR_COLOR,0);
        const auto draws=shadow.drawCasters(f.adapter,0,BGFX_STATE_WRITE_RGB|BGFX_STATE_WRITE_A,
            casters,meshes,textures,materials,instanced ? &f.pool : nullptr,&stats);
        CHECK(draws==(instanced ? 2u : 6u));
        return f.readTarget();
    };
    const auto shadowBaseline=drawShadows(false);
    const auto shadowBatch=drawShadows(true);
    float error=0; size_t covered=0;
    for(size_t i=0;i<shadowBaseline.size();++i) {
        if(shadowBaseline[i][3]>.5f) ++covered;
        for(int c=0;c<4;++c) error=std::max(error,std::abs(shadowBaseline[i][c]-shadowBatch[i][c]));
    }
    CHECK(covered>40); CHECK(error<.0001f);
    std::cout << "[Instancing GPU] GBuffer 6->2 normals differing=" << differing
              << " shadow 6->2 maxError=" << error << '\n';
    shadow.destroy(f.adapter); gbuffer.destroyResources(f.adapter);
    f.adapter.destroy(mesh.vertexBuffer); f.adapter.destroy(mesh.indexBuffer);
#else
    SKIP_TEST("Instancing GPU regression requires Windows D3D harness");
#endif
}
TEST_SUITE_END

TEST_SUITE(AYRenderer_SkyOutputGpu)

TEST_CASE(sky_output_is_current_frame_only_and_inactive_sky_uses_authored_clear)
{
#ifdef _WIN32
    const char* backend = std::getenv("AY_TAA_GPU_TEST");
    if (!backend || !backend[0]) SKIP_TEST("Requires AY_TAA_GPU_TEST=d3d11/d3d12; no real-device validation performed");
    TaaGpuFixture fixture;
    const bool ready = fixture.initialize(backend, true);
    CHECK(ready);
    if (!ready) return;
    ayt::render::RenderScene scene;
    std::unordered_map<uint64_t, GpuMesh> meshes;
    std::unordered_map<uint64_t, GpuTexture> textures;
    std::unordered_map<uint64_t, GpuMaterial> materials;
    FrameContext frame;
    SkyboxPass sky;
    GBufferPass gbuffer;
    LightingPass lighting;
    sky.setOutputSize(kSize, kSize);
    gbuffer.setGbufferSize(kSize, kSize);
    lighting.setOutputSize(kSize, kSize);
    ayt::render::SkySource source;
    source.equirect.id = 1;
    const Pixel skyColor{1,0,1,1};
    textures[1].handle = fixture.input(
        std::vector<Pixel>(kSize*kSize, skyColor), true, true);
    PassExecContext ctx{fixture.adapter, fixture.pool, scene, meshes, textures,
                        materials, 0, 0, kSize, kSize, frame, 0};
    ctx.skySource = &source;
    ctx.skyboxPass = &sky;
    ctx.gbufferPass = &gbuffer;
    CHECK(!sky.producedThisFrame());
    // Valid -> disabled dispatch -> restored -> inactive source -> restored
    // -> missing input texture. A cached RT survives all failure cases.
    for (int phase = 0; phase < 6; ++phase) {
        sky.resetFrameState();
        sky.setEnabled(phase != 1);
        source.equirect.id = phase == 3 ? 0 : 1;
        if (phase == 5) textures.clear();
        if (sky.isEnabled()) {
            const auto draws = sky.execute(ctx);
            CHECK(draws == ((phase == 3 || phase == 5) ? 0u : 1u));
        }
        const bool expectedSky = phase == 0 || phase == 2 || phase == 4;
        CHECK(sky.producedThisFrame() == expectedSky);
        CHECK(bgfx::isValid(sky.skyRt()));
        ayt::render::ClearDesc clear;
        clear.r=clear.g=clear.b=0;
        Pixel fallback{0,0,0,1}; // Preserve an explicit black-fallback phase.
        if (phase==3) {
            clear.r=.25f;clear.g=.5f;clear.b=.75f;
            fallback={63/255.f,127/255.f,191/255.f,1};
        } else if (phase==5) {
            clear.r=.75f;clear.g=.25f;clear.b=.5f;clear.a=.5f;
            fallback={191/255.f,63/255.f,127/255.f,127/255.f};
        }
        // Background uses the same packed RGBA8 truncation as setViewClear.
        // The oracle uses authored constants, not the pass's private state.
        lighting.setSceneClear(clear);
        gbuffer.execute(ctx);
        CHECK(gbuffer.producedThisFrame());
        CHECK(lighting.execute(ctx) == 1u);
        const auto originalTarget = fixture.targetTexture;
        fixture.targetTexture = fixture.adapter.getFboAttachment(lighting.lightingOutputFbo(), 0);
        const auto pixels = fixture.readTarget(200);
        fixture.targetTexture = originalTarget;
        CHECK(pixels.size()==kSize*kSize);
        if(pixels.size()!=kSize*kSize) break;
        const auto& center = pixels[(kSize/2)*kSize+kSize/2];
        const Pixel expected=expectedSky?skyColor:fallback;
        std::cerr<<"[SkyOutputGpu] backend="<<backend<<" phase="<<phase
            <<" expected="<<expected[0]<<','<<expected[1]<<','<<expected[2]<<','<<expected[3]
            <<" actual="<<center[0]<<','<<center[1]<<','<<center[2]<<','<<center[3]<<'\n';
        for(size_t channel=0;channel<4;++channel)
            CHECK(std::abs(center[channel]-expected[channel]) < .001f);
    }
    lighting.destroyResources(fixture.adapter);
    gbuffer.destroyResources(fixture.adapter);
    sky.destroyResources(fixture.adapter);
    CHECK(!sky.producedThisFrame());
#else
    SKIP_TEST("Real GPU regression currently requires the Windows D3D test harness");
#endif
}

TEST_SUITE_END

TEST_SUITE(AYRenderer_TAAGpu)

TEST_CASE(taa_production_shader_fixed_grid_depth_and_missing_velocity)
{
#ifdef _WIN32
    const char* backend = std::getenv("AY_TAA_GPU_TEST");
    if (!backend || !backend[0]) SKIP_TEST("Requires AY_TAA_GPU_TEST=d3d11/d3d12; no real-device validation performed");
    TaaGpuFixture fixture;
    const bool ready = fixture.initialize(backend);
    CHECK(ready);
    if (!ready) return;
    constexpr int x = 16, y = 16;
    constexpr float expected = 0.2f + 0.3f * (x + 0.5f) / kSize + 0.2f * (y + 0.5f) / kSize;
    for (uint32_t phase = 0; phase < 8; ++phase) {
        const auto jitter = taaHaltonJitter(phase);
        // History depth 0.8, current depth 0.2: valid same-surface previous
        // depth must win over the incorrect previous-camera/current-world test.
        const auto image = fixture.resolve(jitter, 0.8f, true, false, 0.002f);
        const auto p = image[y * kSize + x];
        CHECK(std::abs(p[0] - (expected + 0.002f * 0.92f)) < 0.0001f);
        CHECK(std::abs(p[1] - p[0]) < 0.0001f);
        CHECK(std::abs(p[3] - 0.2f) < 0.0001f);
        const auto missing = fixture.resolve(jitter, 0.8f, false, false, 0.002f);
        CHECK(std::abs(missing[y * kSize + x][0] - expected) < 0.0001f);
    }
    const auto edge = fixture.resolve({0.25f, -0.25f}, 0.8f, true, true, 0.002f);
    CHECK(edge[y * kSize + x][0] > expected + 0.001f);
    CHECK(std::abs(edge[y * kSize + x][0] - edge[y * kSize + x][1]) < 0.0001f);
    const auto occluded = fixture.resolve({0.25f, -0.25f}, 0.8f, true, false, 0.002f, 0.3f);
    CHECK(std::abs(occluded[y * kSize + x][0] - expected) < 0.0001f);
    const auto reset = fixture.resolve({0.25f, -0.25f}, 0.8f, true, false, 0.002f, -2.0f, false);
    CHECK(std::abs(reset[y * kSize + x][0] - expected) < 0.0001f);
    const auto outside = fixture.resolve({0.25f, -0.25f}, 0.8f, true, false, 0.002f, -2.0f, true, 64.0f);
    CHECK(std::abs(outside[y * kSize + x][0] - expected) < 0.0001f);
#else
    SKIP_TEST("Real GPU regression currently requires the Windows D3D test harness");
#endif
}

TEST_CASE(taa_debug_views_execute_after_geometry_branch)
{
#ifdef _WIN32
    const char* backend = std::getenv("AY_TAA_GPU_TEST");
    if (!backend || !backend[0]) SKIP_TEST("Requires isolated AY_TAA_GPU_TEST=d3d11/d3d12");
    TaaGpuFixture fixture;
    const bool ready = fixture.initialize(backend);
    CHECK(ready);
    if (!ready) return;
    const auto center = size_t(16 * kSize + 16);
    const float current = .2f + .5f * 16.5f / kSize;
    // A malformed else-if used to enclose the rest of main in the sky
    // branch: geometry bypassed history mixing AND all five debug views.
    const std::array<Pixel, 5> expected = {{
        {0,1,0,1}, {.92f,.92f,.92f,1}, {0,0,0,1},
        {.5f,.5f,.5f,1}, {current+.002f,current+.002f,current+.002f,1}}};
    for (int mode = 1; mode <= 5; ++mode) {
        const auto pixels = fixture.resolve({}, .8f, true, false, .002f,
                                            -2, true, 0, float(mode));
        for (size_t c = 0; c < 4; ++c)
            CHECK(std::abs(pixels[center][c] - expected[mode-1][c]) < .0001f);
    }
    const auto rejected = fixture.resolve({}, .8f, false, false, .002f,
                                          -2, true, 0, 1);
    CHECK(rejected[center] == (Pixel{1,0,0,1}));
#else
    SKIP_TEST("TAA GPU regression requires Windows D3D harness");
#endif
}

TEST_SUITE_END

TEST_SUITE(AYRenderer_TAASupportGpu)

TEST_CASE(taa_valid_history_support_controls_feedback_continuously)
{
#ifdef _WIN32
    const char* backend=std::getenv("AY_TAA_GPU_TEST");
    if (!backend || !backend[0]) SKIP_TEST("Requires AY_TAA_GPU_TEST=d3d11/d3d12; no real-device validation performed");
    // RGBA32F isolates tiny fractional coordinates; production RGBA16F also
    // verifies quantized motion/history without expecting sub-ULP precision.
    for(bool half:{false,true}) {
        TaaGpuFixture f;
        const bool ready=f.initialize(backend,half);
        CHECK(ready); if(!ready) return;
        const size_t center=16*kSize+16;
        std::vector<Pixel> current(kSize*kSize),history(kSize*kSize);
        std::vector<Pixel> world(kSize*kSize,Pixel{0,0,.2f,1});
        std::vector<Pixel> surface(kSize*kSize,Pixel{0,0,0,1});
        for(int y=0;y<kSize;++y) for(int x=0;x<kSize;++x) {
            const float c=float((x+y)&1);
            current[y*kSize+x]={c,c,c,1};
            // Odd columns are incompatible foreground/sky history; their
            // saturated red must not leak through a valid gray neighbor.
            history[y*kSize+x]=(x&1)?Pixel{1,0,0,-1}:Pixel{.75f,.75f,.75f,.2f};
        }
        for(float direction:{-1.0f,1.0f})
        for(float distance:{0.0f,.00002f,.25f,.4999f,.5f,.5001f,.75f,.99998f,1.0f}) {
            const float requested=direction*distance/kSize;
            const float stored=half?bx::halfToFloat(bx::halfFromFloat(requested)):requested;
            const float pixels=std::abs(stored)*kSize;
            const float support=std::clamp(1.0f-pixels,0.0f,1.0f);
            const float base=.92f+(.65f-.92f)*(pixels/16.0f);
            const float expected=support>1e-5f?base*support:0.0f;
            const std::vector<Pixel> velocity(kSize*kSize,Pixel{requested,0,.2f,1});
            const auto weights=f.dispatch({},current,history,world,surface,velocity,true,2);
            const auto result=f.dispatch({},current,history,world,surface,velocity,true);
            const float tolerance=half?.0015f:.00002f;
            CHECK(std::abs(weights[center][0]-expected)<tolerance);
            for(int c=0;c<3;++c) CHECK(std::abs(result[center][c]-.75f*expected)<tolerance);
        }
        // Real 2.25px motion with all taps valid keeps the original feedback.
        for(auto& p:history) p={.75f,.75f,.75f,.2f};
        std::vector<Pixel> velocity(kSize*kSize,Pixel{2.25f/kSize,0,.2f,1});
        const auto full=f.dispatch({},current,history,world,surface,velocity,true,2);
        CHECK(std::abs(full[center][0]-(.92f+(.65f-.92f)*2.25f/16))<.0015f);
        // A newly exposed surface still rejects every mismatching depth.
        for(auto& p:history) p[3]=.8f;
        const auto disoccluded=f.dispatch({},current,history,world,surface,velocity,true,2);
        CHECK(disoccluded[center][0]==0);
    }
#else
    SKIP_TEST("Real GPU regression currently requires the Windows D3D test harness");
#endif
}

TEST_SUITE_END

TEST_SUITE(AYRenderer_MotionVectorGpu)

TEST_CASE(motion_rasterized_geometry_removes_jitter_without_removing_real_motion)
{
#ifdef _WIN32
    const char* backend = std::getenv("AY_TAA_GPU_TEST");
    if (!backend || !backend[0]) SKIP_TEST("Requires AY_TAA_GPU_TEST=d3d11/d3d12; no real-device validation performed");
    TaaGpuFixture fixture;
    const bool ready = fixture.initialize(backend);
    CHECK(ready);
    if (!ready) return;
    struct Vertex { float p[3], uv[2], indices[4], weights[4]; };
    const Vertex vertices[] = {
        {{-1,-1,1},{0,1},{0,0,0,0},{1,0,0,0}},
        {{ 3,-1,1},{2,1},{0,0,0,0},{1,0,0,0}},
        {{-1, 3,1},{0,-1},{0,0,0,0},{1,0,0,0}}
    };
    bgfx::VertexLayout layout;
    layout.begin().add(bgfx::Attrib::Position,3,bgfx::AttribType::Float)
        .add(bgfx::Attrib::TexCoord0,2,bgfx::AttribType::Float)
        .add(bgfx::Attrib::Indices,4,bgfx::AttribType::Float)
        .add(bgfx::Attrib::Weight,4,bgfx::AttribType::Float).end();
    const auto vb = bgfx::createVertexBuffer(bgfx::copy(vertices,sizeof(vertices)),layout);
    CHECK(bgfx::isValid(vb));
    if (!bgfx::isValid(vb)) return;
    const auto white = fixture.input(std::vector<Pixel>(kSize*kSize,Pixel{1,1,1,1}),true);
    const auto identity = ayt::math::Float4x4::identity();
    float identityData[16];
    toBgfxColumnMajor(identity,identityData);
    std::array<float,128*16> bones{};
    for (size_t i=0;i<128;++i) std::copy(identityData,identityData+16,bones.data()+16*i);
    for (int cutout=0;cutout<2;++cutout) {
        auto motion = fixture.pool.acquire(cutout ? motionVectorCutoutPhoskiaSourceForTests()
                                                 : motionVectorPhoskiaSourceForTests());
        CHECK(motion.isValid());
        if (!motion.isValid()) continue;
        float worstStatic=0, worstMoving=0;
        // Both projection types and rigid/skinned geometry, all eight phases.
        for (int perspective=0;perspective<2;++perspective)
        for (int skinned=0;skinned<2;++skinned)
        for (int sloped=0;sloped<2;++sloped)
        for (int phase=0;phase<8;++phase)
        for (int moving=0;moving<2;++moving) {
            auto base=identity;
            base(2,2)=.5f;
            base(2,0)=sloped ? .16f : 0;
            if (perspective) { base(3,2)=1; base(3,3)=0; }
            const auto jitter=taaHaltonJitter(phase);
            const auto previousJitter=taaHaltonJitter((phase+7)%8);
            const auto projection=taaApplyProjectionJitter(base,jitter,kSize,kSize);
            const auto previousProjection=taaApplyProjectionJitter(base,previousJitter,kSize,kSize);
            float previousData[16]; toBgfxColumnMajor(previousProjection,previousData);
            auto world=identity;
            world(0,3)=moving && !skinned ? 4.0f/kSize : 0;
            auto currentBones=bones;
            // A 2-pixel rigid translation or a 2-pixel bone translation.
            currentBones[12]=moving && skinned ? 4.0f/kSize : 0;
            fixture.adapter.setViewFrameBuffer(0,fixture.target);
            fixture.adapter.setViewRect(0,0,0,kSize,kSize);
            fixture.adapter.setViewTransform(0,identity,projection);
            fixture.adapter.setViewClearRaw(0,BGFX_CLEAR_COLOR,0);
            fixture.adapter.setTransform(world);
            bgfx::setVertexBuffer(0,vb);
            auto uniform=[&](const char* name,const void* data,size_t size) {
                motion.setUniform(motion.getUniformBinding(name),data,size);
            };
            uniform("previousWorld",identityData,sizeof(identityData));
            uniform("previousViewProjection",previousData,sizeof(previousData));
            uniform("bones",currentBones.data(),sizeof(currentBones));
            uniform("previousBones",bones.data(),sizeof(bones));
            const float params[4]={float(skinned),1,0,float(perspective)};
            const float offsets[4]={jitter.x/kSize,jitter.y/kSize,previousJitter.x/kSize,previousJitter.y/kSize};
            uniform("motionParams",params,sizeof(params));
            uniform("motionJitter",offsets,sizeof(offsets));
            if(cutout) {
                const float color[4]={1,1,1,1}, opacity[4]={1,0,0,0}, cutoff[4]={.5f,0,0,0}, source[4]={0,0,0,0};
                motion.setTexture(0,motion.getTextureBinding("albedoMap"),toShaderTexture(white));
                motion.setTexture(1,motion.getTextureBinding("opacityMap"),toShaderTexture(white));
                uniform("baseColor",color,sizeof(color));
                uniform("opacity",opacity,sizeof(opacity));
                uniform("alphaCutoff",cutoff,sizeof(cutoff));
                uniform("opacitySource",source,sizeof(source));
            }
            fixture.adapter.setStateDepthTestAlways();
            motion.submit({0,0});
            const auto pixels=fixture.readTarget();
            float error=0; bool valid=true;
            for(int y=10;y<22;++y) for(int x=10;x<22;++x) {
                const auto& p=pixels[y*kSize+x];
                const float previousX=(2*(x+.5f-jitter.x)/kSize-1)-(moving?4.0f/kSize:0);
                const float expectedDepth=.5f+(sloped?.16f:0)*previousX;
                const float expectedCode=fixtureMotionCode(expectedDepth,sloped?.01f:0.f,perspective!=0);
                const float encodedDepth=perspective?1-expectedDepth:expectedDepth;
                valid=valid && std::abs(p[3]-expectedCode)<.0001f
                    && std::abs(p[2]-encodedDepth)<.0001f;
                error=std::max(error,std::max(std::abs(p[0]*kSize-(moving?2.0f:0)),std::abs(p[1]*kSize)));
            }
            CHECK(valid);
            CHECK(error < .001f);
            if(moving) worstMoving=std::max(worstMoving,error);
            else worstStatic=std::max(worstStatic,error);
        }
        std::cout << "[Motion GPU] cutout=" << cutout << " staticErrorPixels=" << worstStatic
                  << " movingErrorPixels=" << worstMoving << '\n';
    }
    bgfx::destroy(vb);
#else
    SKIP_TEST("Real GPU regression currently requires the Windows D3D test harness");
#endif
}

TEST_SUITE_END

TEST_SUITE(AYRenderer_TAAResidentGpu)

TEST_CASE(taa_gpu_resident_ping_pong_uses_immediately_previous_frame)
{
#ifdef _WIN32
    const char* backend=std::getenv("AY_TAA_GPU_TEST");
    if (!backend || !backend[0]) SKIP_TEST("Requires AY_TAA_GPU_TEST=d3d11/d3d12; no real-device validation performed");
    TaaGpuFixture fixture;
    const bool ready=fixture.initialize(backend,true);
    CHECK(ready);
    if(!ready) return;
    constexpr int frames=40;
    // Keep both RGBA16F histories on GPU. No per-frame readback, CPU history
    // upload or extra empty frame: this exercises actual queued ping-pong.
    const auto second=fixture.adapter.createFrameBuffer(kSize,kSize,bgfx::TextureFormat::RGBA16F,false,true);
    CHECK(bgfx::isValid(second));
    if(!bgfx::isValid(second)) return;
    const std::array<bgfx::FrameBufferHandle,2> targets={fixture.target,second};
    const std::array<bgfx::TextureHandle,2> colors={fixture.targetTexture,fixture.adapter.getFboAttachment(second,0)};
    std::vector<Pixel> checker(kSize*kSize);
    for(int y=0;y<kSize;++y) for(int x=0;x<kSize;++x) {
        const float c=float((x+y)%2);
        checker[y*kSize+x]={c,c,c,1};
    }
    // The checker provides a wide clipping box. A distinct bootstrap image
    // gives a known .75*.92^N recurrence at black pixels, exposing split
    // odd/even histories, stale targets and accidental history resets.
    const auto seed=fixture.input(std::vector<Pixel>(kSize*kSize,Pixel{.75f,.75f,.75f,1}),true,true);
    const auto current=fixture.input(checker,false,true);
    const auto world=fixture.input(std::vector<Pixel>(kSize*kSize,Pixel{0,0,.2f,1}),true);
    const auto surface=fixture.input(std::vector<Pixel>(kSize*kSize,Pixel{0,0,0,1}),true,true);
    const auto velocity=fixture.input(std::vector<Pixel>(kSize*kSize,Pixel{0,0,.2f,1}),true);
    const auto depth=fixture.input(std::vector<Pixel>(kSize*kSize,Pixel{.2f,0,0,0}),true);
    std::array<bgfx::TextureHandle,frames> snapshots;
    for(auto& snapshot:snapshots) {
        snapshot=bgfx::createTexture2D(kSize,kSize,false,1,bgfx::TextureFormat::RGBA16F,
            BGFX_TEXTURE_READ_BACK|BGFX_TEXTURE_BLIT_DST);
        CHECK(bgfx::isValid(snapshot));
        if(bgfx::isValid(snapshot)) fixture.textures.push_back(snapshot);
    }
    for(int frame=0;frame<frames;++frame) {
        const unsigned write=frame%2, read=1-write;
        CHECK(colors[write].idx!=colors[read].idx);
        const std::array<bgfx::TextureHandle,6> bindings={frame?current:seed,colors[read],world,surface,velocity,depth};
        fixture.submitResolve({},bindings,frame!=0,0,targets[write]);
        bgfx::blit(1,snapshots[frame],0,0,colors[write]);
        fixture.adapter.endFrame();
    }
    fixture.requireReadbackAvailable();
    auto& pixels=fixture.residentReadbackHalves;
    pixels.resize(frames);
    uint32_t lastReady=0;
    for(int frame=0;frame<frames;++frame) {
        pixels[frame].resize(kSize*kSize*4);
        lastReady=std::max(lastReady,bgfx::readTexture(snapshots[frame],pixels[frame].data()));
    }
    fixture.waitForReadback(lastReady);
    float worstError=0;
    for(int frame=0;frame<frames;++frame) {
        const size_t center=(16*kSize+16)*4;
        const float actual=bx::halfToFloat(pixels[frame][center]);
        const float expected=(191.0f/255.0f)*std::pow(.92f,float(frame));
        worstError=std::max(worstError,std::abs(actual-expected));
        CHECK(std::abs(actual-expected)<.004f);
        CHECK(std::abs(bx::halfToFloat(pixels[frame][center+3])-.2f)<.001f);
    }
    std::cout << "[TAA resident] frames=" << frames << " maxRecurrenceError=" << worstError << '\n';
    fixture.adapter.destroy(second);
#else
    SKIP_TEST("Real GPU regression currently requires the Windows D3D test harness");
#endif
}

TEST_SUITE_END

TEST_SUITE(AYRenderer_TAARejectionGpu)

// Diagnostic integration probe: production GBuffer -> borrowed D24 Motion ->
// production Resolve. No editor settings or production shader are changed.
TEST_CASE(taa_rejection_probe_with_real_gbuffer_depth_replay)
{
#ifdef _WIN32
    const char* backend=std::getenv("AY_TAA_GPU_TEST");
    if (!backend || !backend[0]) SKIP_TEST("Requires AY_TAA_GPU_TEST=d3d11/d3d12; no real-device validation performed");
    const char* sizeSetting=std::getenv("AY_TAA_PROBE_SIZE");
    const uint16_t kSize=uint16_t(sizeSetting?std::clamp(std::atoi(sizeSetting),32,256):127);
    TaaGpuFixture f;
    const bool ready=f.initialize(backend,true,kSize);
    CHECK(ready);
    if(!ready) return;
    auto fill=f.pool.acquire(kGBufferPhoskiaSourceCStr);
    auto motion=f.pool.acquire(motionVectorPhoskiaSourceForTests());
    std::string resolveSource=taaPhoskiaSourceForTests();
    const bool legacyFeedback=std::getenv("AY_TAA_PROBE_LEGACY_FEEDBACK")!=nullptr;
    if(legacyFeedback) {
        // Test-only v9 control: reproduce loss of support confidence without
        // reverting any production code or weakening depth rejection.
        const auto gate=resolveSource.find(" * historyConfidence");
        CHECK(gate!=std::string::npos);
        if(gate==std::string::npos) return;
        resolveSource.erase(gate,std::string(" * historyConfidence").size());
        f.program=f.pool.acquire(resolveSource);
        CHECK(f.program.isValid());
        if(!f.program.isValid()) return;
    }
    // Instrument a TEST-ONLY copy after the original resolve has executed.
    // codes: 1 no history, 2 motion invalid, 3 extreme gradient,
    // 4 previous clip depth invalid, 5 no compatible history tap,
    // 6 another validity gate;
    // zero means history was accepted. Priority: no history > motion > taps.
    std::string probeSource=resolveSource;
    const auto returnAt=probeSource.find("        return outputColor");
    CHECK(returnAt!=std::string::npos);
    if(returnAt==std::string::npos) return;
    probeSource.insert(returnAt,R"(
        if (debugMode > 5.5) {
            let reason = 0.0
            if (!validHistory) { reason = 6.0 }
            if (historyWeight < 0.00001) { reason = 5.0 }
            if (coverage > 0.5) {
                let probeMotion = sample(motionVectors, surfaceUv)
                if (probeMotion.z < 0.0 || probeMotion.z > 1.0) { reason = 4.0 }
                if (probeMotion.w >= 1.999) { reason = 3.0 }
                if (probeMotion.w < 0.5) { reason = 2.0 }
            }
            if (taaParams.w < 0.5) { reason = 1.0 }
            outputColor = vec4(reason, effectiveFeedback, currentHistoryDepth, expectedPreviousDepth)
        }
        if (debugMode > 6.5 && debugMode < 7.5) { outputColor = vec4(surfaceUv, historyRgb.x, current.x) }
        if (debugMode > 7.5 && debugMode < 8.5) { outputColor = vec4(h0.w, h1.w, h2.w, h3.w) }
        if (debugMode > 8.5) { outputColor = vec4(historyFraction, historyDepthTolerance, historyWeight) }
)");
    auto probe=f.pool.acquire(probeSource);
    auto copy=f.pool.acquire(R"(
material ProbeCopy {
    texture2d sourceColor
    vertex {
        in pos : position
        in uv : texcoord
        out vUv : texcoord = uv
        return vec4(pos.x, pos.y, 0.0, 1.0)
    }
    fragment { in vUv : texcoord
        return sample(sourceColor, vUv)
    }
}
)");
    CHECK(fill.isValid() && motion.isValid() && probe.isValid() && copy.isValid());
    if(!fill.isValid() || !motion.isValid() || !probe.isValid() || !copy.isValid()) return;
    const auto gbuffer=f.adapter.createGbufferFrameBuffer(kSize,kSize);
    CHECK(bgfx::isValid(gbuffer));
    if(!bgfx::isValid(gbuffer)) return;
    const auto motionTex=f.adapter.createRenderTargetTexture2D(kSize,kSize,
        bgfx::TextureFormat::RGBA16F,BGFX_SAMPLER_POINT|BGFX_SAMPLER_U_CLAMP|BGFX_SAMPLER_V_CLAMP);
    const auto motionFbo=f.adapter.createBorrowedColorDepthFrameBuffer(motionTex,
        f.adapter.getFboAttachment(gbuffer,4));
    const auto colorFbo=f.adapter.createFrameBuffer(kSize,kSize,bgfx::TextureFormat::RGBA8,false,false);
    CHECK(bgfx::isValid(motionFbo) && bgfx::isValid(colorFbo));
    if(!bgfx::isValid(motionFbo) || !bgfx::isValid(colorFbo)) {
        if(bgfx::isValid(motionFbo)) bgfx::destroy(motionFbo);
        if(bgfx::isValid(colorFbo)) bgfx::destroy(colorFbo);
        if(bgfx::isValid(motionTex)) bgfx::destroy(motionTex);
        bgfx::destroy(gbuffer); return;
    }
    struct Vertex { float p[3], n[3], t[4], uv[2], ids[4], weights[4]; };
    std::vector<Vertex> vertices;
    const auto quad=[&](std::array<std::array<float,3>,4> points) {
        for(int i:{0,1,2,0,2,3}) {
            const auto p=points[i];
            vertices.push_back({{p[0],p[1],p[2]},{0,0,-1},{1,0,0,1},{0,0},{0,0,0,0},{1,0,0,0}});
        }
    };
    quad({{{-24,-24,8},{24,-24,8},{24,24,8},{-24,24,8}}});
    // One planar near surface, with a slanted silhouette and depth gradient.
    quad({{{-2,-2,.3f},{-.20f,-2,.57f},{.28f,2,1.442f},{-2,2,1.1f}}});
    const std::array<std::array<float,3>,8> corners={{{-1,-1,-1},{1,-1,-1},{1,1,-1},{-1,1,-1},
        {-1,-1,1},{1,-1,1},{1,1,1},{-1,1,1}}};
    const int faces[6][4]={{0,1,2,3},{1,5,6,2},{5,4,7,6},{4,0,3,7},{3,2,6,7},{4,5,1,0}};
    for(int close=0;close<2;++close) for(const auto& face:faces) {
        std::array<std::array<float,3>,4> points{};
        for(int i=0;i<4;++i) {
            const auto p=corners[face[i]];
            const float x=.9063078f*p[0]+.4226183f*p[2], z=-.4226183f*p[0]+.9063078f*p[2];
            const float rx=.9238795f*x-.3826834f*p[1], ry=.3826834f*x+.9238795f*p[1];
            const float scale=close?.16f:.45f;
            points[i]={rx*scale+.13f,ry*scale,z*scale+(close?.28f:1.1f)};
        }
        quad(points);
    }
    bgfx::VertexLayout layout;
    layout.begin().add(bgfx::Attrib::Position,3,bgfx::AttribType::Float)
        .add(bgfx::Attrib::Normal,3,bgfx::AttribType::Float)
        .add(bgfx::Attrib::Tangent,4,bgfx::AttribType::Float)
        .add(bgfx::Attrib::TexCoord0,2,bgfx::AttribType::Float)
        .add(bgfx::Attrib::Indices,4,bgfx::AttribType::Float)
        .add(bgfx::Attrib::Weight,4,bgfx::AttribType::Float).end();
    const auto vb=bgfx::createVertexBuffer(bgfx::copy(vertices.data(),uint32_t(vertices.size()*sizeof(Vertex))),layout);
    CHECK(bgfx::isValid(vb));
    if(!bgfx::isValid(vb)) {
        bgfx::destroy(motionFbo); bgfx::destroy(motionTex);
        bgfx::destroy(colorFbo); bgfx::destroy(gbuffer); return;
    }
    const auto white=f.input(std::vector<Pixel>(kSize*kSize,Pixel{1,1,1,1}),true,true);
    const auto normal=f.input(std::vector<Pixel>(kSize*kSize,Pixel{.5f,.5f,1,1}),true,true);
    const auto identity=ayt::math::Float4x4::identity();
    float identityData[16]; toBgfxColumnMajor(identity,identityData);
    std::array<float,128*16> bones{};
    for(int i=0;i<128;++i) std::copy(identityData,identityData+16,bones.data()+i*16);
    auto base=identity; base(2,2)=100.0f/99.9f; base(2,3)=-10.0f/99.9f; base(3,2)=1; base(3,3)=0;
    auto uniform=[](const ayt::shader::ShaderResource& p,const char* name,const void* value,size_t size) {
        p.setUniform(p.getUniformBinding(name),value,size);
    };
    auto copyDraw=[&](uint8_t view,bgfx::TextureHandle tex,bgfx::FrameBufferHandle target) {
        configureFullscreenPassView(f.adapter,view,target,0,0,kSize,kSize);
        f.geometry.bind(f.adapter); f.adapter.setStateDepthTestAlways();
        copy.setTexture(0,copy.getTextureBinding("sourceColor"),toShaderTexture(tex));
        copy.submit({view,0});
    };
    const auto resolve=f.program;
    for(int shape=0;shape<3;++shape) for(int background=0;background<2;++background) {
        std::vector<Pixel> history(kSize*kSize,Pixel{0,0,0,-1}), previous;
        unsigned missingMotion=0; std::array<unsigned,7> reasons{};
        float rejectJump=0,acceptedJump=0; unsigned rejectedChangedPixels=0;
        bool detailed=false;
        for(int frame=0;frame<40;++frame) {
            const auto jitter=taaHaltonJitter(frame%8), oldJitter=taaHaltonJitter((frame+7)%8);
            const auto projection=taaApplyProjectionJitter(base,jitter,kSize,kSize);
            const auto oldProjection=taaApplyProjectionJitter(base,oldJitter,kSize,kSize);
            float oldData[16]; toBgfxColumnMajor(oldProjection,oldData);
            for(uint8_t view=0;view<2;++view) {
                f.adapter.setViewMode(view,bgfx::ViewMode::Sequential);
                f.adapter.setViewFrameBuffer(view,view==0?gbuffer:motionFbo);
                f.adapter.setViewRect(view,0,0,kSize,kSize);
                f.adapter.setViewTransform(view,identity,projection);
                f.adapter.setViewClearRaw(view,view==0?BGFX_CLEAR_COLOR|BGFX_CLEAR_DEPTH:BGFX_CLEAR_COLOR,0,1,0);
                f.adapter.touch(view);
                for(int object=background?0:1;object<2;++object) {
                    f.adapter.setTransform(identity);
                    bgfx::setVertexBuffer(0,vb,object?(shape==0?6:12+(shape-1)*36):0,
                        object && shape!=0?36:6);
                    const float zero[4]={0,0,0,0},one[4]={1,0,0,0};
                    if(view==0) {
                        const float color[4]={object?1.0f:0.0f,0,object?0.0f:1.0f,1};
                        uniform(fill,"baseColor",color,sizeof(color));
                        for(const char* name:{"metallic","emissive","castSkinned","materialModel","doubleSided"}) uniform(fill,name,zero,sizeof(zero));
                        for(const char* name:{"ao","roughness","normalYSign"}) uniform(fill,name,one,sizeof(one));
                        uniform(fill,"u_normalMatrix",identityData,sizeof(identityData));
                        uniform(fill,"cameraPos",zero,sizeof(zero));
                        uniform(fill,"bones",bones.data(),sizeof(bones));
                        const char* names[]={"albedoMap","normalMap","metallicMap","roughnessMap","aoMap","emissiveMap"};
                        for(uint8_t i=0;i<6;++i) fill.setTexture(i,fill.getTextureBinding(names[i]),toShaderTexture(i==1?normal:white));
                        f.adapter.setStateOpaqueLEQUAL(true); fill.submit({view,0});
                    } else {
                        const float params[4]={0,1,0,1}, offsets[4]={jitter.x/kSize,jitter.y/kSize,oldJitter.x/kSize,oldJitter.y/kSize};
                        uniform(motion,"motionParams",params,sizeof(params)); uniform(motion,"motionJitter",offsets,sizeof(offsets));
                        uniform(motion,"previousWorld",identityData,sizeof(identityData)); uniform(motion,"previousViewProjection",oldData,sizeof(oldData));
                        uniform(motion,"bones",bones.data(),sizeof(bones)); uniform(motion,"previousBones",bones.data(),sizeof(bones));
                        f.adapter.setStateColorLEQUAL(true); motion.submit({view,0});
                    }
                }
            }
            copyDraw(2,f.adapter.getFboAttachment(gbuffer,0),colorFbo);
            copyDraw(3,motionTex,f.target);
            const auto velocities=f.readTarget(4);
            // Later readback uses view 1; do not let its previous Motion
            // clear erase the input while diagnosing Resolve in a new frame.
            f.adapter.setViewClearNone(1);
            copyDraw(0,f.adapter.getFboAttachment(gbuffer,3),f.target);
            const auto coverage=f.readTarget();
            for(size_t i=0;i<coverage.size();++i) if(coverage[i][3]>.5f && velocities[i][3]<.5f) ++missingMotion;
            const auto historyTex=f.input(history,true);
            const std::array<bgfx::TextureHandle,6> bindings={f.adapter.getFboAttachment(colorFbo,0),historyTex,
                f.adapter.getFboAttachment(gbuffer,2),f.adapter.getFboAttachment(gbuffer,3),motionTex,f.adapter.getFboAttachment(gbuffer,4)};
            f.program=probe; f.submitResolve(jitter,bindings,frame>0,6,f.target,projection,true);
            const auto diagnostic=f.readTarget();
            if(kSize==127 && shape==1 && background==1 && frame>=6 && frame<16) {
                const size_t watched=108*kSize+90;
                std::cout << "[TAA watched] legacy=" << legacyFeedback << " frame=" << frame << " old=" << history[watched][0]
                          << " reason=" << diagnostic[watched][0] << " feedback=" << diagnostic[watched][1];
                for(int mode:{7,9}) {
                    f.submitResolve(jitter,bindings,frame>0,float(mode),f.target,projection,true);
                    const auto detail=f.readTarget();
                    std::cout << " mode" << mode << '=';
                    for(float v:detail[watched]) std::cout << v << ',';
                }
                std::cout << '\n';
            }
            f.program=resolve; f.submitResolve(jitter,bindings,frame>0,0,f.target,projection,true);
            history=f.readTarget();
            if(frame>=8) for(int y=4;y<kSize-4;++y) for(int x=4;x<kSize-4;++x) {
                const auto i=y*kSize+x; const int reason=std::clamp(int(diagnostic[i][0]+.5f),0,6);
                ++reasons[reason]; const float jump=std::abs(history[i][0]-previous[i][0]);
                if(reason) {
                    rejectJump=std::max(rejectJump,jump); if(jump>.05f) ++rejectedChangedPixels;
                    if(jump>.1f && !detailed) {
                        detailed=true;
                        std::cout << "[TAA rejected pixel] shape=" << shape << " bg=" << background << " frame=" << frame
                                  << " xy=" << x << ',' << y << " old=";
                        for(float v:previous[i]) std::cout << v << ',';
                        std::cout << " new="; for(float v:history[i]) std::cout << v << ',';
                        std::cout << " diagnostic="; for(float v:diagnostic[i]) std::cout << v << ',';
                        std::cout << '\n';
                        for(int mode=7;mode<=9;++mode) {
                            f.program=probe; f.submitResolve(jitter,bindings,true,float(mode),f.target,projection,true);
                            const auto details=f.readTarget();
                            std::cout << "[TAA detail] mode=" << mode << " values=";
                            for(float v:details[i]) std::cout << v << ',';
                            std::cout << '\n';
                        }
                        f.program=resolve;
                    }
                }
                else acceptedJump=std::max(acceptedJump,jump);
            }
            previous=history;
        }
        std::cout << "[TAA rejection probe] legacy=" << legacyFeedback << " size=" << kSize << " shape=" << shape << " background=" << background << " missingMotion=" << missingMotion
                  << " reasons="; for(auto n:reasons) std::cout << n << ',';
        std::cout << " rejectedJump=" << rejectJump << " acceptedJump=" << acceptedJump
                  << " rejectedChangedPixels=" << rejectedChangedPixels << '\n';
        CHECK(missingMotion==0u);
        CHECK(reasons[0]>0u); // The scene must actually accumulate history.
        // A/B control: v9 must reproduce abrupt resets; production support
        // confidence must prevent >0.05 reset steps in these static scenes.
        if(kSize==127) {
            if(!legacyFeedback) { CHECK(rejectedChangedPixels==0u); }
            else if(shape<2) { CHECK(rejectedChangedPixels>0u); }
        }
    }
    f.program=resolve;
    bgfx::destroy(vb); bgfx::destroy(motionFbo); bgfx::destroy(motionTex);
    bgfx::destroy(colorFbo); bgfx::destroy(gbuffer);
#else
    SKIP_TEST("Real GPU regression currently requires the Windows D3D test harness");
#endif
}

TEST_SUITE_END

TEST_SUITE(AYRenderer_TAAEdgeGpu)

TEST_CASE(taa_static_sloped_surface_retains_history_without_accepting_disocclusion)
{
#ifdef _WIN32
    const char* backend=std::getenv("AY_TAA_GPU_TEST");
    if (!backend || !backend[0]) SKIP_TEST("Requires AY_TAA_GPU_TEST=d3d11/d3d12; no real-device validation performed");
    TaaGpuFixture fixture;
    const bool ready=fixture.initialize(backend,true);
    CHECK(ready);
    if(!ready) return;
    float flatPeak=0;
    for(int scenario=0;scenario<3;++scenario) {
        const float slope=scenario==0 ? 0.0f : .01f;
        const bool footprintEnabled=scenario!=1; // No-footprint control reproduces v8.
        std::vector<Pixel> history(kSize*kSize,Pixel{0,0,0,-1});
        std::vector<float> low(kSize*kSize,1),high(kSize*kSize,0);
        unsigned rejected=0,checked=0;
        for(int frame=0;frame<24;++frame) {
            const auto jitter=taaHaltonJitter(frame%8);
            std::vector<Pixel> current(kSize*kSize),world(kSize*kSize),surface(kSize*kSize),velocity(kSize*kSize);
            for(int y=0;y<kSize;++y) for(int x=0;x<kSize;++x) {
                const size_t i=y*kSize+x;
                const bool foreground=x+.5f-jitter.x > 16.55f + .13f*(y+.5f-jitter.y-16);
                const float z=foreground ? .2f+slope*(x+.5f-jitter.x) : .9f;
                current[i]=foreground ? Pixel{1,0,0,1} : Pixel{0,0,1,1};
                world[i]={0,0,z,1}; surface[i]={0,0,0,1};
                velocity[i]={0,0,z,fixtureMotionCode(z,foreground && footprintEnabled?slope:0)};
            }
            if(frame>=16) {
                const auto weights=fixture.dispatch(jitter,current,history,world,surface,velocity,true,2);
                for(int y=8;y<24;++y) for(int x=16;x<21;++x) {
                    ++checked;
                    if(weights[y*kSize+x][0]<.01f) ++rejected;
                }
            }
            history=fixture.dispatch(jitter,current,history,world,surface,velocity,frame!=0);
            if(frame>=16) for(size_t i=0;i<history.size();++i) {
                low[i]=std::min(low[i],history[i][0]); high[i]=std::max(high[i],history[i][0]);
            }
        }
        float peak=0;
        for(int y=8;y<24;++y) for(int x=16;x<21;++x) peak=std::max(peak,high[y*kSize+x]-low[y*kSize+x]);
        std::cout << "[TAA slope] gradient=" << slope << " footprint=" << footprintEnabled
                  << " rejected=" << rejected << '/' << checked << " peak=" << peak << '\n';
        if(scenario==0) flatPeak=peak;
        if(scenario==2) { CHECK(peak<=flatPeak+.003f); }
        // Small silhouette-coverage changes may reject history; a stationary
        // sloped face must not lose half its history merely due to jitter.
        if(footprintEnabled) { CHECK(rejected<=8u); }
        else { CHECK(rejected>checked/4); }
        std::vector<Pixel> current(kSize*kSize,Pixel{0,0,1,1});
        std::vector<Pixel> world(kSize*kSize,Pixel{0,0,.5f,1});
        std::vector<Pixel> surface(kSize*kSize,Pixel{0,0,0,1});
        std::vector<Pixel> velocity(kSize*kSize,Pixel{0,0,.5f,fixtureMotionCode(.5f,slope)});
        std::vector<Pixel> occluded(kSize*kSize,Pixel{1,0,0,.47f});
        const auto weight=fixture.dispatch({},current,occluded,world,surface,velocity,true,2);
        CHECK(weight[16*kSize+16][0]==0);
        const auto resolved=fixture.dispatch({},current,occluded,world,surface,velocity,true);
        CHECK(resolved[16*kSize+16][0]<.001f);
        CHECK(resolved[16*kSize+16][2]>.999f);
        // Even a large footprint cannot legitimize a point outside the old
        // depth clip range. Missing motion remains invalid as well.
        for(auto& v:velocity) v={0,0,-.1f,1};
        const auto clipped=fixture.dispatch({},current,occluded,world,surface,velocity,true,2);
        CHECK(clipped[16*kSize+16][0]==0);
        for(auto& v:velocity) v={0,0,.47f,2};
        const auto extreme=fixture.dispatch({},current,occluded,world,surface,velocity,true,2);
        CHECK(extreme[16*kSize+16][0]==0);
        for(auto& v:velocity) v={0,0,.47f,0};
        const auto missing=fixture.dispatch({},current,occluded,world,surface,velocity,true,2);
        CHECK(missing[16*kSize+16][0]==0);
    }
    // Depth provenance: history alpha must use sampled raster depth rather
    // than reconstructing depth from an imprecise world-position attachment.
    const auto white=fixture.input(std::vector<Pixel>(kSize*kSize,Pixel{1,1,1,1}),true,true);
    const auto incorrectWorld=fixture.input(std::vector<Pixel>(kSize*kSize,Pixel{0,0,.45f,1}),true);
    const auto motion=fixture.input(std::vector<Pixel>(kSize*kSize,Pixel{0,0,.5f,1}),true);
    const auto depth=fixture.input(std::vector<Pixel>(kSize*kSize,Pixel{.5f,0,0,0}),true);
    fixture.submitResolve({}, {white,white,incorrectWorld,white,motion,depth},false,0,fixture.target);
    const auto raster=fixture.readTarget();
    CHECK(std::abs(raster[16*kSize+16][3]-.5f)<.001f);
#else
    SKIP_TEST("Real GPU regression currently requires the Windows D3D test harness");
#endif
}

TEST_CASE(taa_recursive_hard_edges_converge_without_surface_class_flicker)
{
#ifdef _WIN32
    const char* backend = std::getenv("AY_TAA_GPU_TEST");
    if (!backend || !backend[0]) SKIP_TEST("Requires AY_TAA_GPU_TEST=d3d11/d3d12; no real-device validation performed");
    TaaGpuFixture fixture;
    const bool ready = fixture.initialize(backend, true);
    CHECK(ready);
    if (!ready) return;
    for (int scenario = 0; scenario < 3; ++scenario) {
        std::vector<Pixel> history(kSize*kSize, Pixel{0,0,0,-1});
        std::vector<Pixel> low(kSize*kSize, Pixel{1,1,1,1}), high(kSize*kSize, Pixel{0,0,0,0});
        std::array<std::vector<Pixel>, 8> finalCycle;
        for (int frame = 0; frame < 96; ++frame) {
            const auto jitter = taaHaltonJitter(frame % 8);
            std::vector<Pixel> current(kSize*kSize), world(kSize*kSize), surface(kSize*kSize), velocity(kSize*kSize);
            for (int y = 0; y < kSize; ++y) for (int x = 0; x < kSize; ++x) {
                const float slope = scenario == 0 ? 0.0f : 0.41421356f;
                const float distance = x + .5f - jitter.x - 16.55f - slope*(y + .5f - jitter.y - 16.5f);
                const bool foreground = scenario == 2 ? std::abs(distance) < .4f : distance >= 0;
                const size_t i = y*kSize+x;
                current[i] = foreground ? Pixel{1,0,0,1} : Pixel{0,0,1,1};
                world[i] = {0,0,.2f,1};
                surface[i] = {0,0,0,foreground ? 1.0f : 0.0f};
                velocity[i] = {0,0,.2f,foreground ? 1.0f : 0.0f};
            }
            // Crucially feed the GPU result, not a fabricated ideal history,
            // into the next frame. Use production RGBA8 + RGBA16F precision.
            history = fixture.dispatch(jitter, current, history, world, surface, velocity, frame != 0);
            if (frame >= 88) finalCycle[frame - 88] = history;
            if (frame >= 64) for (size_t i = 0; i < history.size(); ++i)
                for (int c = 0; c < 3; ++c) { low[i][c] = std::min(low[i][c], history[i][c]); high[i][c] = std::max(high[i][c], history[i][c]); }
        }
        float peakToPeak = 0;
        size_t worstPixel = 0;
        for (int y = 8; y < 24; ++y) for (int x = 8; x < 24; ++x)
            for (int c = 0; c < 3; ++c) {
                const float difference = high[y*kSize+x][c]-low[y*kSize+x][c];
                if (difference > peakToPeak) { peakToPeak = difference; worstPixel = y*kSize+x; }
            }
        std::cout << "[TAA recursive edge] scenario=" << scenario << " peak-to-peak=" << peakToPeak << '\n';
        std::cout << "[TAA worst pixel] x=" << worstPixel%kSize << " y=" << worstPixel/kSize;
        for (const auto& phase : finalCycle) std::cout << " (R=" << phase[worstPixel][0] << ",depth=" << phase[worstPixel][3] << ')';
        std::cout << '\n';
        CHECK(peakToPeak < 0.10f);
        // Red/blue coverage must conserve energy and cannot invent green.
        for (const auto& phase : finalCycle) {
            float energyError = 0, greenLeak = 0;
            for (const auto& pixel : phase) {
                energyError = std::max(energyError, std::abs(pixel[0]+pixel[2]-1));
                greenLeak = std::max(greenLeak, std::abs(pixel[1]));
            }
            CHECK(energyError < .005f);
            CHECK(greenLeak < .002f);
        }
    }

    // Saturated colors detect an incorrect YCoCg inverse that grayscale
    // cannot: (Y-Co)-Cg must not be parsed as Y-(Co-Cg).
    const size_t center = 16*kSize+16;
    std::vector<Pixel> world(kSize*kSize, Pixel{0,0,.2f,1});
    std::vector<Pixel> surface(kSize*kSize, Pixel{0,0,0,1});
    std::vector<Pixel> velocity(kSize*kSize, Pixel{0,0,.2f,1});
    for (const Pixel color : {Pixel{1,0,0,1}, Pixel{0,1,0,1}, Pixel{0,0,1,1}, Pixel{.25f,.5f,.75f,1}}) {
        std::vector<Pixel> current(kSize*kSize, color), history=current;
        for (auto& p : history) p[3] = .2f;
        for (int frame=0; frame<16; ++frame)
            history = fixture.dispatch(taaHaltonJitter(frame%8), current, history, world, surface, velocity, true);
        for (int c=0; c<3; ++c) CHECK(std::abs(history[center][c]-color[c]) < .004f);
    }

    // Translate a red strip by 8 pixels. Its matching old surface is retained;
    // the uncovered region rejects old foreground immediately (no red trail).
    std::vector<Pixel> current(kSize*kSize, Pixel{0,0,1,1});
    std::vector<Pixel> history(kSize*kSize, Pixel{0,0,1,-1});
    auto strip = [&](int left, float movement) {
        for (int y=0; y<kSize; ++y) for (int x=0; x<kSize; ++x) {
            const size_t i=y*kSize+x;
            const bool foreground=x>=left && x<left+5;
            current[i]=foreground ? Pixel{1,0,0,1} : Pixel{0,0,1,1};
            surface[i]={0,0,0,foreground ? 1.0f : 0.0f};
            velocity[i]={movement/kSize,0,.2f,foreground ? 1.0f : 0.0f};
        }
    };
    strip(8, 0);
    history=fixture.dispatch({},current,history,world,surface,velocity,false);
    strip(16, 8);
    const auto moved=fixture.dispatch({},current,history,world,surface,velocity,true);
    const size_t uncovered=16*kSize+10, moving=16*kSize+18;
    CHECK(moved[uncovered][0] < .002f);
    CHECK(moved[uncovered][2] > .998f);
    CHECK(moved[moving][0] > .998f);
    const auto rejection=fixture.dispatch({},current,history,world,surface,velocity,true,1);
    CHECK(rejection[uncovered][0] > .998f);
    CHECK(rejection[moving][1] > .998f);
    const auto feedback=fixture.dispatch({},current,history,world,surface,velocity,true,2);
    CHECK(feedback[uncovered][0] < .002f);
    CHECK(std::abs(feedback[moving][0]-.785f) < .002f);
    const auto motion=fixture.dispatch({},current,history,world,surface,velocity,true,4);
    CHECK(motion[moving][0] > .998f);
    CHECK(std::abs(motion[moving][1]-.5f) < .002f);
    const auto reprojected=fixture.dispatch({},current,history,world,surface,velocity,true,5);
    CHECK(reprojected[moving][0] > .998f);
    const auto reset=fixture.dispatch({},current,history,world,surface,velocity,false,2);
    CHECK(reset[moving][0] < .002f);
    // A whole-field change must be clipped; diagnostics cannot alter inputs.
    for(auto& pixel:current) pixel={0,1,0,1};
    const auto clipping=fixture.dispatch({},current,history,world,surface,velocity,true,3);
    CHECK(clipping[moving][0] > .99f);
    const auto changed=fixture.dispatch({},current,history,world,surface,velocity,true);
    CHECK(changed[moving][1] > .998f);
#else
    SKIP_TEST("Real GPU regression currently requires the Windows D3D test harness");
#endif
}

TEST_SUITE_END

TEST_SUITE(AYRenderer_TAAFarDepthGpu)
TEST_CASE(taa_far_disocclusion_rejects_history_inside_current_color_bounds)
{
#ifdef _WIN32
    const char* backend=std::getenv("AY_TAA_GPU_TEST");
    if(!backend || !backend[0])SKIP_TEST("Requires isolated AY_TAA_GPU_TEST=d3d11/d3d12");
    TaaGpuFixture f;
    const bool ready=f.initialize(backend,true);
    CHECK(ready);if(!ready)return;
    const auto expectedBackend=std::string(backend)=="d3d12"
        ?bgfx::RendererType::Direct3D12:bgfx::RendererType::Direct3D11;
    CHECK(bgfx::getRendererType()==expectedBackend);
    if(bgfx::getRendererType()!=expectedBackend)return;

    GBufferPass gbuffer;gbuffer.setGbufferSize(kSize,kSize);
    MotionVectorPass motion;motion.setOutputSize(kSize,kSize);motion.setRequestedThisFrame(true);
    GpuMesh mesh;
    struct Cleanup {
        BGFXAdapter& adapter;MotionVectorPass& motion;GBufferPass& gbuffer;GpuMesh& mesh;
        ~Cleanup(){motion.destroyResources(adapter);gbuffer.destroyResources(adapter);
            adapter.destroy(mesh.vertexBuffer);adapter.destroy(mesh.indexBuffer);}
    } cleanup{f.adapter,motion,gbuffer,mesh};
    struct Vertex {float p[3],n[3],uv[2],t[4],ids[4],weights[4];};
    const Vertex vertices[]={
        {{-1,-1,0},{0,0,-1},{0,1},{1,0,0,1},{0,0,0,0},{1,0,0,0}},
        {{1,-1,0},{0,0,-1},{1,1},{1,0,0,1},{0,0,0,0},{1,0,0,0}},
        {{1,1,0},{0,0,-1},{1,0},{1,0,0,1},{0,0,0,0},{1,0,0,0}},
        {{-1,1,0},{0,0,-1},{0,0},{1,0,0,1},{0,0,0,0},{1,0,0,0}}};
    const uint16_t indices[]={0,2,1,0,3,2};
    bgfx::VertexLayout layout;
    layout.begin().add(bgfx::Attrib::Position,3,bgfx::AttribType::Float)
        .add(bgfx::Attrib::Normal,3,bgfx::AttribType::Float).add(bgfx::Attrib::TexCoord0,2,bgfx::AttribType::Float)
        .add(bgfx::Attrib::Tangent,4,bgfx::AttribType::Float).add(bgfx::Attrib::Indices,4,bgfx::AttribType::Float)
        .add(bgfx::Attrib::Weight,4,bgfx::AttribType::Float).end();
    mesh.vertexBuffer=f.adapter.createVertexBuffer(vertices,sizeof(vertices),layout);
    mesh.indexBuffer=f.adapter.createIndexBuffer(indices,sizeof(indices));mesh.indexCount=6;
    CHECK(bgfx::isValid(mesh.vertexBuffer)&&bgfx::isValid(mesh.indexBuffer));
    if(!bgfx::isValid(mesh.vertexBuffer)||!bgfx::isValid(mesh.indexBuffer))return;
    std::unordered_map<uint64_t,GpuMesh> meshes{{1,mesh}};
    constexpr float currentValue=51.f/255.f,oldValue=77.f/255.f;
    std::vector<Pixel> oldPixels(kSize*kSize,Pixel{oldValue,oldValue,oldValue,1});
    std::vector<Pixel> currentPixels(kSize*kSize);
    for(int y=0;y<kSize;++y)for(int x=0;x<kSize;++x){
        const float value=(x%3==0?26.f:(x%3==1?51.f:77.f))/255.f;
        currentPixels[size_t(y)*kSize+x]={value,value,value,1};
    }
    const auto oldTexture=f.input(oldPixels,true,true);
    const auto currentTexture=f.input(currentPixels,true,true);
    const auto historyTexture=bgfx::createTexture2D(kSize,kSize,false,1,bgfx::TextureFormat::RGBA16F,
        BGFX_TEXTURE_BLIT_DST|BGFX_SAMPLER_POINT|BGFX_SAMPLER_U_CLAMP|BGFX_SAMPLER_V_CLAMP);
    CHECK(bgfx::isValid(oldTexture)&&bgfx::isValid(currentTexture)&&bgfx::isValid(historyTexture));
    if(bgfx::isValid(historyTexture))f.textures.push_back(historyTexture);
    if(!bgfx::isValid(oldTexture)||!bgfx::isValid(currentTexture)||!bgfx::isValid(historyTexture))return;
    std::unordered_map<uint64_t,GpuTexture> textures;
    textures[1].handle=oldTexture;textures[2].handle=currentTexture;
    for(auto& [id,texture]:textures){texture.width=kSize;texture.height=kSize;}
    std::unordered_map<uint64_t,GpuMaterial> materials;
    auto& material=materials[1];material.shader=f.program;material.doubleSided=true;
    material.hasColorOverride=true;material.colorOverride={1,1,1,1};
    material.textures.push_back({"baseColorTexture",ayt::shader::InvalidBinding,{1}});
    ayt::render::RenderScene scene;
    FrameContext frame;frame.view=ayt::math::Float4x4::identity();frame.cameraPosition={0,0,0};
    frame.frustumCulling=false;
    PassExecContext ctx{f.adapter,f.pool,scene,meshes,textures,materials,0,0,kSize,kSize,frame};
    ctx.gbufferPass=&gbuffer;ctx.motionVectorPass=&motion;

    // Every current surface has an actual previous MotionVectorPass draw,
    // including background draws hidden by the foreground at seed time.
    const auto drawScene=[&](bool perspective,bool occluded,bool oldColor){
        scene.clear();material.textures[0].texture.id=oldColor?1:2;
        for(int object=0;object<(occluded?2:1);++object){
            const float z=object?500.f:1000.f;
            ayt::render::DrawItem item;item.mesh.id=1;item.material.id=1;item.motionObjectId=object+1;
            item.world=ayt::math::Float4x4::identity();
            item.world.row[0].x=item.world.row[1].y=perspective?z:1.f;
            item.world.row[2].w=z;scene.add(item);
        }
        CHECK(gbuffer.execute(ctx)==(occluded?2u:1u));
        // Separate completion boundaries make GBuffer -> borrowed depth ->
        // resolve order explicit without changing the engine View remap.
        f.adapter.endFrame();
        CHECK(motion.execute(ctx)==(occluded?2u:1u));f.adapter.endFrame();
    };
    const auto resolve=[&](bool hasHistory,float debugMode){
        const std::array<bgfx::TextureHandle,6> bindings={gbuffer.gbufferAlbedoRt(),historyTexture,
            gbuffer.gbufferWorldPositionRt(),gbuffer.gbufferMaterialRt(),motion.velocityTexture(),gbuffer.gbufferDepthRt()};
        const char* names[]={"currentColor","historyColor","worldPosition","geometryData","motionVectors","sceneDepth"};
        configureFullscreenPassView(f.adapter,0,f.target,0,0,kSize,kSize);f.geometry.bind(f.adapter);
        for(uint8_t i=0;i<6;++i)f.program.setTexture(i,f.program.getTextureBinding(names[i]),toShaderTexture(bindings[i]));
        const float metrics[4]={1.f/kSize,1.f/kSize,float(kSize),float(kSize)};
        const float params[4]={TAAPass::kStaticHistoryWeight,TAAPass::kMovingHistoryWeight,
            TAAPass::kNeighborhoodExpansion,hasHistory?1.f:0.f};
        const bool perspectiveDepth=std::abs(frame.projection(3,3))<1.e-5f
            && std::abs(frame.projection(3,2))>1.e-5f;
        const float jitter[4]={0,0,1,1},depth[4]={TAAPass::kHistoryDepthTolerance,debugMode,
            perspectiveDepth?1.f:0.f,TAAPass::kHistoryDepthRelativeTolerance};
        float vp[16];toBgfxColumnMajor(frame.projection*frame.view,vp);
        f.program.setUniform(f.program.getUniformBinding("taaMetrics"),metrics,sizeof(metrics));
        f.program.setUniform(f.program.getUniformBinding("taaParams"),params,sizeof(params));
        f.program.setUniform(f.program.getUniformBinding("taaJitter"),jitter,sizeof(jitter));
        f.program.setUniform(f.program.getUniformBinding("taaDepthParams"),depth,sizeof(depth));
        f.program.setUniform(f.program.getUniformBinding("currentViewProjection"),vp,sizeof(vp));
        f.adapter.setStateDepthTestAlways();f.program.submit({0,0});return f.readTarget();
    };
    for(bool perspective:{true,false})for(bool reveal:{false,true}){
        // Independently authored LH projection; no depth reconstruction from
        // the production shader appears in the expected color/validity oracle.
        frame.projection=ayt::math::Float4x4::identity();
        frame.projection.row[2].z=perspective?20000.f/19999.9f:1.f/19999.9f;
        frame.projection.row[2].w=perspective?-2000.f/19999.9f:-.1f/19999.9f;
        frame.projection.row[3].z=perspective?1.f:0.f;
        frame.projection.row[3].w=perspective?0.f:1.f;
        motion.invalidateHistory();
        drawScene(perspective,reveal,true); // Warm Motion's genuine object history.
        drawScene(perspective,reveal,true);
        const auto seed=resolve(false,0);
        bgfx::blit(200,historyTexture,0,0,f.targetTexture);f.adapter.endFrame();
        drawScene(perspective,false,false);
        const auto image=resolve(true,0);
        const auto valid=resolve(true,1);
        const auto feedback=resolve(true,2);
        const auto clipping=resolve(true,3);
        unsigned checked=0;
        const float storedOld=bx::halfToFloat(bx::halfFromFloat(oldValue));
        const float expectedColor=reveal?currentValue:
            currentValue+(storedOld-currentValue)*TAAPass::kStaticHistoryWeight;
        // Test every interior center of the dark/medium/bright stripe triplet.
        // All 3x3 color bounds contain oldValue, so clipping cannot mask depth.
        for(int y=4;y<kSize-4;++y)for(int x=4;x<kSize-4;++x)if(x%3==1){
            const size_t p=size_t(y)*kSize+x;++checked;
            CHECK_FLOAT_EQ(seed[p][0],storedOld,.0005f);
            for(int c=0;c<3;++c)CHECK_FLOAT_EQ(image[p][c],expectedColor,.001f);
            CHECK_FLOAT_EQ(valid[p][0],reveal?1.f:0.f,.001f);
            CHECK_FLOAT_EQ(valid[p][1],reveal?0.f:1.f,.001f);
            CHECK_FLOAT_EQ(feedback[p][0],reveal?0.f:TAAPass::kStaticHistoryWeight,.001f);
            CHECK_FLOAT_EQ(clipping[p][0],0.f,.001f);
        }
        CHECK(checked==192u);
        const size_t watched=size_t(16)*kSize+16;
        std::cerr<<"[TAA far depth] projection="<<(perspective?"perspective":"orthographic")
            <<" reveal="<<reveal<<" seed="<<seed[watched][0]<<" seedDepth="<<seed[watched][3]
            <<" output="<<image[watched][0]<<" expected="<<expectedColor
            <<" currentDepth="<<image[watched][3]<<" feedback="<<feedback[watched][0]
            <<" valid="<<valid[watched][1]<<" clip="<<clipping[watched][0]<<'\n';
    }
#else
    SKIP_TEST("Windows D3D device required");
#endif
}
TEST_SUITE_END

TEST_SUITE(AYRenderer_TAAEncodingBoundaryGpu)

TEST_CASE(taa_invalid_geometry_history_does_not_become_sky_in_perspective_encoding)
{
#ifdef _WIN32
    const char* backend=std::getenv("AY_TAA_GPU_TEST");
    if(!backend || !backend[0])SKIP_TEST("Requires isolated AY_TAA_GPU_TEST=d3d11/d3d12");
    if(std::string(backend)!="d3d11" && std::string(backend)!="d3d12")
        SKIP_TEST("Choose an actual D3D backend explicitly");
    TaaGpuFixture f;
    const bool ready=f.initialize(backend,true);CHECK(ready);if(!ready)return;
    if(bgfx::getRendererType()!=(std::string(backend)=="d3d12"
        ?bgfx::RendererType::Direct3D12:bgfx::RendererType::Direct3D11))
        throw std::runtime_error("TAA boundary fixture backend mismatch");
    const size_t watched=16*kSize+16;
    std::vector<Pixel> world(kSize*kSize,Pixel{0,0,.2f,1});
    std::vector<Pixel> coverage(kSize*kSize,Pixel{0,0,0,1});
    std::vector<Pixel> velocity(kSize*kSize,Pixel{0,0,0,0});
    std::vector<Pixel> depth(kSize*kSize,Pixel{.5f,0,0,0});
    std::vector<Pixel> seedColor(kSize*kSize,Pixel{.75f,.75f,.75f,1});
    std::vector<Pixel> emptyHistory(kSize*kSize,Pixel{0,0,0,-1});
    auto vp=ayt::math::Float4x4::identity();
    vp.row[2].z=10.f/9.9f;vp.row[2].w=-1.f/9.9f;
    vp.row[3].z=1;vp.row[3].w=0;
    const auto draw=[&](const std::vector<Pixel>& current,
                        const std::vector<Pixel>& history,bool historyValid,float debug){
        const std::array<const std::vector<Pixel>*,6> source={
            &current,&history,&world,&coverage,&velocity,&depth};
        std::array<bgfx::TextureHandle,6> bindings;
        for(size_t i=0;i<source.size();++i){
            bindings[i]=f.input(*source[i],i>=1,i==0 || i==3);
            CHECK(bgfx::isValid(bindings[i]));
            if(!bgfx::isValid(bindings[i]))throw std::runtime_error("boundary fixture texture allocation failed");
        }
        f.submitResolve({},bindings,historyValid,debug,f.target,vp,true);
        return f.readTarget();
    };
    // Seed through the real resolve, with opaque geometry but no valid motion.
    // The positive invalid marker must survive perspective complementing.
    const auto seed=draw(seedColor,emptyHistory,false,0);
    CHECK_FLOAT_EQ(seed[watched][3],2.f,.0001f);
    for(auto& p:coverage)p[3]=0;
    for(auto& p:depth)p[0]=1;
    std::vector<Pixel> current(kSize*kSize);
    for(int y=0;y<kSize;++y)for(int x=0;x<kSize;++x){
        const float c=x%3==0?0.f:(x%3==1?.2f:.8f);
        current[y*kSize+x]={c,c,c,1};
    }
    // .75 lies inside the current [0,.8] color box, so clipping cannot hide an
    // invalid geometry marker incorrectly becoming negative sky history.
    const auto image=draw(current,seed,true,0);
    const auto feedback=draw(current,seed,true,2);
    const auto validity=draw(current,seed,true,1);
    CHECK_FLOAT_EQ(image[watched][0],.2f,.001f);
    CHECK_FLOAT_EQ(image[watched][3],-1.f,.0001f);
    CHECK_FLOAT_EQ(feedback[watched][0],0.f,.0001f);
    CHECK_FLOAT_EQ(validity[watched][0],1.f,.0001f);
    CHECK_FLOAT_EQ(validity[watched][1],0.f,.0001f);
    auto skyHistory=seed;
    for(auto& p:skyHistory)p[3]=-1;
    const auto control=draw(current,skyHistory,true,0);
    const float storedSeed=seed[watched][0];
    CHECK_FLOAT_EQ(control[watched][0],.2f+(storedSeed-.2f)*.92f,.001f);
#else
    SKIP_TEST("Windows D3D device required");
#endif
}

TEST_CASE(taa_special_reactive_neighbor_cannot_hide_valid_opaque_velocity)
{
#ifdef _WIN32
    const char* backend=std::getenv("AY_TAA_GPU_TEST");
    if(!backend || !backend[0])SKIP_TEST("Requires isolated AY_TAA_GPU_TEST=d3d11/d3d12");
    if(std::string(backend)!="d3d11" && std::string(backend)!="d3d12")
        SKIP_TEST("Choose an actual D3D backend explicitly");
    TaaGpuFixture f;
    const bool ready=f.initialize(backend,true);CHECK(ready);if(!ready)return;
    if(bgfx::getRendererType()!=(std::string(backend)=="d3d12"
        ?bgfx::RendererType::Direct3D12:bgfx::RendererType::Direct3D11))
        throw std::runtime_error("TAA boundary fixture backend mismatch");
    const size_t watched=16*kSize+16,left=watched-1,right=watched+1;
    std::vector<Pixel> current(kSize*kSize),history(kSize*kSize,Pixel{.75f,.75f,.75f,.5f});
    std::vector<Pixel> world(kSize*kSize,Pixel{0,0,.7f,1});
    std::vector<Pixel> coverage(kSize*kSize,Pixel{0,0,0,1});
    std::vector<Pixel> velocity(kSize*kSize,Pixel{0,0,0,0});
    for(int y=0;y<kSize;++y)for(int x=0;x<kSize;++x){
        const float c=x%3==0?0.f:(x%3==1?.2f:.8f);
        current[y*kSize+x]={c,c,c,1};
    }
    // w=4 means reactive with usable velocity but unusable opaque depth/slope.
    // Its nearer raster depth may not displace the valid right-hand neighbor.
    world[left][2]=.1f;world[right][2]=.6f;
    velocity[left]={0,0,.5f,4};velocity[right]={0,0,.5f,1};
    const auto image=f.dispatch({},current,history,world,coverage,velocity,true,0);
    const auto feedback=f.dispatch({},current,history,world,coverage,velocity,true,2);
    CHECK_FLOAT_EQ(image[watched][0],.2f+(.75f-.2f)*.92f,.001f);
    CHECK_FLOAT_EQ(feedback[watched][0],.92f,.001f);

    // Removing the sole valid opaque neighbor must now reject; this control
    // prevents unconditional acceptance from satisfying the first comparison.
    velocity[right][3]=0;
    const auto missing=f.dispatch({},current,history,world,coverage,velocity,true,2);
    CHECK_FLOAT_EQ(missing[watched][0],0.f,.0001f);

    // The same special code remains usable at a reactive CENTER: preserve the
    // original 15% transparent feedback rather than treating it as opaque.
    velocity[watched]={0,0,.5f,4};
    const auto reactive=f.dispatch({},current,history,world,coverage,velocity,true,0);
    const auto reactiveWeight=f.dispatch({},current,history,world,coverage,velocity,true,2);
    CHECK_FLOAT_EQ(reactive[watched][0],.2f+(.75f-.2f)*(.92f*.15f),.001f);
    CHECK_FLOAT_EQ(reactiveWeight[watched][0],.92f*.15f,.001f);
#else
    SKIP_TEST("Windows D3D device required");
#endif
}
TEST_SUITE_END
