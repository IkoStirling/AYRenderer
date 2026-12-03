#if defined(_WIN32) && !defined(NOMINMAX)
#define NOMINMAX
#endif
#include <AYRenderer.h>
#include <AYRenderer/PbrShaderSources.h>
#include <AYTest.h>
#include "detail/BGFXAdapter.h"
#include "detail/CameraViewsTestAccess.h"

#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string_view>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace {
using namespace ayt;
using namespace ayt::render;

#ifdef _WIN32
constexpr uint16_t kSide = 256;
constexpr uint32_t kGrid = 48;
constexpr uint32_t kOutside = 1024;
constexpr float kOrigin = 100000.0f;
using Pixel = std::array<uint8_t, 4>;

struct LargeDeferredFixture {
    HWND window = nullptr;
    Renderer renderer;
    bgfx::TextureHandle staging = BGFX_INVALID_HANDLE;
    std::vector<Pixel> pixels = std::vector<Pixel>(kSide * kSide);
    bool readFailed = false;

    ~LargeDeferredFixture() {
        if (bgfx::isValid(staging)) bgfx::destroy(staging);
        renderer.shutdown();
        if (window) DestroyWindow(window);
    }

    bool initialize(bool d3d12) {
        window = CreateWindowExW(0, L"STATIC", L"Large Deferred Scene", WS_OVERLAPPED,
            0, 0, kSide, kSide, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!window) return false;
        InitDesc desc;
        desc.windowHandle = window;
        desc.backend = d3d12 ? Backend::Direct3D12 : Backend::Direct3D11;
        desc.width = desc.height = kSide;
        desc.vsync = false;
        desc.msaa = 0;
        if (!renderer.initialize(desc)) return false;
        const auto expected = d3d12 ? bgfx::RendererType::Direct3D12 : bgfx::RendererType::Direct3D11;
        const auto caps = bgfx::getCaps();
        constexpr uint64_t required = BGFX_CAPS_TEXTURE_BLIT | BGFX_CAPS_TEXTURE_READ_BACK;
        if (!caps || caps->rendererType != expected || (caps->supported & required) != required) return false;
        auto pipeline = RenderPipelineDesc::makeDeferred();
        pipeline.integratePresentation = false;
        renderer.configurePipeline(pipeline);
        renderer.setDebugOverlayEnabled(true);
        renderer.setDebugOverlaySuppressed(true);
        renderer.setTaaEnabled(false);
        renderer.setFxaaEnabled(false);
        renderer.setSmaaEnabled(false);
        renderer.setShadowsEnabled(false);
        renderer.setAutoExposureEnabled(false);
        renderer.setPostProcessBloomStrength(0.0f);
        renderer.setPostProcessExposure(1.0f);
        staging = bgfx::createTexture2D(kSide, kSide, false, 1, bgfx::TextureFormat::RGBA8,
            BGFX_TEXTURE_READ_BACK | BGFX_TEXTURE_BLIT_DST);
        return bgfx::isValid(staging);
    }

    void setCamera(float origin) {
        const math::FVector3 eye{origin, 0, 0};
        renderer.setMainCamera(math::lh::lookAt(eye, {origin, 0, 1}, {0, 1, 0}),
            math::lh::ortho(-12, 12, -12, 12, 0.1f, 20000), eye);
    }

    bool draw(const RenderScene& scene, bool culling, bool instancing, RenderFrameStats& stats) {
        if (readFailed) return false;
        renderer.setFrustumCullingEnabled(culling);
        renderer.setRigidInstancingEnabled(instancing);
        for (int frame = 0; frame < 3; ++frame) {
            renderer.beginFrame({0, 0, 0, 1});
            renderer.render(scene);
            renderer.endFrame();
        }
        stats = renderer.getFrameStats();
        const auto output = bgfx::TextureHandle{ayt::render::detail::CameraViewsTestAccess::finalColor(renderer)};
        auto* adapter = ayt::render::detail::CameraViewsTestAccess::adapter(renderer);
        if (!bgfx::isValid(output) || !adapter) return false;
        bgfx::blit(112, staging, 0, 0, output);
        const auto ready = bgfx::readTexture(staging, pixels.data());
        for (int frame = 0; frame < 120 && adapter->gpuFrameCounter() < ready; ++frame) {
            renderer.endFrame();
        }
        readFailed = adapter->gpuFrameCounter() < ready;
        return !readFailed;
    }
};
#endif

TEST_SUITE(AYRenderer_LargeDeferredSceneGpu)
TEST_CASE(large_origin_opaque_grid_matches_batched_and_individual_submission) {
#ifdef _WIN32
    const char* rawBackend = std::getenv("AY_TAA_GPU_TEST");
    const std::string_view backend = rawBackend ? rawBackend : "";
    if (backend != "d3d11" && backend != "d3d12") SKIP_TEST("Requires an isolated D3D11/12 device");

    LargeDeferredFixture fixture;
    const bool initialized = fixture.initialize(backend == "d3d12");
    CHECK(initialized);
    if (!initialized) return;
    auto& renderer = fixture.renderer;
    SceneLights lights;
    lights.add(Light::directional({0, 0, 1}, {1, 1, 1}));
    renderer.setSceneLights(&lights);
    const auto mesh = renderer.createTexturedUnitCube();
    const auto material = renderer.createMaterialFromPhoskia(kPbrPhoskiaSource, "large_scene_grid");
    CHECK(mesh.isValid() && material.isValid());
    if (!mesh.isValid() || !material.isValid()) return;
    renderer.setMaterialColor(material, "baseColor", .45f, .1f, .05f, 1.0f);
    renderer.setMaterialFloat(material, "roughness", .6f);

    const auto isGridColor = [](const Pixel& p) { return p[0] > 16 && p[0] > p[1] + 8; };
    const auto differentColor = [](const Pixel& a, const Pixel& b) {
        for (int channel = 0; channel < 4; ++channel) {
            if (std::abs(int(a[channel]) - int(b[channel])) > 1) return true;
        }
        return false;
    };
    const auto printPixel = [](const Pixel& pixel) {
        std::cout << '[' << int(pixel[0]) << ',' << int(pixel[1]) << ','
                  << int(pixel[2]) << ',' << int(pixel[3]) << ']';
    };
    for (float origin : {0.0f, kOrigin}) {
        fixture.setCamera(origin);
        RenderScene scene;
        DrawItem item;
        item.mesh = mesh;
        item.material = material;
        item.shadowFlags = ShadowFlags::None;
        for (uint32_t y = 0; y < kGrid; ++y) {
            const float depth = 20.0f + static_cast<float>(y / 8) * 2500.0f;
            for (uint32_t x = 0; x < kGrid; ++x) {
                item.world = math::Float4x4::translation({origin - 11.75f + .5f * x, -11.75f + .5f * y, depth});
                item.world(0, 0) = item.world(1, 1) = .18f;
                item.world(2, 2) = 1.0f;
                scene.add(item);
            }
        }
        for (uint32_t n = 0; n < kOutside; ++n) {
            item.world = math::Float4x4::translation({origin + 50.0f + n, 0, 15000});
            scene.add(item);
        }

        RenderFrameStats individual, culled, optimized;
        const bool baseRead = fixture.draw(scene, false, false, individual);
        CHECK(baseRead);
        if (!baseRead) return;
        const auto baseImage = fixture.pixels;
        const bool culledRead = fixture.draw(scene, true, false, culled);
        CHECK(culledRead);
        if (!culledRead) return;
        CHECK(culled.frustumCulled == kOutside);
        CHECK(fixture.pixels == baseImage);
        const bool optimizedRead = fixture.draw(scene, true, true, optimized);
        CHECK(optimizedRead);
        if (!optimizedRead) return;
        CHECK(individual.sceneItems == kGrid * kGrid + kOutside);
        CHECK(optimized.sceneItems == individual.sceneItems);
        CHECK(optimized.frustumCulled == kOutside);
        CHECK(optimized.instancedObjects == kGrid * kGrid);
        CHECK(optimized.instancedDrawCalls > 0);
        CHECK(optimized.drawCalls < individual.drawCalls);

        uint32_t baseColored = 0, batchColored = 0, imageDifferences = 0;
        for (size_t i = 0; i < baseImage.size(); ++i) {
            baseColored += isGridColor(baseImage[i]);
            batchColored += isGridColor(fixture.pixels[i]);
            imageDifferences += differentColor(baseImage[i], fixture.pixels[i]);
        }
        // The scalar and instanced matrix expressions can round differently
        // at silhouettes. Compare the projected centers away from those edges.
        uint32_t baseMissing = 0, batchMissing = 0, colorMismatches = 0;
        for (uint32_t y = 0; y < kGrid; ++y) for (uint32_t x = 0; x < kGrid; ++x) {
            const auto row = size_t((kGrid - y - 0.5) * kSide / kGrid);
            const auto col = size_t((x + 0.5) * kSide / kGrid);
            const auto i = row * kSide + col;
            const bool hasBase = isGridColor(baseImage[i]);
            const bool hasBatch = isGridColor(fixture.pixels[i]);
            const bool mismatch = hasBase && hasBatch && differentColor(baseImage[i], fixture.pixels[i]);
            baseMissing += !hasBase;
            batchMissing += !hasBatch;
            colorMismatches += mismatch;
            if ((!hasBase || !hasBatch || mismatch) && baseMissing + batchMissing + colorMismatches <= 8) {
                std::cout << "[LargeDeferredSceneGpu center] origin=" << origin << " x=" << x << " y=" << y
                          << " pixel=" << col << ',' << row << " reference=";
                printPixel(baseImage[i]);
                std::cout << " batched=";
                printPixel(fixture.pixels[i]);
                std::cout << '\n';
            }
        }
        CHECK(baseColored > 10000);
        CHECK(batchColored > 10000);
        CHECK(baseMissing == 0);
        CHECK(batchMissing == 0);
        CHECK(colorMismatches == 0);
        // Also lock silhouettes: a large common origin must not discard
        // local vertex detail when switching to the rigid instance path.
        CHECK(batchColored == baseColored);
        CHECK(imageDifferences == 0);
        std::cout << "[LargeDeferredSceneGpu] backend=" << backend << " origin=" << origin
                  << " items=" << optimized.sceneItems << " culled=" << optimized.frustumCulled
                  << " instanced=" << optimized.instancedObjects << " referenceDraws=" << individual.drawCalls
                  << " cullingOnlyDraws=" << culled.drawCalls << " batchedDraws=" << optimized.drawCalls
                  << " baseColored=" << baseColored << " batchColored=" << batchColored
                  << " wholeImageDifferences=" << imageDifferences << " baseMissing=" << baseMissing
                  << " batchMissing=" << batchMissing << " colorMismatches=" << colorMismatches << '\n';
    }
#else
    SKIP_TEST("Windows D3D device required");
#endif
}
TEST_SUITE_END
} // namespace
