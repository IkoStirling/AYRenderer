#if defined(_WIN32) && !defined(NOMINMAX)
#define NOMINMAX
#endif
#include "detail/TextureImageLoader.h"
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <AYRenderer.h>
#include <AYRenderer/EmissivePointCloud.h>
#include <AYRenderer/FixtureEmitters.h>
#include <AYRenderer/FixtureHousings.h>
#include <AYRenderer/PbrShaderSources.h>
#include <AYRenderer/TilemapShaderSources.h>
#include <numeric>
#include <algorithm>
#include <AYRenderer/UIRenderBackend.h>
#include <AYTest.h>
#include "detail/BGFXAdapter.h"
#include "detail/CameraViewsTestAccess.h"
#include "detail/RenderViewOrder.h"
#include <memory>
#include <stdexcept>
#include <array>
#include <cstdlib>
#include <iostream>
#include <string>
#ifdef _WIN32
#include <windows.h>
#endif

namespace {
TEST_SUITE(CameraViewsGpu)
TEST_CASE(independent_camera_layers_outputs_and_resize_are_verified_by_gpu_readback) {
#ifdef _WIN32
    const char* backend=std::getenv("AY_TAA_GPU_TEST");
    if(!backend || !backend[0]) {
        if(!std::getenv("AY_CAMERA_GPU_TEST")) SKIP_TEST("Requires isolated D3D11/12 device");
        backend="d3d11"; // Preserve the original explicit opt-in.
    }
    const bool d3d12=std::string(backend)=="d3d12";
    if(!d3d12 && std::string(backend)!="d3d11") SKIP_TEST("Choose d3d11 or d3d12 explicitly");
    HWND window=CreateWindowExW(0,L"STATIC",L"Camera view acceptance",WS_OVERLAPPED,
        0,0,128,128,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    CHECK(window!=nullptr); if(!window) return;
    ayt::render::Renderer renderer;
    ayt::render::InitDesc desc; desc.windowHandle=window;
    desc.backend=d3d12?ayt::render::Backend::Direct3D12:ayt::render::Backend::Direct3D11;
    desc.width=128; desc.height=128; desc.vsync=false; desc.msaa=0;
    CHECK(renderer.initialize(desc));
    if (!renderer.isInitialized()) { DestroyWindow(window); return; }
    std::cerr<<"[CameraViewsGpu] backend="<<bgfx::getRendererName(bgfx::getRendererType())<<'\n';
    auto* adapter=ayt::render::detail::CameraViewsTestAccess::adapter(renderer);
    const uint64_t required=BGFX_CAPS_TEXTURE_READ_BACK | BGFX_CAPS_TEXTURE_BLIT;
    CHECK((bgfx::getCaps()->supported & required)==required);
    const char* source=R"(material CameraAcceptance {
        property baseColor = vec4(1.0, 0.0, 0.0, 1.0)
        vertex {
            in pos : position
            return modelViewProjection * vec4(pos, 1.0)
        }
        fragment { return baseColor }
    })";
    auto red=renderer.createMaterialFromPhoskia(source,"camera_gpu_red");
    auto green=renderer.createMaterialFromPhoskia(source,"camera_gpu_green");
    CHECK(red.isValid()); CHECK(green.isValid());
    renderer.setMaterialColor(red,"baseColor",1,0,0,1); renderer.setMaterialColor(green,"baseColor",0,1,0,1);
    auto mesh=renderer.createUnitCube(); CHECK(mesh.isValid());
    ayt::render::RenderScene scene;
    ayt::render::DrawItem draw; draw.mesh=mesh; draw.material=red; draw.cameraLayerMask=1; scene.add(draw);
    draw.material=green; draw.cameraLayerMask=2; scene.add(draw);
    auto a=renderer.createCameraOutput(32,32), b=renderer.createCameraOutput(32,32);
    CHECK(a.id && b.id);
    ayt::render::UIRenderBackend ui; CHECK(ui.initialize(renderer)); ui.setFramebufferSize(128,128);
    ayt::ui::IRenderBackend::LayerDesc layerDesc;
    layerDesc.logicalBounds=ayt::math::FRectangle(0,0,8,8);
    std::vector<ayt::ui::IRenderBackend::LayerHandle> layers;
    for(int index=0; index<40; ++index) {
        auto layer=ui.createLayer(layerDesc); CHECK(layer.isValid()); layers.push_back(layer);
    }
    auto readback=bgfx::createTexture2D(32,32,false,1,bgfx::TextureFormat::RGBA8,
        BGFX_TEXTURE_READ_BACK | BGFX_TEXTURE_BLIT_DST);
    CHECK(bgfx::isValid(readback));
    std::array<ayt::render::CameraRenderView,2> views;
    views[0].scene=&scene; views[0].position={0,0,-3};
    views[0].view=ayt::math::lh::lookAt({0,0,-3},{0,0,0},{0,1,0});
    views[0].projection=ayt::math::lh::perspective(ayt::math::radians(50.f),1,.1f,100);
    views[0].width=32; views[0].height=32; views[0].layerMask=1; views[0].output=a;
    views[1]=views[0]; views[1].id=1; views[1].layerMask=2; views[1].output=b;
    views[1].position={3,0,-3};
    views[1].view=ayt::math::lh::lookAt(views[1].position,{0,0,0},{0,1,0});
    views[1].projection=ayt::math::lh::ortho(-2,2,-2,2,.1f,100);
    for (int step=0; step<3; ++step) {
        renderer.beginFrame(); ui.beginFrame();
        for(auto layer:layers) {
            ayt::ui::IRenderBackend::LayerPaint paint; paint.fullRedraw=true;
            CHECK(ui.beginLayerPaint(layer,paint));
            ui.drawRect(layerDesc.logicalBounds,{0,0,1,1}); ui.endLayerPaint(layer);
        }
        ui.endFrame(); CHECK(renderer.renderViews(views)); renderer.endFrame();
    }
    auto checkOutput=[&](ayt::render::CameraOutputHandle output,bool isRed) {
        const auto fbo=bgfx::FrameBufferHandle{ayt::render::detail::CameraViewsTestAccess::framebuffer(renderer,output)};
        const auto color=adapter->getFboAttachment(fbo,0);
        bgfx::blit(112,readback,0,0,color);
        std::array<uint8_t,32*32*4> pixels{};
        const auto ready=bgfx::readTexture(readback,pixels.data());
        for(int frame=0; frame<120 && adapter->gpuFrameCounter()<ready; ++frame) renderer.endFrame();
        CHECK(adapter->gpuFrameCounter()>=ready);
        const size_t center=(16*32+16)*4;
        std::cerr << "[Camera GPU] red=" << isRed << " center=" << int(pixels[center]) << ',' << int(pixels[center+1]) << ',' << int(pixels[center+2]) << '\n';
        CHECK(pixels[center+(isRed?0:1)]>240); CHECK(pixels[center+(isRed?1:0)]<10); CHECK(pixels[center+2]<10);
    };
    checkOutput(a,true); checkOutput(b,false);
    renderer.resize(256,128);
    renderer.beginFrame(); CHECK(renderer.renderViews(views)); renderer.endFrame();
    checkOutput(a,true); checkOutput(b,false);
    renderer.destroyCameraOutput(a); CHECK_FALSE(renderer.cameraOutputTexture(a).isValid());
    renderer.destroyCameraOutput(b); bgfx::destroy(readback);
    for(auto layer:layers) ui.releaseLayer(layer);
    ui.shutdown();
    renderer.destroyMesh(mesh); renderer.destroyMaterial(red); renderer.destroyMaterial(green);
    renderer.shutdown(); DestroyWindow(window);
#else
    SKIP_TEST("Windows D3D11 device required");
#endif
}
TEST_CASE(transparent_sprite_output_preserves_alpha_on_gpu) {
#ifdef _WIN32
    const char* backend=std::getenv("AY_TAA_GPU_TEST");
    if(!backend || !backend[0]) SKIP_TEST("Requires isolated D3D11/12 device");
    const bool d3d12=std::string(backend)=="d3d12";
    if(!d3d12 && std::string(backend)!="d3d11") SKIP_TEST("Choose d3d11 or d3d12 explicitly");
    HWND window=CreateWindowExW(0,L"STATIC",L"Transparent 2D acceptance",WS_OVERLAPPED,
        0,0,64,64,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    CHECK(window!=nullptr); if(!window) return;
    ayt::render::Renderer renderer;
    ayt::render::InitDesc desc; desc.windowHandle=window;
    desc.backend=d3d12?ayt::render::Backend::Direct3D12:ayt::render::Backend::Direct3D11;
    desc.width=64; desc.height=64; desc.vsync=false; desc.msaa=0;
    CHECK(renderer.initialize(desc));
    if(!renderer.isInitialized()) { DestroyWindow(window); return; }
    const uint64_t required=BGFX_CAPS_TEXTURE_READ_BACK | BGFX_CAPS_TEXTURE_BLIT;
    CHECK((bgfx::getCaps()->supported & required)==required);
    const std::array<uint8_t,4> texel{255,0,0,255};
    auto texture=renderer.createTextureFromRgba8(1,1,texel.data());
    auto material=renderer.createMaterialFromPhoskia(
        ayt::render::kTilemapPhoskiaSource,"transparent_sprite_gpu");
    auto mesh=renderer.createUnitQuad();
    CHECK(texture.isValid()); CHECK(material.isValid()); CHECK(mesh.isValid());
    renderer.setMaterialTexture(material,"albedoMap",texture);
    ayt::render::DrawPayload2D payload;
    payload.tintRGBA.w=0.5f;
    ayt::render::DrawItem draw; draw.mesh=mesh; draw.material=material;
    draw.payload=&payload;
    ayt::render::RenderScene scene; scene.add(draw);
    auto output=renderer.createCameraOutput(32,32);
    CHECK(output.id!=0);
    ayt::render::CameraRenderView view;
    view.id=15; view.scene=&scene; view.output=output;
    view.width=32; view.height=32; view.clearRgba=0;
    view.transparent2DOutput=true; view.position={0,0,-2};
    view.view=ayt::math::lh::lookAt({0,0,-2},{0,0,0},{0,1,0});
    view.projection=ayt::math::lh::ortho(-1,1,-1,1,.1f,10);
    CHECK(renderer.requestCameraOutputReadback(output).id==0);
    for(int frame=0;frame<2;++frame) {
        renderer.beginFrame(); CHECK(renderer.renderViews(std::array{view})); renderer.endFrame();
    }
    renderer.beginFrame(); CHECK(renderer.renderViews(std::array{view}));
    const auto ticket=renderer.requestCameraOutputReadback(output);
    CHECK(ticket.id!=0);
    const auto discardedA=renderer.requestCameraOutputReadback(output);
    const auto discardedB=renderer.requestCameraOutputReadback(output);
    CHECK(discardedA.id!=0); CHECK(discardedB.id!=0);
    CHECK(renderer.requestCameraOutputReadback(output).id==0);
    renderer.discardCameraOutputReadback(discardedA);
    renderer.discardCameraOutputReadback(discardedB);
    ayt::render::CameraReadbackFrame frame;
    frame.width=77;
    CHECK(renderer.pollCameraOutputReadback(discardedA,frame)==
          ayt::render::CameraReadbackStatus::Invalid);
    CHECK(renderer.pollCameraOutputReadback(ticket,frame)==
          ayt::render::CameraReadbackStatus::Pending);
    CHECK(frame.width==77);
    renderer.endFrame();
    auto state=ayt::render::CameraReadbackStatus::Pending;
    for(int step=0;step<120 && state==ayt::render::CameraReadbackStatus::Pending;++step) {
        state=renderer.pollCameraOutputReadback(ticket,frame);
        if(state==ayt::render::CameraReadbackStatus::Pending) {
            renderer.beginFrame(); renderer.endFrame();
        }
    }
    CHECK(state==ayt::render::CameraReadbackStatus::Ready);
    CHECK(frame.width==32); CHECK(frame.height==32);
    CHECK(frame.pixels.size()==32*32*4);
    const auto& pixels=frame.pixels;
    const auto center=(16*32+16)*4;
    const auto corner=(1*32+1)*4;
    CHECK(pixels[corner+3]<5);
    CHECK(pixels[center]>110 && pixels[center]<145);
    CHECK(pixels[center+1]<5 && pixels[center+2]<5);
    CHECK(pixels[center+3]>110 && pixels[center+3]<145);
    CHECK(renderer.pollCameraOutputReadback(ticket,frame)==
          ayt::render::CameraReadbackStatus::Invalid);
    renderer.destroyCameraOutput(output);
    renderer.destroyMesh(mesh);
    renderer.destroyMaterial(material);
    renderer.destroyTexture(texture);
    renderer.shutdown(); DestroyWindow(window);
#else
    SKIP_TEST("Windows D3D11/12 device required");
#endif
}
TEST_CASE(portal_surface_samples_preceding_region_view_on_device) {
#ifdef _WIN32
    if (!std::getenv("AY_CAMERA_GPU_TEST")) SKIP_TEST("Requires isolated D3D11 device");
    HWND window=CreateWindowExW(0,L"STATIC",L"Portal view acceptance",WS_OVERLAPPED,
        0,0,64,64,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    CHECK(window!=nullptr); if(!window) return;
    ayt::render::Renderer renderer;
    ayt::render::InitDesc desc; desc.windowHandle=window;
    desc.backend=ayt::render::Backend::Direct3D11;
    desc.width=64; desc.height=64; desc.vsync=false; desc.msaa=0;
    CHECK(renderer.initialize(desc));
    if(!renderer.isInitialized()) { DestroyWindow(window); return; }
    auto* adapter=ayt::render::detail::CameraViewsTestAccess::adapter(renderer);
    auto child=renderer.createCameraOutput(64,64);
    auto parent=renderer.createCameraOutput(64,64);
    auto portalMaterial=renderer.createPortalSurfaceMaterial(child);
    const char* solid=R"(material PortalGpuGreen {
        vertex { in pos : position return modelViewProjection * vec4(pos, 1.0) }
        fragment { return vec4(0.0, 1.0, 0.0, 1.0) }
    })";
    auto green=renderer.createMaterialFromPhoskia(solid,"portal_gpu_green");
    auto cube=renderer.createUnitCube(), quad=renderer.createUnitQuad();
    CHECK(child.id && parent.id && portalMaterial.isValid() && green.isValid());
    CHECK(cube.isValid() && quad.isValid());
    ayt::render::RenderScene scene;
    ayt::render::DrawItem item;
    item.mesh=cube; item.material=green; item.spaceRegionId=2;
    item.world=ayt::math::Float4x4::translation({0,0,1}); scene.add(item);
    item={}; item.mesh=quad; item.material=portalMaterial;
    item.spaceRegionId=1; item.shadowFlags=ayt::render::ShadowFlags::None;
    item.world=ayt::math::Float4x4::scaling({2,2,1}); scene.add(item);
    std::array<ayt::render::CameraRenderView,2> views;
    views[0].scene=&scene; views[0].id=1; views[0].spaceRegionId=2;
    views[0].position={0,0,-2};
    views[0].view=ayt::math::lh::lookAt({0,0,-2},{0,0,0},{0,1,0});
    views[0].projection=ayt::math::lh::perspective(ayt::math::radians(50.f),1,.1f,100);
    views[0].output=child; views[0].width=64; views[0].height=64;
    views[1]=views[0]; views[1].id=2; views[1].spaceRegionId=1;
    views[1].position={0,0,2};
    views[1].view=ayt::math::lh::lookAt({0,0,2},{0,0,0},{0,1,0});
    views[1].output=parent;
    for(int i=0;i<3;++i) { renderer.beginFrame(); CHECK(renderer.renderViews(views)); renderer.endFrame(); }
    const auto fbo=bgfx::FrameBufferHandle{ayt::render::detail::CameraViewsTestAccess::framebuffer(renderer,parent)};
    auto readback=bgfx::createTexture2D(64,64,false,1,bgfx::TextureFormat::RGBA8,
        BGFX_TEXTURE_READ_BACK | BGFX_TEXTURE_BLIT_DST);
    CHECK(bgfx::isValid(readback));
    bgfx::blit(112,readback,0,0,adapter->getFboAttachment(fbo,0));
    std::array<uint8_t,64*64*4> pixels{};
    const auto ready=bgfx::readTexture(readback,pixels.data());
    for(int frame=0;frame<120 && adapter->gpuFrameCounter()<ready;++frame) renderer.endFrame();
    CHECK(adapter->gpuFrameCounter()>=ready);
    const size_t center=(32*64+32)*4;
    CHECK(pixels[center+1]>200); CHECK(pixels[center]<30); CHECK(pixels[center+2]<30);
    bgfx::destroy(readback);
    renderer.destroyMesh(cube); renderer.destroyMesh(quad);
    renderer.destroyMaterial(green); renderer.destroyMaterial(portalMaterial);
    renderer.destroyCameraOutput(parent); renderer.destroyCameraOutput(child);
    renderer.shutdown(); DestroyWindow(window);
#else
    SKIP_TEST("Windows D3D11 device required");
#endif
}
TEST_SUITE_END

TEST_SUITE(EmissivePointsGpu)
TEST_CASE(compute_compaction_matches_pixels_and_counts_across_tiles_budgets_and_zero_frames) {
#ifdef _WIN32
    const auto* backend=std::getenv("AY_POINT_GPU_TEST");if(!backend||!*backend)SKIP_TEST("Requires isolated Windows D3D11/D3D12 device");
    HWND window=CreateWindowExW(0,L"STATIC",L"Point compaction regression",WS_OVERLAPPED,0,0,64,64,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    CHECK(window!=nullptr);if(!window)return;
    ayt::render::Renderer renderer;ayt::render::InitDesc desc;desc.windowHandle=window;
    desc.backend=std::string(backend)=="d3d12"?ayt::render::Backend::Direct3D12:ayt::render::Backend::Direct3D11;
    desc.width=desc.height=64;desc.vsync=false;desc.msaa=0;CHECK(renderer.initialize(desc));
    if(!renderer.isInitialized()){DestroyWindow(window);return;}
    auto* adapter=ayt::render::detail::CameraViewsTestAccess::adapter(renderer);auto output=renderer.createCameraOutput(64,64);CHECK(output.id!=0);
    auto readback=bgfx::createTexture2D(64,64,false,1,bgfx::TextureFormat::RGBA8,BGFX_TEXTURE_READ_BACK|BGFX_TEXTURE_BLIT_DST);CHECK(bgfx::isValid(readback));
    const ayt::math::FVector3 eye{3,2,-3};const auto view=ayt::math::lh::lookAt(eye,{0,0,0},{0,1,0});
    const auto projection=ayt::math::lh::perspective(ayt::math::radians(50.f),1,.1f,100);
    ayt::render::EmissivePoint point;point.id=7;point.color={.2f,.6f,1};point.intensity=1.3f;point.radius=.4f;
    std::vector<ayt::render::EmissivePoint> points{point};ayt::render::EmissivePointCloud cloud;
    const auto sample=[&](bool gpu,uint32_t budget,uint32_t expected){
        ayt::render::RenderScene scene;std::string error;ayt::render::EmissivePointSettings settings;
        settings.preferGpuCulling=gpu;settings.gpuDiagnostics=gpu;settings.maxPoints=budget;
        CHECK(cloud.append(renderer,scene,points,view,projection,64,64,settings,&error));CHECK(error.empty());
        const bool active=gpu&&points.size()<=budget;const auto wantedSerial=cloud.stats().gpuSubmittedSerial;
        CHECK(cloud.stats().gpuCulling==active);CHECK(cloud.stats().countsExact==!active);
        if(gpu&&!active)CHECK(cloud.stats().gpuFallback==ayt::render::EmissivePointGpuFallback::VisibleBudget);
        if(!active)CHECK(cloud.stats().visible==expected);
        ayt::render::CameraRenderView camera;camera.scene=&scene;camera.position=eye;camera.view=view;camera.projection=projection;camera.width=camera.height=64;camera.output=output;camera.clearRgba=0x000000ff;
        const std::array views{camera};for(int frame=0;frame<3;++frame){renderer.beginFrame();CHECK(renderer.renderViews(views));renderer.endFrame();}
        const auto fbo=bgfx::FrameBufferHandle{ayt::render::detail::CameraViewsTestAccess::framebuffer(renderer,output)};
        bgfx::blit(112,readback,0,0,adapter->getFboAttachment(fbo,0));renderer.endFrame();std::array<uint8_t,64*64*4> pixels{};
        const auto ready=bgfx::readTexture(readback,pixels.data());for(int frame=0;frame<120&&adapter->gpuFrameCounter()<=ready;++frame)renderer.endFrame();CHECK(adapter->gpuFrameCounter()>ready);
        if(active){bool observed=false;
            for(int attempt=0;attempt<24;++attempt){renderer.endFrame();ayt::render::RenderScene probe;CHECK(cloud.append(renderer,probe,points,view,projection,64,64,settings,&error));
                const auto stats=cloud.stats();
                if(stats.gpuSampleValid&&stats.gpuSampleSerial>=wantedSerial){CHECK(stats.gpuSampleSource==points.size());CHECK(stats.gpuSampleVisible==expected);
                    CHECK(stats.gpuSampleSerial<stats.gpuSubmittedSerial);CHECK(stats.visible==0);CHECK(!stats.countsExact);observed=true;break;}}
            CHECK(observed);}
        return pixels;
    };
    const auto compare=[](const auto& cpu,const auto& gpu){unsigned maximum=0;uint64_t sum=0;
        for(size_t i=0;i<cpu.size();++i){const auto difference=unsigned(std::abs(int(cpu[i])-int(gpu[i])));maximum=std::max(maximum,difference);sum+=difference;}
        std::cerr<<"[Point compaction] maximum="<<maximum<<" mean="<<double(sum)/cpu.size()<<'\n';CHECK(maximum<=3);CHECK(double(sum)/cpu.size()<.1);};
    const auto cpu=sample(false,65536,1),gpu=sample(true,65536,1),cpuAgain=sample(false,65536,1);compare(cpu,gpu);compare(cpu,cpuAgain);
    CHECK(cpu[(32*64+32)*4+2]>20);CHECK(gpu[(32*64+32)*4+2]>20);
    points[0].radius=.001f;points[0].intensity=1000;
    const auto tinyCpu=sample(false,65536,1),tinyGpu=sample(true,65536,1);compare(tinyCpu,tinyGpu);
    // Exercise the last compacted output slot, not only the last source slot.
    points.assign(65536,point);for(uint32_t i=0;i<points.size();++i){points[i].id=i;points[i].color={0,0,0};points[i].radius=.001f;}
    points.back()=point;points.back().id=65535;
    const auto denseGpu=sample(true,65536,65536),denseCpu=sample(false,65536,65536);compare(denseCpu,denseGpu);
    CHECK(denseGpu[(32*64+32)*4+2]>20);
    points.assign(65536,point);for(uint32_t i=0;i<points.size();++i){points[i].id=i;points[i].position={1000,0,1000};}points.back().position={0,0,0};
    const auto maximumGpu=sample(true,65536,1),maximumCpu=sample(false,65536,1);compare(maximumCpu,maximumGpu);
    points.resize(257);points[0].position={0,0,0};points[0].intensity=0;points[1].position=eye*2.f;points.back().position={0,0,0};
    const auto partialGpu=sample(true,65536,1),partialCpu=sample(false,65536,1);compare(partialCpu,partialGpu);
    for(auto& p:points)p.intensity=0;const auto dark=sample(true,65536,0);bool black=true;for(size_t i=0;i<dark.size();i+=4)black&=dark[i]==0&&dark[i+1]==0&&dark[i+2]==0;CHECK(black);
    points.back().intensity=1.3f;points[2].position={-.2f,0,0};points[2].intensity=1.3f;points[3].position={.2f,0,0};points[3].intensity=1.3f;
    const auto boundedGpu=sample(true,2,2),boundedCpu=sample(false,2,2);compare(boundedCpu,boundedGpu);CHECK(boundedCpu[(32*64+32)*4+2]>20);sample(true,0,0);
    // Drop a cloud with an already queued CPU read while the device continues.
    {ayt::render::EmissivePointCloud temporary;ayt::render::RenderScene scene;ayt::render::EmissivePointSettings settings;settings.preferGpuCulling=true;settings.gpuDiagnostics=true;
     std::vector<ayt::render::EmissivePoint> one{point};CHECK(temporary.append(renderer,scene,one,view,projection,64,64,settings));CHECK(temporary.stats().gpuCulling);
     ayt::render::CameraRenderView camera;camera.scene=&scene;camera.position=eye;camera.view=view;camera.projection=projection;camera.width=camera.height=64;camera.output=output;
     renderer.beginFrame();CHECK(renderer.renderViews(std::array{camera}));renderer.endFrame();renderer.endFrame();}
    for(int frame=0;frame<6;++frame)renderer.endFrame();
    // Pending readback destinations remain owned through device shutdown.
    points.assign(1,point);ayt::render::RenderScene pending;ayt::render::EmissivePointSettings settings;settings.preferGpuCulling=true;settings.gpuDiagnostics=true;
    CHECK(cloud.append(renderer,pending,points,view,projection,64,64,settings));CHECK(cloud.stats().gpuCulling);
    renderer.endFrame();renderer.endFrame();
    renderer.destroyCameraOutput(output);bgfx::destroy(readback);renderer.shutdown();DestroyWindow(window);
#else
    SKIP_TEST("Windows device required");
#endif
}
TEST_CASE(single_instanced_point_matches_cpu_quad_in_a_real_view) {
#ifdef _WIN32
    const auto* backend=std::getenv("AY_POINT_GPU_TEST");if(!backend||!*backend)SKIP_TEST("Requires isolated Windows D3D11/D3D12 device");
    HWND window=CreateWindowExW(0,L"STATIC",L"Emissive point GPU regression",WS_OVERLAPPED,
        0,0,64,64,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    CHECK(window!=nullptr);if(!window)return;
    ayt::render::Renderer renderer;
    ayt::render::InitDesc desc;desc.windowHandle=window;desc.backend=std::string(backend)=="d3d12"?ayt::render::Backend::Direct3D12:ayt::render::Backend::Direct3D11;
    desc.width=64;desc.height=64;desc.vsync=false;desc.msaa=0;
    CHECK(renderer.initialize(desc));
    if(!renderer.isInitialized()){DestroyWindow(window);return;}
    CHECK((bgfx::getCaps()->supported&BGFX_CAPS_INSTANCING)!=0);
    auto* adapter=ayt::render::detail::CameraViewsTestAccess::adapter(renderer);
    auto output=renderer.createCameraOutput(64,64);CHECK(output.id!=0);
    auto readback=bgfx::createTexture2D(64,64,false,1,bgfx::TextureFormat::RGBA8,
        BGFX_TEXTURE_READ_BACK|BGFX_TEXTURE_BLIT_DST);
    CHECK(bgfx::isValid(readback));
    const ayt::math::FVector3 eye{0,0,-3};
    const auto view=ayt::math::lh::lookAt(eye,{0,0,0},{0,1,0});
    const auto projection=ayt::math::lh::perspective(ayt::math::radians(50.f),1,.1f,100);
    ayt::render::EmissivePoint point;point.id=7;point.color={1,0,0};point.intensity=4;
    point.radius=.4f;
    ayt::render::EmissivePointCloud cloud;
    auto sample=[&](bool preferInstances) {
        ayt::render::RenderScene scene;std::string error;
        ayt::render::EmissivePointSettings settings;settings.preferInstancing=preferInstances;
        CHECK(cloud.append(renderer,scene,std::span<const ayt::render::EmissivePoint>(&point,1),
            view,projection,64,64,settings,&error));
        CHECK(error.empty());CHECK(cloud.stats().instanced==preferInstances);
        ayt::render::CameraRenderView camera;camera.scene=&scene;camera.position=eye;
        camera.view=view;camera.projection=projection;camera.width=camera.height=64;camera.output=output;
        const std::array<ayt::render::CameraRenderView,1> views{camera};
        for(int frame=0;frame<3;++frame){renderer.beginFrame();CHECK(renderer.renderViews(views));renderer.endFrame();}
        const auto fbo=bgfx::FrameBufferHandle{ayt::render::detail::CameraViewsTestAccess::framebuffer(renderer,output)};
        const auto color=adapter->getFboAttachment(fbo,0);
        bgfx::blit(112,readback,0,0,color);
        std::array<uint8_t,64*64*4> pixels{};
        const auto ready=bgfx::readTexture(readback,pixels.data());
        for(int frame=0;frame<120&&adapter->gpuFrameCounter()<ready;++frame)renderer.endFrame();
        CHECK(adapter->gpuFrameCounter()>=ready);
        const size_t center=(32*64+32)*4;
        return std::array<uint8_t,4>{pixels[center],pixels[center+1],pixels[center+2],pixels[center+3]};
    };
    const auto instanced=sample(true),cpu=sample(false);
    CHECK(instanced[0]>20);CHECK(cpu[0]>20);
    CHECK(instanced[0]>instanced[1]);CHECK(cpu[0]>cpu[1]);
    CHECK(std::abs(int(instanced[0])-int(cpu[0]))<35);
    renderer.destroyCameraOutput(output);bgfx::destroy(readback);
    renderer.shutdown();DestroyWindow(window);
#else
    SKIP_TEST("Windows D3D11 device required");
#endif
}
TEST_SUITE_END
}

namespace {
#ifdef _WIN32
struct FixtureEmitterGpuFixture {
    HWND window=nullptr;
    ayt::render::Renderer renderer;
    bgfx::TextureHandle readback=BGFX_INVALID_HANDLE;
    ayt::render::FixtureEmitters emitters;
    ayt::render::FixtureHousings housings;
    ayt::render::MeshHandle pane;
    ayt::render::MaterialHandle glass;
    ayt::render::PerformanceLightStats lastTransparentStats;
    ayt::render::SceneLights dark;
    ayt::render::MeshHandle cube;
    ayt::render::MaterialHandle black;
    ~FixtureEmitterGpuFixture(){if(bgfx::isValid(readback))bgfx::destroy(readback);renderer.shutdown();if(window)DestroyWindow(window);}
    bool initialize(const char* backend){
        window=CreateWindowExW(0,L"STATIC",L"Fixture aperture acceptance",WS_OVERLAPPED,0,0,64,64,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        if(!window)return false;
        ayt::render::InitDesc desc;desc.windowHandle=window;desc.width=desc.height=64;desc.vsync=false;desc.msaa=0;
        desc.backend=std::string(backend)=="d3d12"?ayt::render::Backend::Direct3D12:ayt::render::Backend::Direct3D11;
        if(!renderer.initialize(desc))return false;
        if((bgfx::getCaps()->supported&(BGFX_CAPS_TEXTURE_READ_BACK|BGFX_CAPS_TEXTURE_BLIT))!=(BGFX_CAPS_TEXTURE_READ_BACK|BGFX_CAPS_TEXTURE_BLIT))return false;
        renderer.configurePipeline(ayt::render::RenderPipelineDesc::makeDeferred());renderer.setAmbientStrength(0);
        dark.add(ayt::render::Light::directional({0,-1,0},{0,0,0}));renderer.setSceneLights(&dark);
        renderer.setPostProcessExposure(1);renderer.setAutoExposureEnabled(false);renderer.setPostProcessBloomThreshold(1);
        renderer.setMainCameraLookAtPerspective({0,0,-3},{0,0,0},{0,1,0},50,1,.1f,100);
        cube=renderer.createTexturedUnitCube();black=renderer.createMaterialFromPhoskia(ayt::render::kPbrPhoskiaSource,"emitter_black_occluder");
        renderer.setMaterialColor(black,"baseColor",0,0,0,1);renderer.setMaterialFloat(black,"roughness",1);
        readback=bgfx::createTexture2D(64,64,false,1,bgfx::TextureFormat::RGBA8,BGFX_TEXTURE_READ_BACK|BGFX_TEXTURE_BLIT_DST);
        return bgfx::isValid(readback)&&cube.isValid()&&black.isValid();
    }
    std::array<uint8_t,64*64*4> sampleLight(const ayt::render::PerformanceLight& light,bool volume,uint8_t downsample=1,const ayt::render::VolumetricSettings* overrideFog=nullptr){
        using namespace ayt::render;renderer.setPostProcessBloomStrength(0);
        VolumetricSettings fog;fog.enabled=volume;fog.downsample=downsample;fog.density=.1f;fog.scattering=1;fog.anisotropy=0;fog.steps=64;fog.debugView=2;if(overrideFog)fog=*overrideFog;renderer.setVolumetricSettings(fog);
        CHECK(renderer.setPerformanceLights({&light,1}));RenderScene scene;
        renderer.setMaterialColor(black,"baseColor",1,1,1,1);scene.add(cube,black,ayt::math::scale(1.f,1.f,.1f));
        for(int i=0;i<3;++i){renderer.beginFrame({0,0,0,1});renderer.render(scene);renderer.endFrame();}
        const auto color=bgfx::TextureHandle{ayt::render::detail::CameraViewsTestAccess::finalColor(renderer)};CHECK(bgfx::isValid(color));
        std::array<uint8_t,64*64*4> pixels{};if(bgfx::isValid(color)){
            bgfx::blit(112,readback,0,0,color);const auto ready=bgfx::readTexture(readback,pixels.data());auto* adapter=ayt::render::detail::CameraViewsTestAccess::adapter(renderer);
            for(int i=0;i<120&&adapter->gpuFrameCounter()<ready;++i)renderer.endFrame();CHECK(adapter->gpuFrameCounter()>=ready);
        }
        CHECK(renderer.setPerformanceLights({}));return pixels;
    }
    std::array<uint8_t,64*64*4> sampleShadow(float blockerT,float radius,bool area,bool shadows,bool volume=false,bool zero=false){
        using namespace ayt::render;renderer.setPostProcessBloomStrength(0);renderer.setPostProcessGamma(1);renderer.setPostProcessExposure(2);
        VolumetricSettings fog;fog.enabled=volume;fog.density=.08f;fog.scattering=1;fog.anisotropy=0;fog.steps=32;fog.debugView=2;renderer.setVolumetricSettings(fog);
        PerformanceLight light;light.id=7;light.light=Light::spot({-1,0,-2},ayt::math::FVector3(1,0,1.95f).normalize(),10,zero?0.f:2.f,.9f,.7f,{1,1,1});
        light.light.castShadow=shadows;light.light.shadowBias=.0001f;light.apertureRadius=radius;light.areaShadow=area;light.areaShadowBias=.001f;light.intensityUnit=LightIntensityUnit::Candela;
        CHECK(renderer.setPerformanceLights({&light,1}));RenderScene scene;renderer.setMaterialColor(black,"baseColor",1,1,1,1);
        DrawItem receiver;receiver.mesh=cube;receiver.material=black;receiver.world=ayt::math::scale(1.2f,1.2f,.05f);receiver.shadowFlags=ShadowFlags::Receive;scene.add(receiver);
        scene.add(cube,black,ayt::math::translate(-1+blockerT,0.f,-2+1.95f*blockerT)*ayt::math::scale(.12f,.12f,.04f));
        for(int i=0;i<3;++i){renderer.beginFrame({0,0,0,1});renderer.render(scene);renderer.endFrame();}
        if(shadows&&!zero)CHECK(renderer.performanceLightStats().shadowLights==1);
        const auto color=bgfx::TextureHandle{ayt::render::detail::CameraViewsTestAccess::finalColor(renderer)};CHECK(bgfx::isValid(color));std::array<uint8_t,64*64*4> pixels{};
        if(bgfx::isValid(color)){bgfx::blit(112,readback,0,0,color);const auto ready=bgfx::readTexture(readback,pixels.data());auto* adapter=ayt::render::detail::CameraViewsTestAccess::adapter(renderer);for(int i=0;i<120&&adapter->gpuFrameCounter()<ready;++i)renderer.endFrame();CHECK(adapter->gpuFrameCounter()>=ready);}
        CHECK(renderer.setPerformanceLights({}));return pixels;
    }
    std::array<uint8_t,64*64*4> sampleTransparent(float alpha,float intensity,uint16_t drawBudget=128,float paneZ=0,bool rear=false,bool blocker=false,ayt::render::LightPattern pattern=ayt::render::LightPattern::Open,std::shared_ptr<const ayt::render::IesProfile> ies={}){
        using namespace ayt::render;renderer.setPostProcessBloomStrength(0);renderer.setPostProcessGamma(1);renderer.setPostProcessExposure(1);renderer.setVolumetricSettings({});
        if(!pane.isValid()){
            struct V{float x,y,z,nx,ny,nz,u,v,tx,ty,tz,tw;};
            const V vertices[]={{-.8f,-.8f,0,0,0,-1,0,0,1,0,0,1},{-.8f,.8f,0,0,0,-1,0,1,1,0,0,1},{.8f,.8f,0,0,0,-1,1,1,1,0,0,1},{.8f,-.8f,0,0,0,-1,1,0,1,0,0,1}};
            const uint16_t indices[]={0,1,2,0,2,3};auto layout=VertexLayoutDesc::position3Normal3TexCoord2();CHECK(layout.add({VertexAttribute::Tangent,4,VertexComponentType::Float,false}));
            pane=renderer.createMesh(vertices,4,layout,indices,6);glass=renderer.createMaterialFromPhoskia(kPbrPhoskiaSource,"transparent_performance_probe");CHECK(pane.isValid());CHECK(glass.isValid());
            renderer.setMaterialBlendMode(glass,BlendMode::Alpha);renderer.setMaterialColor(glass,"baseColor",1,1,1,1);renderer.setMaterialFloat(glass,"roughness",1);renderer.setMaterialFloat(glass,"metallic",0);
        }
        renderer.setMaterialFloat(glass,"opacity",alpha);
        PerformanceLight light;light.id=7;light.light=Light::spot({0,0,-2},{0,0,1},10,intensity,.95f,.8f,{1,0,0});light.volumetric=0;light.intensityUnit=LightIntensityUnit::Candela;light.pattern=pattern;
        TextureHandle atlas;if(ies){atlas=createIesTexture(renderer,*ies);CHECK(atlas.isValid());light.iesProfile=ies;light.iesTexture=atlas;}
        PerformanceLightBudget budget;budget.transparentDraws=drawBudget;CHECK(renderer.setPerformanceLights({&light,1},budget));
        RenderScene scene;scene.add(pane,glass,ayt::math::translate(0.f,0.f,paneZ));if(rear)scene.add(pane,glass,ayt::math::translate(0.f,0.f,paneZ+1));
        if(blocker){renderer.setMaterialColor(black,"baseColor",0,0,0,1);scene.add(cube,black,ayt::math::translate(0.f,0.f,-.5f)*ayt::math::scale(1.f,1.f,.1f));}
        for(int i=0;i<3;++i){renderer.beginFrame({0,0,0,1});renderer.render(scene);renderer.endFrame();}
        lastTransparentStats=renderer.performanceLightStats();const auto color=bgfx::TextureHandle{ayt::render::detail::CameraViewsTestAccess::finalColor(renderer)};CHECK(bgfx::isValid(color));std::array<uint8_t,64*64*4> pixels{};
        if(bgfx::isValid(color)){bgfx::blit(112,readback,0,0,color);const auto ready=bgfx::readTexture(readback,pixels.data());auto* adapter=ayt::render::detail::CameraViewsTestAccess::adapter(renderer);for(int i=0;i<120&&adapter->gpuFrameCounter()<ready;++i)renderer.endFrame();CHECK(adapter->gpuFrameCounter()>=ready);}
        CHECK(renderer.setPerformanceLights({}));if(atlas.isValid())renderer.destroyTexture(atlas);return pixels;
    }
    std::array<uint8_t,64*64*4> sampleIes(const std::shared_ptr<const ayt::render::IesProfile>& profile,bool volume){
        using namespace ayt::render;
        PerformanceLight light;light.id=7;light.light=Light::spot({0,0,-2},{0,0,1},10,1,.98f,.75f,{1,0,0});light.intensityUnit=LightIntensityUnit::Candela;
        TextureHandle atlas;if(profile){atlas=createIesTexture(renderer,*profile);CHECK(atlas.isValid());light.iesProfile=profile;light.iesTexture=atlas;}
        const auto pixels=sampleLight(light,volume);if(atlas.isValid())renderer.destroyTexture(atlas);return pixels;
    }
    std::array<uint8_t,64*64*4> sample(int mode,bool bloom=false,float density=0,ayt::render::LensEffectsSettings lens={},bool housing=false,ayt::render::FixtureHousingSettings body={},bool lampOff=false){
        renderer.setLensEffects(lens);
        renderer.setPostProcessBloomStrength(bloom?1.f:0.f);
        ayt::render::VolumetricSettings fog;fog.enabled=density>0;fog.density=density;renderer.setVolumetricSettings(fog);
        ayt::render::PerformanceLight light;light.id=7;light.light=ayt::render::Light::spot({0,0,0},{0,0,-1},10,10,.95f,.8f,{1,0,0});light.apertureRadius=.25f;
        if(lampOff)light.light.intensity=0;
        if(mode==5)light.light.position={.65f,0,0};
        if(mode==1)light.light.spotDirection={.98f,0,-.2f};if(mode==2)light.light.spotDirection={0,0,1};
        ayt::math::Float4x4 view,projection;CHECK(renderer.mainCameraMatrices(view,projection));
        ayt::render::RenderScene scene;std::string error;
        if(housing)CHECK(housings.append(renderer,scene,{&light,1},body,&error));
        CHECK(emitters.append(renderer,scene,{&light,1},view,projection,64,64,{},&error));CHECK(error.empty());
        if(mode==3||mode==4)scene.add(cube,black,ayt::math::translate(mode==4?-1.5f:0.f,0.f,-1.f)*ayt::math::scale(mode==4?1.5f:3.f,3.f,.2f));
        for(int i=0;i<3;++i){renderer.beginFrame({0,0,0,1});renderer.render(scene);renderer.endFrame();}
        const auto color=bgfx::TextureHandle{ayt::render::detail::CameraViewsTestAccess::finalColor(renderer)};CHECK(bgfx::isValid(color));
        std::array<uint8_t,64*64*4> pixels{};if(!bgfx::isValid(color))return pixels;
        bgfx::blit(112,readback,0,0,color);const auto ready=bgfx::readTexture(readback,pixels.data());
        auto* adapter=ayt::render::detail::CameraViewsTestAccess::adapter(renderer);
        for(int i=0;i<120&&adapter->gpuFrameCounter()<ready;++i)renderer.endFrame();CHECK(adapter->gpuFrameCounter()>=ready);
        return pixels;
    }
};
double emitterRedEnergy(const std::array<uint8_t,64*64*4>& pixels){double sum=0;for(size_t i=0;i<pixels.size();i+=4)sum+=pixels[i];return sum;}
#endif
TEST_SUITE(FixtureEmittersGpu)
TEST_CASE(real_main_view_aperture_is_directional_depth_occluded_and_extinguished_by_fog){
#ifdef _WIN32
    const auto* backend=std::getenv("AY_EMITTER_GPU_TEST");if(!backend||!*backend)SKIP_TEST("Requires isolated real-device emitter acceptance");
    FixtureEmitterGpuFixture f;const bool initialized=f.initialize(backend);CHECK(initialized);if(!initialized)return;
    const auto front=f.sample(0);const double energy=emitterRedEnergy(front);CHECK(energy>1000);CHECK(f.emitters.stats().prepared==1);
    const auto side=f.sample(1);CHECK(emitterRedEnergy(side)<energy*.2);
    const auto back=f.sample(2);CHECK(f.emitters.stats().backFacing==1);CHECK(emitterRedEnergy(back)<energy*.01);
    const auto hidden=f.sample(3);CHECK(emitterRedEnergy(hidden)<energy*.02);
    const auto partial=f.sample(4);std::fprintf(stderr,"[Emitter probe] front=%.1f side=%.1f back=%.1f hidden=%.1f partial=%.1f\n",energy,emitterRedEnergy(side),emitterRedEnergy(back),emitterRedEnergy(hidden),emitterRedEnergy(partial));CHECK(emitterRedEnergy(partial)>energy*.2);CHECK(emitterRedEnergy(partial)<energy*.8);
    const auto fogged=f.sample(0,false,.5f);CHECK(emitterRedEnergy(fogged)<energy*.95);CHECK(emitterRedEnergy(fogged)>0);
#else
    SKIP_TEST("Windows real-device acceptance required");
#endif
}
TEST_CASE(real_bloom_spreads_visible_aperture_but_does_not_leak_through_occluder){
#ifdef _WIN32
    const auto* backend=std::getenv("AY_EMITTER_GPU_TEST");if(!backend||!*backend)SKIP_TEST("Requires isolated real-device emitter acceptance");
    FixtureEmitterGpuFixture f;const bool initialized=f.initialize(backend);CHECK(initialized);if(!initialized)return;
    const auto clear=f.sample(0,false),bloom=f.sample(0,true),blocked=f.sample(3,true);
    const auto halo=[](const auto& pixels){double sum=0;for(int y=22;y<42;++y)for(int x=41;x<52;++x)sum+=pixels[(y*64+x)*4];return sum;};
    CHECK(halo(bloom)>halo(clear)+20);CHECK(emitterRedEnergy(blocked)<emitterRedEnergy(bloom)*.02);
#else
    SKIP_TEST("Windows real-device acceptance required");
#endif
}
TEST_CASE(real_ies_distribution_matches_surface_and_volume_directions){
#ifdef _WIN32
    const auto* backend=std::getenv("AY_EMITTER_GPU_TEST");if(!backend||!*backend)SKIP_TEST("Requires isolated real-device IES acceptance");
    FixtureEmitterGpuFixture f;const bool initialized=f.initialize(backend);CHECK(initialized);if(!initialized)return;
    auto profile=std::make_shared<ayt::render::IesProfile>();
    CHECK(ayt::render::IesProfile::parse("IESNA:LM-63-2002\nTILT=NONE\n1 -1 1 3 2 1 2 0 0 0\n1 1 1\n0 45 90\n0 180\n100 100 100\n0 0 0\n",*profile));
    const auto halves=[](const auto& pixels){std::array<double,2> sum{};for(int y=15;y<49;++y)for(int x=14;x<50;++x)sum[x<32?0:1]+=pixels[(y*64+x)*4];return sum;};
    for(bool volume:{false,true}){
        const auto baseline=halves(f.sampleIes({},volume)),ies=halves(f.sampleIes(profile,volume));
        std::fprintf(stderr,"[IES probe] volume=%d uniform=%.0f/%.0f ies=%.0f/%.0f\n",int(volume),baseline[0],baseline[1],ies[0],ies[1]);
        CHECK(baseline[0]>100);CHECK(baseline[1]>100);CHECK(std::abs(baseline[0]-baseline[1])<baseline[0]*.1);
        CHECK(std::max(ies[0],ies[1])>std::min(ies[0],ies[1])*1.15);CHECK(ies[0]+ies[1]<baseline[0]+baseline[1]);
        // Project the measured h=0 (+X) direction through the actual camera.
        ayt::math::Float4x4 view,projection;CHECK(f.renderer.mainCameraMatrices(view,projection));
        const auto clip=projection*view*ayt::math::FVector4(.5f,0,0,1);
        CHECK(ies[clip.x>0?1:0]>ies[clip.x>0?0:1]);
    }
#else
    SKIP_TEST("Windows real-device acceptance required");
#endif
}
TEST_CASE(real_prism_lobes_rotate_and_distance_focus_changes_pattern_contrast){
#ifdef _WIN32
    using namespace ayt::render;
    const auto* backend=std::getenv("AY_EMITTER_GPU_TEST");if(!backend||!*backend)SKIP_TEST("Requires isolated real-device optical acceptance");
    FixtureEmitterGpuFixture f;const bool initialized=f.initialize(backend);CHECK(initialized);if(!initialized)return;
    PerformanceLight p;p.id=7;p.light=Light::spot({0,0,-2},{0,0,1},10,1,std::cos(.04f),std::cos(.08f),{1,0,0});p.apertureRadius=.02f;
    ayt::math::Float4x4 view,projection;CHECK(f.renderer.mainCameraMatrices(view,projection));
    const auto probe=[&](const auto& pixels,float x,float y){const auto clip=projection*view*ayt::math::FVector4(x,y,-.1f,1);const int cx=int((clip.x/clip.w*.5f+.5f)*64),cy=int((.5f-clip.y/clip.w*.5f)*64);double sum=0;
        for(int yy=cy-1;yy<=cy+1;++yy)for(int xx=cx-1;xx<=cx+1;++xx)if(xx>=0&&xx<64&&yy>=0&&yy<64)sum+=pixels[(yy*64+xx)*4];return sum;};
    for(bool volume:{false,true}){
        auto zero=p;zero.light.intensity=0;const auto baseline=f.sampleLight(zero,volume);
        const auto one=f.sampleLight(p,volume);p.prismCount=2;p.prismAngle=.2f;p.prismRotation=0;const auto horizontal=f.sampleLight(p,volume);
        p.prismRotation=1.570796327f;const auto vertical=f.sampleLight(p,volume);
        const auto hx=probe(horizontal,.385f,0)+probe(horizontal,-.385f,0),hy=probe(horizontal,0,.385f)+probe(horizontal,0,-.385f);
        const auto vx=probe(vertical,.385f,0)+probe(vertical,-.385f,0),vy=probe(vertical,0,.385f)+probe(vertical,0,-.385f);
        std::fprintf(stderr,"[Prism probe] volume=%d H=%.0f/%.0f V=%.0f/%.0f center=%.0f/%.0f\n",int(volume),hx,hy,vx,vy,probe(one,0,0),probe(horizontal,0,0));
        CHECK(hx>hy+10);CHECK(vy>vx+10);
        if(!volume)CHECK(probe(horizontal,0,0)-probe(baseline,0,0)<(probe(one,0,0)-probe(baseline,0,0))*.5);
        p.prismCount=1;p.prismAngle=p.prismRotation=0;
    }
    p.light.coneCosInner=std::cos(.25f);p.light.coneCosOuter=std::cos(.3f);p.apertureRadius=.15f;p.pattern=LightPattern::Texture;p.focusDistance=1.9f;
    std::array<uint8_t,32*32*4> edge{};for(int y=0;y<32;++y)for(int x=0;x<32;++x){const auto i=(y*32+x)*4;edge[i]=edge[i+1]=edge[i+2]=x<16?255:0;edge[i+3]=255;}
    auto texture=f.renderer.createTextureFromRgba8(32,32,edge.data());CHECK(texture.isValid());p.goboTexture=texture;
    const auto sharp=f.sampleLight(p,false);p.focusDistance=.25f;const auto blurred=f.sampleLight(p,false);
    const auto variation=[](const auto& pixels){double sum=0;for(int y=29;y<=34;++y)for(int x=23;x<41;++x)sum=std::max(sum,double(std::abs(int(pixels[(y*64+x)*4])-int(pixels[(y*64+x+1)*4]))));return sum;};
    const auto a=variation(sharp),b=variation(blurred);std::fprintf(stderr,"[Focus probe] sharp=%.0f defocused=%.0f\n",a,b);CHECK(a>10);CHECK(b<a*.95);f.renderer.destroyTexture(texture);
#else
    SKIP_TEST("Windows real-device acceptance required");
#endif
}
TEST_CASE(camera_glare_uses_visible_hdr_and_zero_bloom_without_occlusion_leaks){
#ifdef _WIN32
    using namespace ayt::render;
    const auto* backend=std::getenv("AY_EMITTER_GPU_TEST");if(!backend||!*backend)SKIP_TEST("Requires isolated real-device camera glare acceptance");
    FixtureEmitterGpuFixture f;const bool initialized=f.initialize(backend);CHECK(initialized);if(!initialized)return;
    LensEffectsSettings lens;lens.enabled=true;lens.starStrength=2;lens.starAxes=1;lens.starLength=.2f;lens.ghostStrength=0;
    const auto baseline=f.sample(0),horizontal=f.sample(0,false,0,lens);lens.starRotation=1.570796327f;const auto vertical=f.sample(0,false,0,lens);
    const auto region=[](const auto& pixels,int x0,int y0,int x1,int y1){double sum=0;for(int y=y0;y<y1;++y)for(int x=x0;x<x1;++x)sum+=pixels[(y*64+x)*4];return sum;};
    const auto h=region(horizontal,43,29,62,35),v=region(vertical,43,29,62,35),none=region(baseline,43,29,62,35);
    std::fprintf(stderr,"[Lens probe] horizontal=%.0f vertical=%.0f disabled=%.0f\n",h,v,none);CHECK(h>none+20);CHECK(h>v+20);
    lens.starStrength=0;lens.ghostStrength=1;lens.dispersion=.01f;
    const auto source=f.sample(5),ghost=f.sample(5,false,0,lens);CHECK(region(ghost,0,0,28,64)>region(source,0,0,28,64)+20);
    lens.starStrength=2;const auto blocked=f.sample(3,false,0,lens);CHECK(emitterRedEnergy(blocked)<emitterRedEnergy(ghost)*.02);
    lens.enabled=false;const auto disabled=f.sample(0,false,0,lens);CHECK(disabled==baseline);
#else
    SKIP_TEST("Windows real-device acceptance required");
#endif
}
TEST_CASE(opaque_fixture_hood_and_hinged_leaves_occlude_the_real_exit){
#ifdef _WIN32
    using namespace ayt::render;
    const auto* backend=std::getenv("AY_EMITTER_GPU_TEST");if(!backend||!*backend)SKIP_TEST("Requires isolated real-device fixture housing acceptance");
    FixtureEmitterGpuFixture f;const bool initialized=f.initialize(backend);CHECK(initialized);if(!initialized)return;
    const auto front=f.sample(0),frontHousing=f.sample(0,false,0,{},true),frontDark=f.sample(0,false,0,{},true,{},true);
    const double direct=emitterRedEnergy(front),frontExcess=emitterRedEnergy(frontHousing)-emitterRedEnergy(frontDark);
    CHECK(frontExcess>direct*.8);CHECK(f.housings.stats().fixtures==1);CHECK(f.housings.stats().parts==2);
    const auto side=f.sample(1),sideHousing=f.sample(1,false,0,{},true),sideDark=f.sample(1,false,0,{},true,{},true);
    const double sideExcess=emitterRedEnergy(sideHousing)-emitterRedEnergy(sideDark);
    CHECK(sideExcess<emitterRedEnergy(side)*.2);
    FixtureHousingSettings leaves;leaves.shadeLeaves=true;leaves.leafAngle=.5f;
    const auto shaded=f.sample(0,false,0,{},true,leaves),dark=f.sample(0,false,0,{},true,leaves,true);
    const double shadedExcess=emitterRedEnergy(shaded)-emitterRedEnergy(dark);
    std::fprintf(stderr,"[Housing probe] front=%.0f hood=%.0f oblique=%.0f/%.0f leaves=%.0f\n",direct,frontExcess,emitterRedEnergy(side),sideExcess,shadedExcess);
    CHECK(shadedExcess<frontExcess*.99);CHECK(shadedExcess>frontExcess*.1);CHECK(f.housings.stats().parts==6);
#else
    SKIP_TEST("Windows real-device acceptance required");
#endif
}
TEST_CASE(area_shadow_penumbra_grows_away_from_contact_and_softens_volume){
#ifdef _WIN32
    const auto* backend=std::getenv("AY_EMITTER_GPU_TEST");if(!backend||!*backend)SKIP_TEST("Requires isolated real-device PCSS acceptance");
    FixtureEmitterGpuFixture f;const bool initialized=f.initialize(backend);CHECK(initialized);if(!initialized)return;
    const auto partial=[&](const auto& pixels,const auto& lit,const auto& dark,float t){
        ayt::math::Float4x4 view,projection;CHECK(f.renderer.mainCameraMatrices(view,projection));
        const auto p=projection*view*ayt::math::FVector4(-1+t,0,-2+1.95f*t,1);const float cx=(p.x/p.w*.5f+.5f)*64,cy=(.5f-p.y/p.w*.5f)*64;
        const float half=std::abs(projection(0,0))*.14f/p.w*32+2;int count=0;
        for(int y=12;y<52;++y)for(int x=12;x<52;++x){if(std::abs(x-cx)<=half&&std::abs(y-cy)<=half)continue;
            const auto i=(y*64+x)*4;const float signal=float(lit[i])-dark[i];if(signal<15)continue;
            const float fraction=(float(pixels[i])-dark[i])/signal;if(fraction>.08f&&fraction<.92f)++count;
        }return count;
    };
    const auto nearLit=f.sampleShadow(.95f,.2f,false,false),nearDark=f.sampleShadow(.95f,.2f,false,false,false,true),nearSoft=f.sampleShadow(.95f,.2f,true,true);
    const auto farLit=f.sampleShadow(.5f,.2f,false,false),farDark=f.sampleShadow(.5f,.2f,false,false,false,true),farHard=f.sampleShadow(.5f,.2f,false,true),farSoft=f.sampleShadow(.5f,.2f,true,true);
    const int contact=partial(nearSoft,nearLit,nearDark,.95f),hard=partial(farHard,farLit,farDark,.5f),soft=partial(farSoft,farLit,farDark,.5f);
    std::fprintf(stderr,"[PCSS probe] contact=%d hard=%d separated=%d\n",contact,hard,soft);
    CHECK(soft>hard+5);CHECK(soft>contact+5);
    const auto smallLit=f.sampleShadow(.5f,.05f,false,false),smallDark=f.sampleShadow(.5f,.05f,false,false,false,true),smallSoft=f.sampleShadow(.5f,.05f,true,true);
    const int smallPenumbraPixels=partial(smallSoft,smallLit,smallDark,.5f);std::fprintf(stderr,"[PCSS aperture] small=%d large=%d\n",smallPenumbraPixels,soft);CHECK(soft>smallPenumbraPixels+5);
    const auto clearFog=f.sampleShadow(.5f,.2f,false,false,true),hardFog=f.sampleShadow(.5f,.2f,false,true,true),softFog=f.sampleShadow(.5f,.2f,true,true,true);
    double difference=0;for(size_t i=0;i<softFog.size();i+=4)difference+=std::abs(int(softFog[i])-int(hardFog[i]));
    std::fprintf(stderr,"[PCSS fog] clear=%.0f hard=%.0f soft=%.0f difference=%.0f\n",emitterRedEnergy(clearFog),emitterRedEnergy(hardFog),emitterRedEnergy(softFog),difference);
    CHECK(difference>10);CHECK(emitterRedEnergy(softFog)<=emitterRedEnergy(clearFog)+100);
#else
    SKIP_TEST("Windows real-device acceptance required");
#endif
}
TEST_CASE(transparent_pbr_receives_optical_lights_with_correct_alpha_layers_and_near_quotas){
#ifdef _WIN32
    const auto* backend=std::getenv("AY_EMITTER_GPU_TEST");if(!backend||!*backend)SKIP_TEST("Requires isolated real-device transparent lighting acceptance");
    FixtureEmitterGpuFixture f;const bool initialized=f.initialize(backend);CHECK(initialized);if(!initialized)return;
    const auto center=[](const auto& p){return double(p[(32*64+32)*4]);};
    const auto dark=f.sampleTransparent(.5f,0),nearPanePixels=f.sampleTransparent(.5f,6);CHECK(f.lastTransparentStats.transparentDraws==1);
    const double n=center(nearPanePixels)-center(dark);CHECK(n>20);
    const auto quarterDark=f.sampleTransparent(.25f,0),quarter=f.sampleTransparent(.25f,6);const double q=center(quarter)-center(quarterDark);CHECK(std::abs(n-2*q)<5);
    const auto rearDark=f.sampleTransparent(.5f,0,128,1),rearPanePixels=f.sampleTransparent(.5f,6,128,1);const double r=center(rearPanePixels)-center(rearDark);
    const auto stackDark=f.sampleTransparent(.5f,0,128,0,true),stack=f.sampleTransparent(.5f,6,128,0,true);CHECK(f.lastTransparentStats.transparentDraws==2);
    const double layered=center(stack)-center(stackDark);std::fprintf(stderr,"[Transparent probe] near=%.0f quarter=%.0f rear=%.0f layered=%.0f expected=%.0f\n",n,q,r,layered,n+r*.5);CHECK(std::abs(layered-(n+r*.5))<6);
    const auto limited=f.sampleTransparent(.5f,6,1,0,true);CHECK(f.lastTransparentStats.transparentDraws==1);CHECK(f.lastTransparentStats.transparentBudgetSkipped==1);CHECK(std::abs(center(limited)-center(stackDark)-n)<5);
    const auto disabled=f.sampleTransparent(.5f,6,0);CHECK(f.lastTransparentStats.transparentDraws==0);CHECK(disabled==dark);
    const auto blocked=f.sampleTransparent(.5f,6,128,0,false,true),opaqueOnly=f.sampleTransparent(0,6,128,0,false,true);CHECK(blocked==opaqueOnly);
#else
    SKIP_TEST("Windows real-device acceptance required");
#endif
}
TEST_CASE(transparent_pbr_uses_shared_gobo_and_ies_distribution){
#ifdef _WIN32
    using namespace ayt::render;
    const auto* backend=std::getenv("AY_EMITTER_GPU_TEST");if(!backend||!*backend)SKIP_TEST("Requires isolated real-device transparent optics acceptance");
    FixtureEmitterGpuFixture f;const bool initialized=f.initialize(backend);CHECK(initialized);if(!initialized)return;
    const auto dark=f.sampleTransparent(.5f,0),open=f.sampleTransparent(.5f,6),stripes=f.sampleTransparent(.5f,6,128,0,false,false,LightPattern::Stripes);
    const auto signal=[&](const auto& p){return emitterRedEnergy(p)-emitterRedEnergy(dark);};CHECK(signal(stripes)>signal(open)*.2);CHECK(signal(stripes)<signal(open)*.8);
    auto ies=std::make_shared<IesProfile>();CHECK(IesProfile::parse("IESNA:LM-63-2002\nTILT=NONE\n1 -1 1 3 2 1 2 0 0 0\n1 1 1\n0 45 90\n0 180\n100 100 100\n0 0 0\n",*ies));
    const auto photometric=f.sampleTransparent(.5f,6,128,0,false,false,LightPattern::Open,ies);
    double left=0,right=0;for(int y=20;y<44;++y)for(int x=18;x<46;++x){const auto i=(y*64+x)*4;const double v=double(photometric[i])-dark[i];if(x<32)left+=v;else right+=v;}
    std::fprintf(stderr,"[Transparent optics] open=%.0f stripes=%.0f IES=%.0f/%.0f\n",signal(open),signal(stripes),left,right);CHECK(right>left*1.2);CHECK(signal(photometric)<signal(open));
#else
    SKIP_TEST("Windows real-device acceptance required");
#endif
}
TEST_SUITE_END
}

TEST_SUITE(ReducedVolumeGpu)
TEST_CASE(real_main_view_scattering_reconstruction_is_bounded_and_conserves_energy) {
#ifdef _WIN32
 const auto* backend=std::getenv("AY_EMITTER_GPU_TEST");if(!backend||!*backend)SKIP_TEST("Isolated real-device acceptance required");
 FixtureEmitterGpuFixture f;const bool initialized=f.initialize(backend);CHECK(initialized);if(!initialized)return;
 ayt::render::PerformanceLight lamp;lamp.id=1;lamp.light=ayt::render::Light::spot({-.5f,0,-2},{0,0,1},10,4,.95f,.8f,{1,0,0});lamp.apertureRadius=.1f;
 const auto full=f.sampleLight(lamp,true,1),half=f.sampleLight(lamp,true,2),quarter=f.sampleLight(lamp,true,4);
 const auto energy=emitterRedEnergy(full),halfEnergy=emitterRedEnergy(half),quarterEnergy=emitterRedEnergy(quarter);
 std::fprintf(stderr,"[Reduced volume] full=%.0f half=%.0f quarter=%.0f\n",energy,halfEnergy,quarterEnergy);
 CHECK(energy>1000);CHECK(halfEnergy>energy*.8);CHECK(halfEnergy<energy*1.15);CHECK(quarterEnergy>energy*.7);CHECK(quarterEnergy<energy*1.2);
#else
 SKIP_TEST("Windows device fixture required");
#endif
}
TEST_SUITE_END

TEST_SUITE(FroxelVolumeGpu)
TEST_CASE(real_main_view_grid_preserves_optics_and_local_medium_with_bounded_allocation) {
#ifdef _WIN32
 const auto* backend=std::getenv("AY_EMITTER_GPU_TEST");if(!backend||!*backend)SKIP_TEST("Isolated real-device acceptance required");
 FixtureEmitterGpuFixture f;const bool initialized=f.initialize(backend);CHECK(initialized);if(!initialized)return;
 using namespace ayt::render;
 PerformanceLight lamp;lamp.id=1;lamp.light=Light::spot({-.5f,0,-2},{0,0,1},10,4,.95f,.8f,{1,0,0});lamp.apertureRadius=.1f;
 VolumetricSettings fog;fog.enabled=true;fog.density=.1f;fog.scattering=1;fog.anisotropy=0;fog.steps=64;fog.debugView=2;fog.maxDistance=10;fog.froxelTileSize=4;fog.froxelSlices=64;fog.froxelMaxCells=65536;
 for(int mode=0;mode<3;++mode){
  if(mode==1){fog.local=true;fog.center={-.3f,0,-1};fog.halfExtent={2,2,2};fog.noiseStrength=.4f;fog.noiseTime=3;}
  if(mode==2){lamp.prismCount=2;lamp.prismAngle=.15f;lamp.pattern=LightPattern::Stripes;}
  fog.froxel=false;const auto ray=f.sampleLight(lamp,true,1,&fog);
  fog.froxel=true;const auto grid=f.sampleLight(lamp,true,1,&fog);const auto stats=f.renderer.getFrameStats().volumetric;
  const auto reference=emitterRedEnergy(ray),actual=emitterRedEnergy(grid);
  std::fprintf(stderr,"[Froxel main] mode=%d ray=%.0f grid=%.0f cells=%u\n",mode,reference,actual,stats.froxelCells);
  CHECK(reference>500);CHECK(actual>reference*.65);CHECK(actual<reference*1.35);
  CHECK(stats.froxel);CHECK(stats.depthSlices==64);CHECK(stats.froxelCells>0);CHECK(stats.froxelCells<=fog.froxelMaxCells);
 }
#else
 SKIP_TEST("Windows device fixture required");
#endif
}
TEST_SUITE_END

TEST_SUITE(FroxelHistoryGpu)
TEST_CASE(main_volume_history_is_independent_stable_and_dark_on_flash_off) {
#ifdef _WIN32
 const auto* backend=std::getenv("AY_EMITTER_GPU_TEST");if(!backend||!*backend)SKIP_TEST("Isolated real-device acceptance required");
 FixtureEmitterGpuFixture f;const bool initialized=f.initialize(backend);CHECK(initialized);if(!initialized)return;
 using namespace ayt::render;
 PerformanceLight lamp;lamp.id=1;lamp.light=Light::spot({-.5f,0,-2},{0,0,1},10,4,.95f,.8f,{1,0,0});lamp.apertureRadius=.1f;
 VolumetricSettings fog;fog.enabled=true;fog.froxel=true;fog.froxelTileSize=4;fog.froxelSlices=32;fog.maxDistance=10;fog.density=.1f;fog.scattering=1;fog.anisotropy=0;fog.debugView=2;
 const auto original=f.sampleLight(lamp,true,1,&fog);CHECK(!f.renderer.getFrameStats().volumetric.historyUsed);
 fog.froxelHistory=true;const auto stable=f.sampleLight(lamp,true,1,&fog);CHECK(f.renderer.getFrameStats().volumetric.historyUsed);
 unsigned difference=0;for(size_t i=0;i<original.size();++i)difference+=unsigned(std::abs(int(original[i])-int(stable[i])));CHECK(difference<64);
 f.renderer.resetVolumetricHistory();fog.froxelSlices=64;const auto resized=f.sampleLight(lamp,true,1,&fog);CHECK(f.renderer.getFrameStats().volumetric.depthSlices==64);CHECK(f.renderer.getFrameStats().volumetric.historyUsed);CHECK(emitterRedEnergy(resized)>1000);
 lamp.light.intensity=0;const auto dark=f.sampleLight(lamp,true,1,&fog);CHECK(emitterRedEnergy(dark)==0);
 fog.froxelHistory=false;f.sampleLight(lamp,true,1,&fog);CHECK(!f.renderer.getFrameStats().volumetric.historyUsed);
 std::fprintf(stderr,"[Froxel history] identity difference=%u flash-off=%.0f\n",difference,emitterRedEnergy(dark));
#else
 SKIP_TEST("Windows device fixture required");
#endif
}
TEST_SUITE_END

TEST_SUITE(FixtureHousingBatchGpu)
TEST_CASE(grouped_housings_instance_without_changing_opaque_pixels) {
#ifdef _WIN32
 const auto* backend=std::getenv("AY_EMITTER_GPU_TEST");if(!backend||!*backend)SKIP_TEST("Isolated real-device acceptance required");
 FixtureEmitterGpuFixture f;const bool initialized=f.initialize(backend);CHECK(initialized);if(!initialized)return;
 f.renderer.setDebugOverlayEnabled(true);f.renderer.setDebugOverlaySuppressed(true);
 f.renderer.setAmbientStrength(1);f.renderer.setPostProcessExposure(8);f.renderer.setPostProcessBloomStrength(0);
 std::vector<ayt::render::PerformanceLight> lights;
 for(int i=0;i<16;++i){ayt::render::PerformanceLight p;p.id=uint32_t(i+1);p.light=ayt::render::Light::spot({(i%4-1.5f)*.4f,(i/4-1.5f)*.4f,0},ayt::math::FVector3((i%4-1.5f)*.1f,(i/4-1.5f)*.1f,-1).normalize(),10,0,.95f,.8f,{1,1,1});p.apertureRadius=.1f;lights.push_back(p);}
 const auto render=[&](bool instanced){
  f.renderer.setRigidInstancingEnabled(instanced);ayt::render::FixtureHousingSettings settings;settings.shadeLeaves=true;settings.leafAngle=.2f;
  ayt::render::RenderScene scene;CHECK(f.housings.append(f.renderer,scene,lights,settings));CHECK(scene.items().size()==96);
  for(int i=0;i<6;++i){f.renderer.beginFrame({0,0,0,1});f.renderer.render(scene);f.renderer.endFrame();}
  const auto stats=f.renderer.getFrameStats();const auto color=bgfx::TextureHandle{ayt::render::detail::CameraViewsTestAccess::finalColor(f.renderer)};CHECK(bgfx::isValid(color));std::array<uint8_t,64*64*4> pixels{};
  if(bgfx::isValid(color)){bgfx::blit(112,f.readback,0,0,color);const auto ready=bgfx::readTexture(f.readback,pixels.data());auto* adapter=ayt::render::detail::CameraViewsTestAccess::adapter(f.renderer);for(int i=0;i<120&&adapter->gpuFrameCounter()<ready;++i)f.renderer.endFrame();CHECK(adapter->gpuFrameCounter()>=ready);}
  return std::pair{pixels,stats};
 };
 const auto [individual,baseline]=render(false);const auto [batched,optimized]=render(true);
 const double energy=emitterRedEnergy(individual);double difference=0;for(size_t i=0;i<individual.size();i+=4)for(size_t c=0;c<3;++c)difference+=std::abs(int(individual[i+c])-int(batched[i+c]));
 std::fprintf(stderr,"[Housing batch] individual=%u grouped=%u objects=%u energy=%.0f difference=%.0f\n",baseline.backendDrawCalls,optimized.backendDrawCalls,optimized.instancedObjects,energy,difference);
 double viewGpu=0;for(const auto& pass:optimized.passes)viewGpu+=pass.gpuTimeMs;
 CHECK(viewGpu>0);CHECK(optimized.gpuFrameNumber>0);
 CHECK(energy>500);CHECK(baseline.instancedDrawCalls==0);CHECK(optimized.instancedDrawCalls>=3);CHECK(optimized.instancedObjects>=96);CHECK(optimized.backendDrawCalls<baseline.backendDrawCalls/2);CHECK(difference<energy*.02+30);
#else
 SKIP_TEST("Windows device fixture required");
#endif
}
TEST_SUITE_END

TEST_SUITE(FroxelContinuityGpu)
TEST_CASE(first_transition_frame_preserves_current_dark_and_rejects_camera_cuts)
{
#ifdef _WIN32
    const char* backend=std::getenv("AY_EMITTER_GPU_TEST");
    if(!backend || !*backend)SKIP_TEST("Requires isolated AY_EMITTER_GPU_TEST=d3d11/d3d12");
    if(std::string(backend)!="d3d11" && std::string(backend)!="d3d12")
        SKIP_TEST("Choose an actual D3D backend explicitly");
    using namespace ayt::render;
    using namespace ayt::render::detail;
    constexpr size_t frameCount=13,runCount=2;
    struct Slot {
        bgfx::TextureHandle staging=BGFX_INVALID_HANDLE;
        std::array<uint8_t,64*64*4> pixels{};
        VolumetricFrameStats volume;
        uint32_t submitted=0,ready=0,volumeDraws=0;
    };
    struct ContinuousFixture {
        // Destruction order is intentional: host shuts down the GPU before
        // the arrays become invalid, including a readback-timeout exception.
        std::array<Slot,frameCount*runCount> slots;
        FixtureEmitterGpuFixture host;
        ~ContinuousFixture(){
            if(host.renderer.isInitialized())
                for(auto& slot:slots)if(bgfx::isValid(slot.staging))bgfx::destroy(slot.staging);
        }
    };
    auto storage=std::make_unique<ContinuousFixture>();
    auto& f=*storage;
    const bool initialized=f.host.initialize(backend);CHECK(initialized);if(!initialized)return;
    auto& renderer=f.host.renderer;
    auto* adapter=CameraViewsTestAccess::adapter(renderer);CHECK(adapter!=nullptr);if(!adapter)return;
    if(bgfx::getRendererType()!=(std::string(backend)=="d3d12"
        ?bgfx::RendererType::Direct3D12:bgfx::RendererType::Direct3D11))
        throw std::runtime_error("Froxel continuity fixture backend mismatch");
    if(!(bgfx::getCaps()->formats[bgfx::TextureFormat::RGBA32F]&BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER))
        throw std::runtime_error("Froxel continuity requires the actual RGBA32F path");
    // Capture after the main chain. This host does not submit HUD or UI at view 255.
    constexpr bgfx::ViewId fixtureCopyView=255;
    renderer.setDebugOverlayEnabled(false);renderer.setDebugOverlaySuppressed(true);
    const auto readRank=std::find(kRenderViewRemap.begin(),kRenderViewRemap.end(),fixtureCopyView);
    CHECK(readRank==kRenderViewRemap.end()-1);
    for(const auto& mainView:kOrderedRenderViews)
        CHECK(std::find(kRenderViewRemap.begin(),kRenderViewRemap.end(),mainView.view)<readRank);
    for(auto& slot:f.slots){
        slot.pixels.fill(0xcd);
        slot.staging=bgfx::createTexture2D(64,64,false,1,bgfx::TextureFormat::RGBA8,
            BGFX_TEXTURE_READ_BACK|BGFX_TEXTURE_BLIT_DST);
        CHECK(bgfx::isValid(slot.staging));
        if(!bgfx::isValid(slot.staging))throw std::runtime_error("Froxel continuity staging allocation failed");
    }
    renderer.setPostProcessGamma(1);renderer.setPostProcessExposure(1);
    renderer.setAutoExposureEnabled(false);renderer.setPostProcessBloomStrength(0);
    renderer.setMaterialColor(f.host.black,"baseColor",1,1,1,1);
    RenderScene scene;
    scene.add(f.host.cube,f.host.black,ayt::math::scale(1.f,1.f,.1f));
    VolumetricSettings fog;
    fog.enabled=true;fog.froxel=true;fog.froxelTileSize=4;fog.froxelSlices=32;
    fog.froxelMaxCells=65536;fog.maxDistance=10;fog.density=.1f;fog.scattering=1;
    fog.anisotropy=0;fog.debugView=2;fog.noiseStrength=0;fog.noiseTime=0;
    fog.froxelHistoryWeight=.85f;
    PerformanceLight lamp;
    lamp.id=1;lamp.light=Light::spot({-.5f,0,-2},{0,0,1},10,4,.95f,.8f,{1,0,0});
    lamp.apertureRadius=.1f;
    // 0 cold, 1/2 stationary, 3 small translation, 4 threshold cut, 5 stable,
    // 6 explicit camera cut at unchanged pose, 7 return cut, 8 stable,
    // 9 explicit volume reset at unchanged pose, 10 stable, 11 off, 12 on.
    const std::array<float,frameCount> cameraX={0,0,0,.1f,5.1f,5.1f,5.1f,0,0,0,0,0,0};
    const std::array<bool,frameCount> expectedReuse={false,true,true,true,false,true,false,false,true,false,true,true,true};
    const std::array<const char*,frameCount> label={"cold","none1","none2","small-move","threshold-cut",
        "cut-stable","notify-cut","return-cut","return-stable","explicit-reset","reset-stable","first-off","first-on"};
    // initialize() can advance bgfx internally before the adapter's first
    // recorded frame. Normalize that counter without rendering a scene or
    // priming the volume/history; frame 0 still tests the first activation.
    renderer.endFrame();
    for(size_t run=0;run<runCount;++run){
        fog.froxelHistory=run!=0;
        renderer.resetVolumetricHistory();
        for(size_t frame=0;frame<frameCount;++frame){
            renderer.setVolumetricSettings(fog);
            lamp.light.intensity=frame==11?0.f:4.f;
            const bool lightsReady=renderer.setPerformanceLights({&lamp,1});CHECK(lightsReady);
            if(!lightsReady)throw std::runtime_error("Froxel continuity light packet rejected");
            renderer.setMainCameraLookAtPerspective({cameraX[frame],0,-3},{cameraX[frame],0,0},{0,1,0},50,1,.1f,100);
            if(frame==6)renderer.notifyCameraCut();
            if(frame==9)renderer.resetVolumetricHistory();
            auto& slot=f.slots[run*frameCount+frame];
            slot.submitted=adapter->gpuFrameCounter();
            if(frame)CHECK(slot.submitted==f.slots[run*frameCount+frame-1].submitted+1);
            renderer.beginFrame({0,0,0,1});renderer.render(scene);
            slot.volume=renderer.getFrameStats().volumetric;
            slot.volumeDraws=renderer.performanceLightStats().volumeDraws;
            const bgfx::TextureHandle color{CameraViewsTestAccess::finalColor(renderer)};
            CHECK(bgfx::isValid(color));
            if(!bgfx::isValid(color))throw std::runtime_error("Froxel continuity has no current output");
            bgfx::blit(fixtureCopyView,slot.staging,0,0,color);
            renderer.endFrame();
            // No extra frame or readback wait is allowed inside the sequence.
        }
    }
    // Each staging texture owns exactly one immutable frame snapshot. Match
    // Renderer::advanceCameraReadbacks: request CPU read only in a later bgfx
    // frame than the blit, then consume only after the reported ready frame.
    // No read command or wait changes the 26-frame sequence above.
    uint32_t latestReady=0;
    for(auto& slot:f.slots){
        if(adapter->gpuFrameCounter()<=slot.submitted)
            throw std::runtime_error("Froxel continuity staging copy was not submitted");
        slot.ready=bgfx::readTexture(slot.staging,slot.pixels.data());
        if(slot.ready==UINT32_MAX)
            throw std::runtime_error("Froxel continuity read request failed");
        latestReady=std::max(latestReady,slot.ready);
    }
    for(int i=0;i<120 && adapter->gpuFrameCounter()<=latestReady;++i)renderer.endFrame();
    if(adapter->gpuFrameCounter()<=latestReady){
        CHECK(false);
        throw std::runtime_error("Froxel continuity GPU readback timed out");
    }
    const auto energy=[](const auto& pixels){
        uint64_t sum=0;for(size_t p=0;p<pixels.size();p+=4)sum+=pixels[p];return sum;
    };
    for(size_t frame=0;frame<frameCount;++frame){
        const auto& baseline=f.slots[frame];const auto& temporal=f.slots[frameCount+frame];
        for(const auto* slot:{&baseline,&temporal}){
            CHECK(slot->volume.froxel);CHECK(slot->volume.depthSlices==32);
            CHECK(slot->volume.integrationWidth==16);CHECK(slot->volume.integrationHeight==16);
            CHECK(slot->volume.froxelCells==8192u);
        }
        CHECK(!baseline.volume.historyUsed);
        CHECK(temporal.volume.historyUsed==expectedReuse[frame]);
        unsigned maxDifference=0;uint64_t sumDifference=0;
        for(size_t p=0;p<baseline.pixels.size();p+=4)for(size_t c=0;c<3;++c){
            const auto error=unsigned(std::abs(int(baseline.pixels[p+c])-int(temporal.pixels[p+c])));
            maxDifference=std::max(maxDifference,error);sumDifference+=error;
        }
        std::fprintf(stderr,"[Froxel continuity] frame=%zu label=%s history=%d cells=%u draws=%u energy=%llu reference=%llu maxDiff=%u sumDiff=%llu\n",
            frame,label[frame],int(temporal.volume.historyUsed),temporal.volume.froxelCells,temporal.volumeDraws,
            static_cast<unsigned long long>(energy(temporal.pixels)),static_cast<unsigned long long>(energy(baseline.pixels)),
            maxDifference,static_cast<unsigned long long>(sumDifference));
        if(!expectedReuse[frame] || frame==12)CHECK(maxDifference<=1u);
        if(frame==1 || frame==2)CHECK(sumDifference<64u); // Existing identity bound.
        if(frame==0 || frame==8 || frame==10 || frame==12){
            CHECK(energy(baseline.pixels)>1000u);CHECK(energy(temporal.pixels)>1000u);
        }
        if(frame==11){
            // Entire radiance is analytically zero on the FIRST off frame.
            // Require the real froxel path above even when light draws are 0.
            for(const auto* slot:{&baseline,&temporal}){
                size_t nonzeroChannels=0;unsigned maximum=0;
                for(size_t p=0;p<slot->pixels.size();p+=4)for(size_t c=0;c<3;++c){
                    nonzeroChannels+=slot->pixels[p+c]!=0;
                    maximum=std::max(maximum,unsigned(slot->pixels[p+c]));
                }
                std::fprintf(stderr,"[Froxel first-off] history=%d nonzeroChannels=%zu max=%u\n",
                    int(slot->volume.historyUsed),nonzeroChannels,maximum);
                CHECK(nonzeroChannels==0u); // Same exact zero oracle, bounded diagnostics.
            }
        }
        // Small movement's visual delta is diagnostic only. A separate
        // geometric atlas oracle is needed before imposing a quality bound.
    }
#else
    SKIP_TEST("Windows D3D device required");
#endif
}
TEST_SUITE_END

TEST_SUITE(FinalLdrAgeGpu)
TEST_CASE(consecutive_emissive_frames_compare_blit_views_and_production_screenshot)
{
#ifdef _WIN32
    const char* backend=std::getenv("AY_EMITTER_GPU_TEST");
    const char* output=std::getenv("AY_FRAME_AGE_GPU_OUTPUT");
    if(!backend || !output)SKIP_TEST("Requires explicit native backend and new frame-age evidence directory");
    if(std::string(backend)!="d3d11" && std::string(backend)!="d3d12")
        SKIP_TEST("Choose AY_EMITTER_GPU_TEST=d3d11/d3d12");
    using namespace ayt::render;
    using namespace ayt::render::detail;
    constexpr uint16_t side=64;
    struct Copy {
        bgfx::TextureHandle staging=BGFX_INVALID_HANDLE;
        std::array<uint8_t,side*side*4> pixels{};
        uint32_t copyFrame=0,ready=UINT32_MAX;
        uint16_t source=UINT16_MAX;
    };
    struct Storage {
        std::array<Copy,4> copies; // Must survive host's explicit shutdown.
        FixtureEmitterGpuFixture host;
        ~Storage(){if(host.renderer.isInitialized())
            for(auto& c:copies)if(bgfx::isValid(c.staging))bgfx::destroy(c.staging);}
    };
    const auto require=[](bool okay,const char* why){if(!okay)throw std::runtime_error(why);};
    const std::filesystem::path folder=std::filesystem::u8path(output);
    require(!std::filesystem::exists(folder),"Preserve prior frame-age evidence; output already exists");
    std::filesystem::create_directories(folder);
    std::ofstream manifest(folder/"frames.txt");require(bool(manifest),"Cannot write frame-age manifest");
    manifest<<"backend="<<backend<<"\nsize=64x64 RGBA8\nwarm=B,B,B\nframe0=R frame1=G\n";
    auto storage=std::make_unique<Storage>();auto& f=*storage;
    require(f.host.initialize(backend),"Frame-age fixture initialization failed");
    auto& r=f.host.renderer;auto* adapter=CameraViewsTestAccess::adapter(r);require(adapter,"Adapter unavailable");
    require(bgfx::getRendererType()==(std::string(backend)=="d3d12"
        ?bgfx::RendererType::Direct3D12:bgfx::RendererType::Direct3D11),"Requested backend not active");
    // Reuse the same Deferred host as Froxel, with no temporal image effect,
    // UI/HUD, light emission, or color mixing. Positive-density Froxel still
    // executes its high-id views; attenuation preserves pure channel identity.
    r.setDebugOverlayEnabled(false);r.setDebugOverlaySuppressed(true);
    r.setShadowsEnabled(false);r.setTaaEnabled(false);r.setFxaaEnabled(false);r.setSmaaEnabled(false);
    r.setPostProcessGamma(1);r.setPostProcessExposure(1);r.setAutoExposureEnabled(false);r.setPostProcessBloomStrength(0);
    r.setMaterialColor(f.host.black,"baseColor",0,0,0,1);
    RenderScene scene;scene.add(f.host.cube,f.host.black,ayt::math::scale(20.f,20.f,.1f));
    VolumetricSettings fog;fog.enabled=true;fog.froxel=true;fog.froxelHistory=false;
    fog.froxelTileSize=4;fog.froxelSlices=32;fog.froxelMaxCells=65536;
    fog.density=.1f;fog.scattering=0;fog.maxDistance=10;fog.noiseStrength=0;fog.debugView=0;r.setVolumetricSettings(fog);
    for(auto& copy:f.copies){
        copy.pixels.fill(0xcd);copy.staging=bgfx::createTexture2D(side,side,false,1,bgfx::TextureFormat::RGBA8,
            BGFX_TEXTURE_READ_BACK|BGFX_TEXTURE_BLIT_DST);
        require(bgfx::isValid(copy.staging),"Frame-age staging allocation failed");
    }
    for(bgfx::ViewId view:{bgfx::ViewId(15),bgfx::ViewId(16),bgfx::ViewId(112),bgfx::ViewId(241),bgfx::ViewId(242),bgfx::ViewId(255)})
        manifest<<"view="<<view<<" rank="<<std::distance(kRenderViewRemap.begin(),
            std::find(kRenderViewRemap.begin(),kRenderViewRemap.end(),view))<<'\n';
    r.setMaterialColor(f.host.black,"emissive",0,0,.6f,0);
    for(int warm=0;warm<3;++warm){r.beginFrame({0,0,0,1});r.render(scene);r.endFrame();}
    for(int frame=0;frame<2;++frame){
        r.setMaterialColor(f.host.black,"emissive",frame==0?.6f:0,frame==1?.6f:0,0,0);
        r.beginFrame({0,0,0,1});r.render(scene);
        require(r.getFrameStats().volumetric.froxel,"Frame-age probe did not execute the high-id Froxel path");
        const bgfx::TextureHandle source{CameraViewsTestAccess::finalColor(r)};
        require(bgfx::isValid(source),"Current FinalLdrColor invalid");
        for(int route=0;route<2;++route){
            auto& copy=f.copies[frame*2+route];copy.source=source.idx;copy.copyFrame=adapter->gpuFrameCounter();
            // Diagnostic-only use of 255 in this host without UI/HUD.
            bgfx::blit(route==0?bgfx::ViewId(112):bgfx::ViewId(255),copy.staging,0,0,source);
            manifest<<"frame="<<frame<<" route="<<(route==0?112:255)<<" copyFrame="<<copy.copyFrame
                <<" source="<<copy.source<<" staging="<<copy.staging.idx<<'\n';
        }
        require(r.captureScreenshot((folder/(frame==0?"frame-0-R.png":"frame-1-G.png")).string()),
            "Production screenshot request rejected");
        r.endFrame(); // Exactly one submission; no waits between R and G.
    }
    uint32_t latest=0;
    for(auto& copy:f.copies){
        require(adapter->gpuFrameCounter()>copy.copyFrame,"Copy frame not submitted");
        copy.ready=bgfx::readTexture(copy.staging,copy.pixels.data());
        require(copy.ready!=UINT32_MAX,"Frame-age CPU read request failed");latest=std::max(latest,copy.ready);
    }
    for(int poll=0;poll<120 && adapter->gpuFrameCounter()<=latest;++poll)r.endFrame();
    require(adapter->gpuFrameCounter()>latest,"Frame-age readback timeout");
    for(int frame=0;frame<2;++frame)for(int route=0;route<2;++route){
        const auto name="frame-"+std::to_string(frame)+(route==0?"-blit112.rgba8":"-blit255.rgba8");
        const auto& copy=f.copies[frame*2+route];std::ofstream bytes(folder/name,std::ios::binary);
        bytes.write(reinterpret_cast<const char*>(copy.pixels.data()),copy.pixels.size());
        require(bool(bytes),"Could not preserve frame-age staging pixels");
        manifest<<name<<" ready="<<copy.ready<<" consumedAt="<<adapter->gpuFrameCounter()<<'\n';
    }
    for(int poll=0;poll<120;++poll){
        if(std::filesystem::exists(folder/"frame-0-R.png")&&std::filesystem::exists(folder/"frame-1-G.png"))break;
        r.endFrame();
    }
    const auto colorLabel=[](const uint8_t* p){
        for(int c=0;c<3;++c)if(p[c]>32 && p[c]>p[(c+1)%3]+16 && p[c]>p[(c+2)%3]+16)return "RGB"[c];
        return '?';
    };
    const auto inspect=[&](const char* route,int frame,const uint8_t* pixels,uint32_t width,uint32_t height){
        const auto center=(size_t(height/2)*width+width/2)*4;uint64_t sums[3]{};
        for(size_t p=0;p<size_t(width)*height*4;p+=4)for(size_t c=0;c<3;++c)sums[c]+=pixels[p+c];
        const char actual=colorLabel(pixels+center);
        std::fprintf(stderr,"[Frame age] route=%s frame=%d expected=%c actual=%c center=%u,%u,%u,%u energy=%llu,%llu,%llu\n",
            route,frame,"RG"[frame],actual,pixels[center],pixels[center+1],pixels[center+2],pixels[center+3],
            (unsigned long long)sums[0],(unsigned long long)sums[1],(unsigned long long)sums[2]);
        manifest<<"result route="<<route<<" frame="<<frame<<" expected="<<"RG"[frame]<<" actual="<<actual<<'\n';
        return actual=="RG"[frame];
    };
    std::array<std::array<bool,3>,2> current{};
    for(int frame=0;frame<2;++frame){
        current[frame][0]=inspect("blit112",frame,f.copies[frame*2].pixels.data(),side,side);
        current[frame][1]=inspect("blit255",frame,f.copies[frame*2+1].pixels.data(),side,side);
        const auto screenshot=decodeImageFile((folder/(frame==0?"frame-0-R.png":"frame-1-G.png")).string());
        if(screenshot.isValid())current[frame][2]=inspect("screenshot",frame,screenshot.rgba8.data(),screenshot.width,screenshot.height);
        else {manifest<<"result route=screenshot frame="<<frame<<" missing-or-invalid\n";CHECK(false);}
    }
    manifest.flush(); // Preserve all diagnostic observations before assertions.
    for(int frame=0;frame<2;++frame){
        CHECK(current[frame][0]); // Current FinalLdr copy through existing view 112.
        CHECK(current[frame][1]); // Independent numeric-last view control.
        CHECK(current[frame][2]); // Production backbuffer callback control.
    }
#else
    SKIP_TEST("Windows native GPU required");
#endif
}
TEST_SUITE_END

// The renderer owns the storage for the public request and polling path.
namespace {
void verifyProductionCameraReadbackAge(int mainMode)
{
#ifdef _WIN32
    using namespace ayt::render;
    using namespace ayt::render::detail;
    const char* backend=std::getenv("AY_EMITTER_GPU_TEST");
    const char* outputRoot=std::getenv("AY_CAMERA_READBACK_AGE_OUTPUT");
    if(!backend || !outputRoot)SKIP_TEST("Requires native backend and new camera-readback evidence directory");
    if(std::string(backend)!="d3d11" && std::string(backend)!="d3d12")
        SKIP_TEST("Choose AY_EMITTER_GPU_TEST=d3d11/d3d12");
    const char* mode=mainMode==0?"camera-only":mainMode==1?"mixed-main-no-fog":"mixed-main-froxel";
    const auto require=[](bool okay,const char* why){if(!okay)throw std::runtime_error(why);};
    const auto directory=std::filesystem::u8path(outputRoot)/mode;
    require(!std::filesystem::exists(directory),"Preserve prior camera-readback evidence; case directory exists");
    std::filesystem::create_directories(directory);
    std::ofstream manifest(directory/"requests.txt");require(bool(manifest),"Cannot write request manifest");
    manifest<<"backend="<<backend<<" mode="<<mode<<"\nsize=64x64 RGBA8\nwarm=K,K,K\nmeasured=R,G,B\n";
    FixtureEmitterGpuFixture f;
    require(f.initialize(backend),"Camera-readback fixture initialization failed");
    auto& r=f.renderer;auto* adapter=CameraViewsTestAccess::adapter(r);
    require(adapter,"Camera-readback adapter unavailable");
    require(bgfx::getRendererType()==(std::string(backend)=="d3d12"
        ?bgfx::RendererType::Direct3D12:bgfx::RendererType::Direct3D11),"Requested backend not active");
    r.setDebugOverlayEnabled(false);r.setDebugOverlaySuppressed(true);
    r.setShadowsEnabled(false);r.setTaaEnabled(false);r.setFxaaEnabled(false);r.setSmaaEnabled(false);
    r.setPostProcessGamma(1);r.setPostProcessExposure(1);r.setAutoExposureEnabled(false);r.setPostProcessBloomStrength(0);
    r.setMaterialColor(f.black,"baseColor",0,0,0,1);
    r.setMaterialColor(f.black,"emissive",0,0,0,0);
    RenderScene mainScene;mainScene.add(f.cube,f.black,ayt::math::scale(20.f,20.f,.1f));
    VolumetricSettings fog;fog.enabled=mainMode==2;fog.froxel=true;fog.froxelHistory=false;
    fog.froxelTileSize=4;fog.froxelSlices=32;fog.froxelMaxCells=65536;
    fog.density=.1f;fog.scattering=0;fog.maxDistance=10;fog.noiseStrength=0;fog.debugView=0;
    r.setVolumetricSettings(fog);

    // The public empty-scene clear contract is the color oracle. It avoids
    // materials, shader parameter propagation, tone mapping and geometry edges
    // in the output under test. Main-only Froxel is a scheduling perturbation.
    RenderScene cameraScene;
    const auto output=r.createCameraOutput(64,64);require(output.id!=0,"Camera output acquisition failed");
    CameraRenderView camera;camera.id=15;camera.scene=&cameraScene;camera.output=output;
    camera.width=camera.height=64;camera.clearRgba=0x000000ffu;
    camera.position={0,0,-3};camera.view=ayt::math::lh::lookAt({0,0,-3},{0,0,0},{0,1,0});
    camera.projection=ayt::math::lh::perspective(ayt::math::radians(50.f),1,.1f,100);
    const auto submit=[&](uint32_t clear){
        camera.clearRgba=clear;r.beginFrame({0,0,0,1});
        if(mainMode!=0){
            r.render(mainScene);
            const auto& volume=r.getFrameStats().volumetric;
            require(volume.froxel==(mainMode==2),"Unexpected actual main Froxel path");
        }
        require(r.renderViews(std::array{camera}),"Public camera batch rejected");
    };
    for(int warm=0;warm<3;++warm){submit(0x000000ffu);r.endFrame();}

    constexpr std::array<uint32_t,3> colors{0xff0000ffu,0x00ff00ffu,0x0000ffffu};
    constexpr std::array<std::array<uint8_t,4>,3> expected{{{255,0,0,255},{0,255,0,255},{0,0,255,255}}};
    std::array<CameraReadbackHandle,3> tickets{};
    std::array<uint32_t,3> submissionFrames{};
    for(size_t index=0;index<tickets.size();++index){
        submit(colors[index]);
        submissionFrames[index]=adapter->gpuFrameCounter();
        tickets[index]=r.requestCameraOutputReadback(output);
        manifest<<"request="<<index<<" expected="<<"RGB"[index]<<" ticket="<<tickets[index].id
            <<" output="<<output.id<<" submittedFrame="<<submissionFrames[index]
            <<" clearRgba="<<std::hex<<colors[index]<<std::dec<<'\n';manifest.flush();
        require(tickets[index].id!=0,"Production readback request rejected below documented three-request limit");
        if(index)require(tickets[index].id!=tickets[index-1].id,"Readback ticket identity reused");
        r.endFrame(); // No polling, waits, extra submissions, or index shifts.
    }
    require(submissionFrames[1]==submissionFrames[0]+1 && submissionFrames[2]==submissionFrames[1]+1,
        "Measured production requests were not in adjacent submitted frames");

    std::array<CameraReadbackFrame,3> frames;
    std::array<bool,3> completed{};
    // Reverse polling deliberately proves ticket association is independent
    // of consumption order. Renderer keeps pending CPU destinations alive.
    for(int poll=0;poll<120;++poll){
        for(size_t reverse=0;reverse<tickets.size();++reverse){
            const size_t index=tickets.size()-1-reverse;if(completed[index])continue;
            const auto status=r.pollCameraOutputReadback(tickets[index],frames[index]);
            if(status==CameraReadbackStatus::Invalid){
                manifest<<"invalid ticket="<<tickets[index].id<<" polledFrame="<<adapter->gpuFrameCounter()<<'\n';
                manifest.flush();throw std::runtime_error("Production readback became invalid");
            }
            if(status==CameraReadbackStatus::Ready){
                completed[index]=true;
                manifest<<"ready ticket="<<tickets[index].id<<" polledFrame="<<adapter->gpuFrameCounter()
                    <<" width="<<frames[index].width<<" height="<<frames[index].height
                    <<" bytes="<<frames[index].pixels.size()<<" originBottomLeft="<<frames[index].originBottomLeft<<'\n';
                std::ofstream bytes(directory/("request-"+std::to_string(index)+"-"+"RGB"[index]+".rgba8"),std::ios::binary);
                bytes.write(reinterpret_cast<const char*>(frames[index].pixels.data()),frames[index].pixels.size());
                require(bool(bytes),"Could not preserve production readback pixels");manifest.flush();
            }
        }
        if(std::all_of(completed.begin(),completed.end(),[](bool value){return value;}))break;
        r.beginFrame();r.endFrame();
    }
    require(std::all_of(completed.begin(),completed.end(),[](bool value){return value;}),
        "Production camera readback timed out; fixture shutdown retains pending destinations");
    std::array<unsigned,3> maxErrors{};
    for(size_t index=0;index<frames.size();++index){
        const auto& frame=frames[index];
        require(frame.width==64 && frame.height==64 && frame.pixels.size()==64*64*4,
            "Production readback dimensions differ from acquired output");
        size_t mismatchedChannels=0;uint64_t energy[3]{};
        for(size_t offset=0;offset<frame.pixels.size();offset+=4)for(size_t c=0;c<4;++c){
            const unsigned error=unsigned(std::abs(int(frame.pixels[offset+c])-int(expected[index][c])));
            maxErrors[index]=std::max(maxErrors[index],error);mismatchedChannels+=error!=0;
            if(c<3)energy[c]+=frame.pixels[offset+c];
        }
        const auto* center=frame.pixels.data()+(32*64+32)*4;
        std::fprintf(stderr,"[Production camera age] mode=%s request=%zu ticket=%llu submitted=%u expected=%c center=%u,%u,%u,%u maxError=%u mismatchedChannels=%zu energy=%llu,%llu,%llu\n",
            mode,index,(unsigned long long)tickets[index].id,submissionFrames[index],"RGB"[index],
            center[0],center[1],center[2],center[3],maxErrors[index],mismatchedChannels,
            (unsigned long long)energy[0],(unsigned long long)energy[1],(unsigned long long)energy[2]);
        manifest<<"result request="<<index<<" ticket="<<tickets[index].id<<" center="
            <<unsigned(center[0])<<','<<unsigned(center[1])<<','<<unsigned(center[2])<<','<<unsigned(center[3])
            <<" maxError="<<maxErrors[index]<<" mismatchedChannels="<<mismatchedChannels<<'\n';
    }
    manifest.flush(); // All artifacts and observations precede product checks.
    for(auto error:maxErrors)CHECK(error==0u);
    r.destroyCameraOutput(output);
#else
    (void)mainMode;SKIP_TEST("Windows native GPU required");
#endif
}
}
TEST_SUITE(CameraReadbackAgeGpu)
TEST_CASE(camera_only_three_adjacent_requests_preserve_frame_identity){verifyProductionCameraReadbackAge(0);}
TEST_CASE(main_without_fog_three_adjacent_requests_preserve_frame_identity){verifyProductionCameraReadbackAge(1);}
TEST_CASE(main_froxel_three_adjacent_requests_preserve_frame_identity){verifyProductionCameraReadbackAge(2);}
TEST_SUITE_END

TEST_SUITE(ResizeScreenshotGpu)
TEST_CASE(first_resized_window_frame_and_adjacent_frame_keep_dimensions_and_color_identity)
{
#ifdef _WIN32
    const char* backend=std::getenv("AY_EMITTER_GPU_TEST");
    const char* output=std::getenv("AY_RESIZE_SCREENSHOT_OUTPUT");
    if(!backend || !output)SKIP_TEST("Requires native backend and new resize-screenshot evidence directory");
    if(std::string(backend)!="d3d11" && std::string(backend)!="d3d12")
        SKIP_TEST("Choose AY_EMITTER_GPU_TEST=d3d11/d3d12");
    using namespace ayt::render;
    using namespace ayt::render::detail;
    const auto require=[](bool okay,const char* why){if(!okay)throw std::runtime_error(why);};
    const std::filesystem::path folder=std::filesystem::u8path(output);
    require(!std::filesystem::exists(folder),"Preserve prior screenshot evidence; output already exists");
    std::filesystem::create_directories(folder);
    std::ofstream manifest(folder/"requests.txt");require(bool(manifest),"Cannot write screenshot manifest");
    manifest<<"backend="<<backend<<"\nold=64x64 B,B,B\nrequestedClient=256x192\nfirst=R next=G\n";
    FixtureEmitterGpuFixture f;require(f.initialize(backend),"Resize screenshot initialization failed");
    auto& r=f.renderer;auto* adapter=CameraViewsTestAccess::adapter(r);require(adapter,"Adapter unavailable");
    require(bgfx::getRendererType()==(std::string(backend)=="d3d12"
        ?bgfx::RendererType::Direct3D12:bgfx::RendererType::Direct3D11),"Requested backend not active");
    r.setDebugOverlayEnabled(false);r.setDebugOverlaySuppressed(true);
    r.setShadowsEnabled(false);r.setTaaEnabled(false);r.setFxaaEnabled(false);r.setSmaaEnabled(false);
    r.setPostProcessGamma(1);r.setPostProcessExposure(1);r.setAutoExposureEnabled(false);
    r.setPostProcessBloomStrength(0);r.setVolumetricSettings({});r.setViewportRect(0,0,64,64);
    r.setMaterialColor(f.black,"baseColor",0,0,0,1);
    RenderScene scene;scene.add(f.cube,f.black,ayt::math::scale(20.f,20.f,.1f));
    const std::array<const char*,3> filenames={"old-64x64-B.png","resized-first-R.png","resized-next-G.png"};
    r.setMaterialColor(f.black,"emissive",0,0,.6f,0);
    for(int warm=0;warm<3;++warm){
        r.beginFrame({0,0,0,1});r.render(scene);
        if(warm==2){
            manifest<<"request="<<filenames[0]<<" frame="<<adapter->gpuFrameCounter()<<'\n';
            require(r.captureScreenshot((folder/filenames[0]).string()),"Old-size screenshot request rejected");
        }
        r.endFrame();
    }
    constexpr uint16_t requestedWidth=256,requestedHeight=192;
    RECT outer{0,0,requestedWidth,requestedHeight};
    require(AdjustWindowRectEx(&outer,static_cast<DWORD>(GetWindowLongPtrW(f.window,GWL_STYLE)),FALSE,
        static_cast<DWORD>(GetWindowLongPtrW(f.window,GWL_EXSTYLE)))!=FALSE,"Cannot size native test window");
    require(SetWindowPos(f.window,nullptr,0,0,outer.right-outer.left,outer.bottom-outer.top,
        SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE)!=FALSE,"Native test window resize failed");
    RECT client{};require(GetClientRect(f.window,&client)!=FALSE,"Cannot read resized native window");
    const LONG clientWidth=client.right-client.left,clientHeight=client.bottom-client.top;
    manifest<<"native requested="<<requestedWidth<<'x'<<requestedHeight
        <<" adjustedOuter="<<(outer.right-outer.left)<<'x'<<(outer.bottom-outer.top)
        <<" actualClient="<<clientWidth<<'x'<<clientHeight
        <<" style="<<GetWindowLongPtrW(f.window,GWL_STYLE)
        <<" exStyle="<<GetWindowLongPtrW(f.window,GWL_EXSTYLE)<<'\n';
    manifest.flush();
    std::fprintf(stderr,"[Resize native] requested=%ux%u adjustedOuter=%ldx%ld actualClient=%ldx%ld\n",
        requestedWidth,requestedHeight,outer.right-outer.left,outer.bottom-outer.top,clientWidth,clientHeight);
    require(clientWidth>64 && clientHeight>64 && clientWidth<=UINT16_MAX && clientHeight<=UINT16_MAX,
        "Native resized client must be valid and larger than the old 64x64 frame");
    // OS client dimensions are an independent input oracle, obtained before
    // Renderer::resize and before decoding any GPU image. Top-level minimum
    // tracking size/DPI may constrain a requested window size.
    const uint16_t width=static_cast<uint16_t>(clientWidth),height=static_cast<uint16_t>(clientHeight);
    r.resize(width,height);
    r.setViewportRect(0,0,width,height); // resize does not alter the Host viewport recipe.
    r.setMainCameraLookAtPerspective({0,0,-3},{0,0,0},{0,1,0},50,float(width)/height,.1f,100);
    // There is no rendering, endFrame, warmup, or polling between reset and R.
    for(int frame=0;frame<2;++frame){
        r.setMaterialColor(f.black,"emissive",frame==0?.6f:0,frame==1?.6f:0,0,0);
        r.beginFrame({0,0,0,1});r.render(scene);
        require(r.getFrameStats().drawCalls>0,"Resized frame submitted no rendering");
        require(bgfx::isValid(bgfx::TextureHandle{CameraViewsTestAccess::finalColor(r)}),"Resized FinalLdrColor unavailable");
        manifest<<"request="<<filenames[frame+1]<<" frame="<<adapter->gpuFrameCounter()
            <<" drawCalls="<<r.getFrameStats().drawCalls<<'\n';
        require(r.captureScreenshot((folder/filenames[frame+1]).string()),"Resized screenshot request rejected");
        r.endFrame(); // One request per frame; R and G remain adjacent.
    }
    // Only production screenshot queue/sidecar polling. Renderer owns its callback
    // storage and shuts down before the native window is destroyed, including exceptions.
    for(int poll=0;poll<120;++poll){
        bool complete=true;
        for(const char* filename:filenames)complete=complete&&std::filesystem::exists(folder/filename);
        if(complete)break;
        r.endFrame();
    }
    std::array<bool,3> dimensions{},identity{};
    const std::array<int,3> expectedChannel={2,0,1};
    for(size_t index=0;index<filenames.size();++index){
        const auto image=decodeImageFile((folder/filenames[index]).string());
        const uint32_t expectedWidth=index==0?64:width,expectedHeight=index==0?64:height;
        const bool complete=image.isValid() && image.rgba8.size()==size_t(image.width)*image.height*4;
        dimensions[index]=complete&&image.width==expectedWidth&&image.height==expectedHeight;
        uint64_t mismatch=0;std::array<uint64_t,3> sums{};std::array<unsigned,4> center{};
        if(complete){
            const size_t middle=(size_t(image.height/2)*image.width+image.width/2)*4;
            for(size_t c=0;c<4;++c)center[c]=image.rgba8[middle+c];
            const int channel=expectedChannel[index];
            for(size_t pixel=0;pixel<image.rgba8.size();pixel+=4){
                for(int c=0;c<3;++c)sums[c]+=image.rgba8[pixel+c];
                // Unlit single-primary emission remains a primary through the
                // production tone map. This tests frame identity, not tone-map shape.
                const auto* p=image.rgba8.data()+pixel;
                if(p[channel]<=32 || p[(channel+1)%3]>1 || p[(channel+2)%3]>1)++mismatch;
            }
            identity[index]=mismatch==0;
            std::ofstream raw(folder/(std::string(filenames[index])+".rgba8"),std::ios::binary);
            raw.write(reinterpret_cast<const char*>(image.rgba8.data()),image.rgba8.size());
            require(bool(raw),"Could not preserve decoded screenshot pixels");
        }
        manifest<<"result="<<filenames[index]<<" actual="<<image.width<<'x'<<image.height
            <<" expected="<<expectedWidth<<'x'<<expectedHeight<<" complete="<<complete<<" mismatched="<<mismatch
            <<" center="<<center[0]<<','<<center[1]<<','<<center[2]<<','<<center[3]
            <<" energy="<<sums[0]<<','<<sums[1]<<','<<sums[2]<<'\n';
        std::fprintf(stderr,"[Resize screenshot] %s actual=%ux%u expected=%ux%u complete=%d mismatched=%llu center=%u,%u,%u,%u\n",
            filenames[index],image.width,image.height,expectedWidth,expectedHeight,int(complete),
            static_cast<unsigned long long>(mismatch),center[0],center[1],center[2],center[3]);
    }
    manifest.flush(); // Keep all PNG/raw/metadata observations before aggregate checks.
    for(size_t index=0;index<filenames.size();++index){CHECK(dimensions[index]);CHECK(identity[index]);}
#else
    SKIP_TEST("Windows native GPU required");
#endif
}
TEST_SUITE_END
