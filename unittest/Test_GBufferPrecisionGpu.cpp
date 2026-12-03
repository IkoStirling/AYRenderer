// The readback oracle is independent of the production attachment format:
// source RTs are sampled into a floating copy target, never cross-format blitted.
#if defined(_WIN32) && !defined(NOMINMAX)
#define NOMINMAX
#endif
#include <AYTest.h>
#include <AYRenderer.h>
#include <AYShader/ShaderResourcePool.h>
#include "detail/BGFXAdapter.h"
#include "detail/DeferredDecalPass.h"
#include "detail/FullscreenPassGeometry.h"
#include "detail/GBufferPass.h"
#include "detail/GpuResources.h"
#include "detail/LightingPass.h"
#include "detail/PassExecContext.h"
#include "detail/PostProcessGraphPlan.h"
#include "detail/RenderResourceBlackboard.h"
#include "detail/RenderResourceManager.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#endif

namespace {
using namespace ayt::render;
using namespace ayt::render::detail;
using namespace ayt::math;
using PrecisionPixel=std::array<float,4>;
#ifdef _WIN32
struct GBufferPrecisionFixture {
    static constexpr uint16_t size=16;
    static constexpr size_t left=size_t(size/2)*size+size/2-1;
    static constexpr size_t right=left+1;
    HWND window=nullptr;
    BGFXAdapter adapter;
    ayt::shader::ShaderResourcePool pool;
    RenderResourceManager resources{adapter,pool};
    GBufferPass gbuffer;
    LightingPass lighting;
    DeferredDecalPass decal;
    FullscreenPassGeometry copyGeometry;
    ayt::shader::ShaderResource copyProgram;
    bgfx::TextureHandle copyColor=BGFX_INVALID_HANDLE,staging=BGFX_INVALID_HANDLE;
    bgfx::FrameBufferHandle copyTarget=BGFX_INVALID_HANDLE;
    // bgfx retains this address until the returned frame completes. Member
    // storage survives an early return and the explicit adapter.shutdown().
    std::array<PrecisionPixel,size_t(size)*size> readbackPixels{};
    bool readbackFailed=false;
    ~GBufferPrecisionFixture() {
        if(adapter.isInitialized()) {
            decal.destroyResources(adapter); // Release borrowed depth first.
            lighting.destroyResources(adapter);gbuffer.destroyResources(adapter);
            resources.shutdown();copyGeometry.destroy(adapter);
            if(bgfx::isValid(copyTarget))bgfx::destroy(copyTarget);
            if(bgfx::isValid(copyColor))bgfx::destroy(copyColor);
            if(bgfx::isValid(staging))bgfx::destroy(staging);
            pool.shutdown();adapter.shutdown();
        }
        if(window)DestroyWindow(window);
    }
    bool initialize(const char* backend) {
        window=CreateWindowExW(0,L"STATIC",L"GBuffer precision regression",WS_OVERLAPPED,
            0,0,64,64,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        if(!window)return false;
        BGFXInitParams init;init.nativeWindowHandle=window;init.width=init.height=64;
        init.vsync=false;init.msaa=0;
        init.backend=std::string(backend)=="d3d12"?Backend::Direct3D12:Backend::Direct3D11;
        if(!adapter.initialize(init))return false;
        const auto expected=std::string(backend)=="d3d12"
            ?bgfx::RendererType::Direct3D12:bgfx::RendererType::Direct3D11;
        if(bgfx::getRendererType()!=expected)return false;
        const auto required=BGFX_CAPS_TEXTURE_READ_BACK|BGFX_CAPS_TEXTURE_BLIT;
        if((bgfx::getCaps()->supported&required)!=required)return false;
        pool.setShadercExecutable(AY_SHADER_SHADERC_HINT);
        pool.setBgfxIncludeDirs({AY_SHADER_BGFX_COMMON_HINT,AY_SHADER_BGFX_SRC_HINT});
        pool.resolvePlatformFromRenderer();
        if(!copyGeometry.ensure(adapter))return false;
        copyProgram=pool.acquire(R"(
            material PrecisionCopy {
                texture2d sourceTexture
                vertex { in p:position;out uv:texcoord=p.xy*vec2(0.5)+vec2(0.5);return vec4(p.xy,0.0,1.0) }
                fragment { in uv:texcoord;return sample(sourceTexture,vec2(uv.x,1.0-uv.y)) }
            }
        )","gbuffer_precision_copy_v1");
        if(!copyProgram.isValid())return false;
        const uint64_t sampler=BGFX_SAMPLER_POINT|BGFX_SAMPLER_U_CLAMP|BGFX_SAMPLER_V_CLAMP;
        if(!adapter.supportsRenderTargetTexture2D(size,size,bgfx::TextureFormat::RGBA32F,sampler))return false;
        copyColor=adapter.createRenderTargetTexture2D(size,size,bgfx::TextureFormat::RGBA32F,sampler);
        staging=bgfx::createTexture2D(size,size,false,1,bgfx::TextureFormat::RGBA32F,
            BGFX_TEXTURE_READ_BACK|BGFX_TEXTURE_BLIT_DST);
        if(!bgfx::isValid(copyColor)||!bgfx::isValid(staging))return false;
        copyTarget=bgfx::createFrameBuffer(1,&copyColor,false);
        gbuffer.setGbufferSize(size,size);lighting.setOutputSize(size,size);
        return bgfx::isValid(copyTarget);
    }
    std::vector<PrecisionPixel> read(bgfx::TextureHandle source) {
        if(readbackFailed)return {}; // Never overwrite an outstanding read.
        CHECK(bgfx::isValid(source));if(!bgfx::isValid(source))return {};
        // Only the copy shader converts source format to float32. The sole blit
        // is RGBA32F -> RGBA32F, identical on the original and fixed renderer.
        configureFullscreenPassView(adapter,254,copyTarget,0,0,size,size);
        copyGeometry.bind(adapter);
        const auto b=copyProgram.getTextureBinding("sourceTexture");
        CHECK(b!=ayt::shader::InvalidBinding);if(b==ayt::shader::InvalidBinding)return {};
        copyProgram.setTexture(copyProgram.getTextureStage(b),b,toShaderTexture(source));
        adapter.setStateDepthTestAlways();copyProgram.submit({254,0});
        bgfx::blit(255,staging,0,0,copyColor);
        const auto ready=bgfx::readTexture(staging,readbackPixels.data());
        for(int frame=0;frame<120&&adapter.gpuFrameCounter()<ready;++frame)adapter.endFrame();
        const bool completed=adapter.gpuFrameCounter()>=ready;
        CHECK(completed);
        if(!completed){readbackFailed=true;return {};}
        for(const auto& pixel:readbackPixels)for(float component:pixel)CHECK(std::isfinite(component));
        return {readbackPixels.begin(),readbackPixels.end()};
    }
    MeshHandle receiverMesh() {
        // Authored dimensions/normals, independent of built-in primitive data.
        struct Vertex {float x,y,z,nx,ny,nz,u,v;};
        const Vertex vertices[]={{-1,-1,-1,0,0,-1,0,1},{1,-1,-1,0,0,-1,1,1},
            {1,1,-1,0,0,-1,1,0},{-1,1,-1,0,0,-1,0,0}};
        const uint16_t indices[]={0,2,1,0,3,2};
        return resources.createMesh(vertices,4,VertexLayoutDesc::position3Normal3TexCoord2(),indices,6);
    }
};

void checkAuthoredEmission(const std::vector<PrecisionPixel>& image,const char* stage) {
    CHECK(image.size()==size_t(GBufferPrecisionFixture::size)*GBufferPrecisionFixture::size);
    if(image.empty())return;
    constexpr PrecisionPixel authored{4,2,.25f,1};
    for(auto index:{GBufferPrecisionFixture::left,GBufferPrecisionFixture::right})
        for(int channel=0;channel<4;++channel) {
            CHECK(std::isfinite(image[index][channel]));
            CHECK_FLOAT_EQ(image[index][channel],authored[channel],.00001f);
        }
    // Corners lie outside the explicit receiver quad and must remain empty.
    for(int channel=0;channel<4;++channel)CHECK_FLOAT_EQ(image[0][channel],0,.00001f);
    const auto& value=image[GBufferPrecisionFixture::right];
    std::cerr<<"[GBuffer precision] "<<stage<<" emission="<<value[0]<<','<<value[1]<<','<<value[2]<<" coverage="<<value[3]<<'\n';
}

void checkWorldPlane(const std::vector<PrecisionPixel>& image,float translation,const char* stage) {
    CHECK(image.size()==size_t(GBufferPrecisionFixture::size)*GBufferPrecisionFixture::size);
    if(image.empty())return;
    // Independent ray/plane oracle: authored plane z=-1, eye z=-3, 60-degree
    // FOV, aspect 1. Adjacent center texels have local x=+-2*tan(30)/16.
    const double offset=2.0*std::tan(3.14159265358979323846/6.0)/GBufferPrecisionFixture::size;
    const float ulp=std::nextafter(translation,std::numeric_limits<float>::infinity())-translation;
    // Allow two float32 ULPs for vertex/interpolation arithmetic, with a 2e-5
    // floor near the origin. At 100000 this is .015625, far below .144338
    // adjacent-point separation and incapable of hiding half-float collapse.
    const double tolerance=std::max(2.e-5,double(ulp)*2.0);
    for(int side=0;side<2;++side) {
        const auto& value=image[side?GBufferPrecisionFixture::right:GBufferPrecisionFixture::left];
        const double expectedX=double(translation)+(side?offset:-offset);
        for(float component:value)CHECK(std::isfinite(component));
        CHECK(std::abs(double(value[0])-expectedX)<=tolerance);
        CHECK(std::abs(double(value[1])+offset)<=2.e-5);
        CHECK_FLOAT_EQ(value[2],-1,.00002f);
        CHECK_FLOAT_EQ(value[3],3,.00001f); // authored Unlit model1 + AO1
    }
    CHECK(image[GBufferPrecisionFixture::right][0]-image[GBufferPrecisionFixture::left][0]>.1f);
    for(float component:image[0])CHECK_FLOAT_EQ(component,0,.00001f);
    std::cerr<<"[GBuffer precision] "<<stage<<" origin="<<translation
        <<" left="<<image[GBufferPrecisionFixture::left][0]<<" right="<<image[GBufferPrecisionFixture::right][0]
        <<" float32Ulp="<<ulp<<" tolerance="<<tolerance<<'\n';
}
#endif

TEST_SUITE(AYRenderer_GBufferPrecisionGpu)
TEST_CASE(production_gbuffer_and_both_decal_targets_preserve_hdr_and_world_positions) {
#ifdef _WIN32
    const char* backend=std::getenv("AY_TAA_GPU_TEST");
    if(!backend||(std::string(backend)!="d3d11"&&std::string(backend)!="d3d12"))
        SKIP_TEST("Explicit isolated D3D11/12 required");
    GBufferPrecisionFixture f;
    const bool initialized=f.initialize(backend);CHECK(initialized);if(!initialized)return;
    FrameGraph graph(f.adapter);RenderResourceBlackboard blackboard;
    // Explicit input geometry keeps the oracle independent of built-in mesh
    // dimensions and guarantees a -Z normal for the visible receiver.
    const auto mesh=f.receiverMesh();
    const auto material=f.resources.createMaterialFromPhoskia(R"(
        material PrecisionReceiver {
            uniform vec4 emissive
            vertex {in p:position;return modelViewProjection*vec4(p,1.0)}
            fragment {return vec4(emissive.xyz,1.0)}
        }
    )");
    CHECK(mesh.isValid());CHECK(material.isValid());if(!mesh.isValid()||!material.isValid())return;
    f.resources.setMaterialVec3(material,"emissive",4,2,.25f);
    f.resources.setMaterialColor(material,"baseColor",0,0,0,1);
    CHECK(f.resources.setMaterialModel(material,MaterialModel::Unlit));
    for(int alphaMode:{0,1}) {
    f.resources.setMaterialSurfaceProperties(material,alphaMode,.5f,true);
    for(float translation:{0.f,12345.f,100000.f}) {
        FrameContext frame;frame.cameraPosition={translation,0,-3};
        frame.view=lh::lookAt(frame.cameraPosition,{translation,0,0},{0,1,0});
        frame.projection=lh::perspective(radians(60.f),1,.1f,20);
        frame.frustumCulling=false;frame.decalsEnabled=true;
        RenderScene scene;scene.add(mesh,material,Float4x4::translation({translation,0,0}));
        PassExecContext ctx{f.adapter,f.pool,scene,f.resources.meshes(),f.resources.textures(),
            f.resources.materials(),0,0,f.size,f.size,frame};
        ctx.gbufferPass=&f.gbuffer;ctx.resourceBlackboard=&blackboard;
        blackboard.beginFrame();CHECK(f.gbuffer.execute(ctx)==1);CHECK(f.gbuffer.producedThisFrame());
        BlackboardGBufferView base;CHECK(blackboard.resolveGBuffer(base));
        if(!blackboard.resolveGBuffer(base))return;
        const auto baseWorld=f.read(base.worldPosition),baseSurface=f.read(base.material);
        checkWorldPlane(baseWorld,translation,"base");checkAuthoredEmission(baseSurface,"base");
        if(baseWorld.empty()||baseSurface.empty())return;
        CHECK(f.lighting.execute(ctx)==1);
        const auto baseHdr=f.read(f.adapter.getFboAttachment(f.lighting.lightingOutputFbo(),0));
        CHECK(baseHdr.size()==size_t(f.size)*f.size);if(baseHdr.empty())return;
        for(auto index:{f.left,f.right}) {
            for(float component:baseHdr[index])CHECK(std::isfinite(component));
            CHECK_FLOAT_EQ(baseHdr[index][0],4,.00001f);CHECK_FLOAT_EQ(baseHdr[index][1],2,.00001f);
            CHECK_FLOAT_EQ(baseHdr[index][2],.25f,.00001f);CHECK_FLOAT_EQ(baseHdr[index][3],1,.00001f);
        }
        CHECK(f.decal.prepare(f.adapter,f.size,f.size,base.depth,base.generation));
        CHECK(bgfx::isValid(f.decal.output(1)));CHECK(bgfx::isValid(f.decal.output(2)));
        CHECK(f.decal.output(1).idx!=f.decal.output(2).idx);
        for(size_t count:{size_t(1),size_t(2)}) {
            std::vector<DeferredDecal> decals(count);
            for(size_t i=0;i<count;++i) {
                auto& decal=decals[i];decal.localToWorld=Float4x4::identity();
                decal.localToWorld(0,0)=-1;decal.localToWorld(2,2)=-1;
                decal.localToWorld(0,3)=translation;decal.localToWorld(2,3)=-1;
                decal.color=i?FVector3{.75f,.25f,.125f}:FVector3{.25f,.5f,.75f};
                decal.opacity=.5f;decal.minFacing=.1f;
                CHECK(validDeferredDecalTransform(decal.localToWorld));
            }
            // Both passes start from the untouched production GBuffer; count2
            // executes target0 then target1, covering the complete copy chain.
            blackboard.beginFrame();blackboard.publishGBuffer(base.framebuffer,base.albedo,base.normal,
                base.worldPosition,base.material,base.depth,f.size,f.size,base.generation,true);
            PostProcessGraphPlanInput plan;plan.width=plan.height=f.size;plan.sceneColor=base.framebuffer;
            plan.baseGBuffer=base.framebuffer;plan.gbuffer=f.decal.output(count);plan.decals=true;
            CHECK(buildPostProcessGraphPlan(graph,plan).compileSucceeded);
            CHECK(graph.shouldExecute(RenderPassSlot::DeferredDecal));
            ctx.frameGraph=&graph;ctx.decals=&decals;
            CHECK(f.decal.execute(ctx)==count);
            BlackboardGBufferView output;CHECK(blackboard.resolveGBuffer(output));
            if(!blackboard.resolveGBuffer(output))return;
            CHECK(output.framebuffer.idx==f.decal.output(count).idx);
            const auto world=f.read(output.worldPosition),surface=f.read(output.material),albedo=f.read(output.albedo);
            checkWorldPlane(world,translation,count==1?"decal0":"decal1");
            checkAuthoredEmission(surface,count==1?"decal0":"decal1");
            if(world.empty()||surface.empty()||albedo.empty())return;
            for(auto index:{f.left,f.right}) {
                for(int channel=0;channel<4;++channel) {
                    CHECK_FLOAT_EQ(world[index][channel],baseWorld[index][channel],0);
                    CHECK_FLOAT_EQ(surface[index][channel],baseSurface[index][channel],0);
                }
                // Proves that projection ran on the large-coordinate receiver,
                // rather than passing because every decal was rejected.
                CHECK(albedo[index][0]>(count==1?.1f:.3f));
            }
            CHECK(f.lighting.execute(ctx)==1);
            const auto hdr=f.read(f.adapter.getFboAttachment(f.lighting.lightingOutputFbo(),0));
            CHECK(hdr.size()==size_t(f.size)*f.size);if(hdr.empty())return;
            constexpr float emission[3]={4,2,.25f};
            for(auto index:{f.left,f.right}) {
                for(float component:hdr[index])CHECK(std::isfinite(component));
                for(int channel=0;channel<3;++channel)
                    CHECK_FLOAT_EQ(hdr[index][channel],emission[channel]+albedo[index][channel],.0021f);
                CHECK_FLOAT_EQ(hdr[index][3],1,.00001f);
            }
            std::cerr<<"[GBuffer precision] backend="<<backend<<" cutout="<<alphaMode
                <<" origin="<<translation<<" decals="<<count<<" red="<<hdr[f.right][0]<<'\n';
        }
    }
    }
#else
    SKIP_TEST("Windows real-device test");
#endif
}

TEST_CASE(gbuffer_direct_map_names_match_texture_aliases_and_keep_albedo_fallback) {
#ifdef _WIN32
    const char* backend=std::getenv("AY_TAA_GPU_TEST");
    if(!backend||(std::string(backend)!="d3d11"&&std::string(backend)!="d3d12"))
        SKIP_TEST("Explicit isolated D3D11/12 required");
    GBufferPrecisionFixture f;
    const bool initialized=f.initialize(backend);CHECK(initialized);if(!initialized)return;
    const auto mesh=f.receiverMesh();CHECK(mesh.isValid());if(!mesh.isValid())return;
    // Host material declares/references every spelling so setMaterialTexture
    // uses the public manager path. Only GBufferFill produces the measured MRT.
    const char* source=R"(
        material GBufferAliasReceiver {
            texture2d albedoMap
            texture2d opacityMap
            texture2d opacityTexture
            texture2d metallicMap
            texture2d metallicTexture
            texture2d aoMap
            texture2d aoTexture
            uniform vec4 opacitySource
            uniform vec4 metallic
            uniform vec4 ao
            vertex {in p:position;return modelViewProjection*vec4(p,1.0)}
            fragment {
                let uv=vec2(0.5)
                return sample(albedoMap,uv)
                    +(sample(opacityMap,uv)+sample(opacityTexture,uv))*opacitySource
                    +(sample(metallicMap,uv)+sample(metallicTexture,uv))*metallic
                    +(sample(aoMap,uv)+sample(aoTexture,uv))*ao
            }
        }
    )";
    const uint8_t whiteBytes[]={255,255,255,255};
    const uint8_t poisonBytes[]={255,0,255,255};
    const uint8_t opacityBytes[]={0,0,0,255,255,255,255,255};
    const uint8_t metallicBytes[]={64,17,219,255};
    const uint8_t aoBytes[]={192,231,37,255};
    const auto white=f.resources.createTextureFromRgba8(1,1,whiteBytes,"alias-white");
    const auto poison=f.resources.createTextureFromRgba8(1,1,poisonBytes,"alias-poison");
    const auto opacity=f.resources.createTextureFromRgba8(2,1,opacityBytes,"alias-opacity");
    const auto metallic=f.resources.createTextureFromRgba8(1,1,metallicBytes,"alias-metallic");
    const auto ao=f.resources.createTextureFromRgba8(1,1,aoBytes,"alias-ao");
    for(auto t:{white,poison,opacity,metallic,ao})CHECK(t.isValid());
    if(!white.isValid()||!poison.isValid()||!opacity.isValid()||!metallic.isValid()||!ao.isValid())return;
    const uint32_t sampler=uint32_t(BGFX_SAMPLER_POINT|BGFX_SAMPLER_U_CLAMP|BGFX_SAMPLER_V_CLAMP);
    const auto makeMaterial=[&](const char* name,bool cutout,bool bindAlbedo) {
        const auto material=f.resources.createMaterialFromPhoskia(source,name);
        CHECK(material.isValid());if(!material.isValid())return material;
        f.resources.setMaterialSurfaceProperties(material,cutout?1:0,.5f,true);
        f.resources.setMaterialColor(material,"baseColor",1,1,1,1);
        f.resources.setMaterialFloat(material,"opacitySource",1);
        f.resources.setMaterialFloat(material,"metallic",1);
        f.resources.setMaterialFloat(material,"ao",1);
        CHECK(f.resources.setMaterialModel(material,MaterialModel::StandardLit));
        if(bindAlbedo)f.resources.setMaterialTexture(material,"albedoMap",white,sampler);
        return material;
    };
    FrameContext frame;frame.cameraPosition={0,0,-3};
    frame.view=lh::lookAt(frame.cameraPosition,{0,0,0},{0,1,0});
    frame.projection=lh::perspective(radians(60.f),1,.1f,20);frame.frustumCulling=false;
    struct Result {std::vector<PrecisionPixel> albedo,world,surface;};
    const auto render=[&](MaterialHandle material,bool read=true) {
        RenderScene scene;scene.add(mesh,material);
        PassExecContext ctx{f.adapter,f.pool,scene,f.resources.meshes(),f.resources.textures(),
            f.resources.materials(),0,0,f.size,f.size,frame};
        CHECK(f.gbuffer.execute(ctx)==1);CHECK(f.gbuffer.producedThisFrame());
        if(!read){f.adapter.endFrame();return Result{};}
        return Result{f.read(f.gbuffer.gbufferAlbedoRt()),f.read(f.gbuffer.gbufferWorldPositionRt()),
            f.read(f.gbuffer.gbufferMaterialRt())};
    };
    std::array<Result,2> maskResults,numericResults;
    for(int direct=0;direct<2;++direct) {
        const auto mask=makeMaterial(direct?"direct-opacity-map":"alias-opacity-texture",true,true);
        if(!mask.isValid())return;
        f.resources.setMaterialTexture(mask,direct?"opacityMap":"opacityTexture",opacity,sampler);
        maskResults[direct]=render(mask);
        const auto& image=maskResults[direct];if(image.surface.empty()||image.world.empty())return;
        // Input red is 0 on the left and 1 on the right; cutoff=.5 and source=R.
        CHECK_FLOAT_EQ(image.surface[f.left][3],0,0);CHECK_FLOAT_EQ(image.surface[f.right][3],1,0);
        for(float component:image.world[f.left])CHECK_FLOAT_EQ(component,0,0);
        CHECK_FLOAT_EQ(image.world[f.right][2],-1,.00002f);
        std::cerr<<"[GBuffer aliases] "<<backend<<" direct="<<direct<<" coverage="
            <<image.surface[f.left][3]<<','<<image.surface[f.right][3]<<'\n';
        const auto numeric=makeMaterial(direct?"direct-surface-maps":"alias-surface-textures",false,true);
        if(!numeric.isValid())return;
        f.resources.setMaterialTexture(numeric,direct?"metallicMap":"metallicTexture",metallic,sampler);
        f.resources.setMaterialTexture(numeric,direct?"aoMap":"aoTexture",ao,sampler);
        numericResults[direct]=render(numeric);
        const auto& values=numericResults[direct];if(values.albedo.empty()||values.world.empty())return;
        for(auto index:{f.left,f.right}) {
            CHECK_FLOAT_EQ(values.albedo[index][3],64.f/255,.00001f);
            // .0003 permits the original RT2 binary16 rounding, independently
            // of the separate #627 format regression, while rejecting white1.
            CHECK_FLOAT_EQ(values.world[index][3],192.f/255,.0003f);
            for(int channel=0;channel<3;++channel)CHECK_FLOAT_EQ(values.albedo[index][channel],1,.00001f);
        }
        std::cerr<<"[GBuffer aliases] "<<backend<<" direct="<<direct<<" metallic="
            <<values.albedo[f.right][3]<<" ao="<<values.world[f.right][3]<<'\n';
    }
    // Both name routes must produce identical images, not just a lucky center.
    for(size_t i=0;i<maskResults[0].surface.size();++i)
        CHECK_FLOAT_EQ(maskResults[0].surface[i][3],maskResults[1].surface[i][3],0);
    for(size_t i=0;i<numericResults[0].albedo.size();++i) {
        CHECK_FLOAT_EQ(numericResults[0].albedo[i][3],numericResults[1].albedo[i][3],0);
        CHECK_FLOAT_EQ(numericResults[0].world[i][3],numericResults[1].world[i][3],0);
    }
    // A non-albedo direct binding must not suppress the white albedo fallback.
    // Prime the same GBuffer program with a visible magenta input, then omit
    // albedo from the next material to expose accidental reuse/default absence.
    const auto prime=makeMaterial("alias-albedo-prime",false,false);
    const auto fallback=makeMaterial("direct-map-white-albedo-fallback",false,false);
    if(!prime.isValid()||!fallback.isValid())return;
    f.resources.setMaterialTexture(prime,"albedoMap",poison,sampler);render(prime,false);
    f.resources.setMaterialTexture(fallback,"metallicMap",metallic,sampler);
    f.resources.setMaterialTexture(fallback,"aoMap",ao,sampler);
    const auto values=render(fallback);if(values.albedo.empty()||values.world.empty())return;
    for(auto index:{f.left,f.right}) {
        for(int channel=0;channel<3;++channel)CHECK_FLOAT_EQ(values.albedo[index][channel],1,.00001f);
        CHECK_FLOAT_EQ(values.albedo[index][3],64.f/255,.00001f);
        CHECK_FLOAT_EQ(values.world[index][3],192.f/255,.0003f);
    }
#else
    SKIP_TEST("Windows real-device test");
#endif
}
TEST_SUITE_END
} // namespace
