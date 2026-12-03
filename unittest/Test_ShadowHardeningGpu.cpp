#if defined(_WIN32) && !defined(NOMINMAX)
#define NOMINMAX
#endif
#include <AYTest.h>
#include <AYRenderer.h>
#include <AYShader/ShaderResourcePool.h>
#include <AYRenderer/ShadowDepthCodec.h>
#include "detail/BGFXAdapter.h"
#include "detail/GBufferPass.h"
#include "detail/LightingPass.h"
#include "detail/PassExecContext.h"
#include "detail/RenderResourceManager.h"
#include "detail/RenderViewOrder.h"
#include <stdexcept>
#include "detail/ShadowMapResources.h"
#include "detail/ShadowPass.h"
#include "detail/SpotShadowProjection.h"
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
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
#ifdef _WIN32
struct ShadowGpuFixture {
    HWND window = nullptr;
    BGFXAdapter adapter;
    ayt::shader::ShaderResourcePool pool;
    RenderResourceManager resources{adapter, pool};
    ShadowPass shadow;
    GBufferPass gbuffer;
    LightingPass lighting;
    std::vector<bgfx::TextureHandle> readbacks;
    static constexpr uint16_t size = 512;
    // The largest read is one 512-pixel RGBA16F row (4096 bytes). Keep the
    // GPU destination stable through an early return and adapter.shutdown().
    std::array<uint64_t, size> readbackStorage{};
    bool readbackFailed = false;
    ~ShadowGpuFixture() {
        if (adapter.isInitialized()) {
            lighting.destroyResources(adapter);
            gbuffer.destroyResources(adapter);
            shadow.destroyResources(adapter);
            resources.shutdown();
            for (auto texture : readbacks) bgfx::destroy(texture);
            pool.shutdown();
            adapter.shutdown();
        }
        if (window) DestroyWindow(window);
    }
    bool initialize(const char* backend) {
        window = CreateWindowExW(0, L"STATIC", L"Shadow depth regression", WS_OVERLAPPED,
            0, 0, size, size, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!window) return false;
        BGFXInitParams init;
        init.nativeWindowHandle = window;
        init.width = init.height = size;
        init.vsync = false;
        init.msaa = 0;
        init.backend = std::string(backend) == "d3d12" ? Backend::Direct3D12 : Backend::Direct3D11;
        if (!adapter.initialize(init)) return false;
        const auto expected = std::string(backend) == "d3d12"
            ? bgfx::RendererType::Direct3D12 : bgfx::RendererType::Direct3D11;
        if (bgfx::getRendererType() != expected) return false;
        const auto required = BGFX_CAPS_TEXTURE_READ_BACK | BGFX_CAPS_TEXTURE_BLIT;
        if ((bgfx::getCaps()->supported & required) != required) return false;
        pool.setShadercExecutable(AY_SHADER_SHADERC_HINT);
        pool.setBgfxIncludeDirs({AY_SHADER_BGFX_COMMON_HINT, AY_SHADER_BGFX_SRC_HINT});
        pool.resolvePlatformFromRenderer();
        gbuffer.setGbufferSize(size, size);
        lighting.setOutputSize(size, size);
        return true;
    }
    bgfx::TextureHandle readback(uint16_t width, uint16_t height, bgfx::TextureFormat::Enum format) {
        const auto texture = bgfx::createTexture2D(width, height, false, 1, format,
            BGFX_TEXTURE_READ_BACK | BGFX_TEXTURE_BLIT_DST);
        if (bgfx::isValid(texture)) readbacks.push_back(texture);
        return texture;
    }
    bool read(bgfx::TextureHandle target, bgfx::TextureHandle source, void* output,
              size_t outputBytes, uint16_t width, uint16_t height,
              uint16_t x = 0, uint16_t y = 0) {
        if (readbackFailed) return false;
        CHECK(outputBytes <= sizeof(readbackStorage));
        if (outputBytes > sizeof(readbackStorage)) return false;
        bgfx::blit(255, target, 0, 0, 0, 0, source, 0, x, y, 0, width, height, 1);
        const auto ready = bgfx::readTexture(target, readbackStorage.data());
        for (int i = 0; i < 120 && adapter.gpuFrameCounter() < ready; ++i) adapter.endFrame();
        if (adapter.gpuFrameCounter() < ready) {
            readbackFailed = true; // Never submit another read into pending storage.
            return false;
        }
        std::memcpy(output, readbackStorage.data(), outputBytes);
        return true;
    }
};
float halfToFloat(uint16_t value) {
    const auto exponent = (value >> 10) & 31u;
    const auto mantissa = value & 1023u;
    const float magnitude = exponent == 31u
        ? (mantissa ? std::numeric_limits<float>::quiet_NaN()
                    : std::numeric_limits<float>::infinity())
        : exponent ? std::ldexp(float(mantissa + 1024u), int(exponent) - 25)
                   : std::ldexp(float(mantissa), -24);
    return (value & 0x8000u) ? -magnitude : magnitude;
}
#endif

TEST_SUITE(AYRenderer_ShadowHardeningGpu)
TEST_CASE(float_shadow_depth_survives_resize_and_far_spot_receivers)
{
#ifdef _WIN32
    const char* backend = std::getenv("AY_TAA_GPU_TEST");
    if (!backend || (std::string(backend) != "d3d11" && std::string(backend) != "d3d12"))
        SKIP_TEST("Requires an explicit isolated D3D11/12 device");
    ShadowGpuFixture fixture;
    const bool initialized = fixture.initialize(backend);
    CHECK(initialized);
    if (!initialized) return;
    auto& adapter = fixture.adapter;
    auto& resources = fixture.resources;
    const auto depthReadback = fixture.readback(1, 1, bgfx::TextureFormat::R32F);
    CHECK(bgfx::isValid(depthReadback));
    if (!bgfx::isValid(depthReadback)) return;

    // Read the bottom-right resolve texel after both grow and shrink. A
    // stale-sized optional copy cannot pass this check by reading its origin.
    ShadowMapResources map;
    for (const uint16_t size : {uint16_t(64), uint16_t(128), uint16_t(32)}) {
        map.ensure(adapter, size, "shadow-resize-r32f");
        CHECK(map.isValid());
        CHECK(map.allocatedSize() == size);
        if (!map.isValid()) break;
        map.bindShadowView(adapter, 0, size);
        bgfx::touch(0);
        CHECK(map.resolveForSampling(adapter, 1));
        adapter.endFrame();
        float clear = 0;
        const bool clearReady = fixture.read(depthReadback, map.resolveTexture(),
            &clear, sizeof(clear), 1, 1, size - 1, size - 1);
        CHECK(clearReady);
        if (!clearReady) { map.destroy(adapter); return; }
        CHECK_FLOAT_EQ(clear, 1.0f, 0.0f);
    }
    map.destroy(adapter);

    const auto cube = resources.createTexturedUnitCube();
    const auto material = resources.createMaterialFromPhoskia(R"(
        material ShadowDepthWall {
            vertex { in p:position; return modelViewProjection*vec4(p,1.0) }
            fragment { return vec4(0.0,0.0,0.0,1.0) }
        }
    )");
    CHECK(cube.isValid()); CHECK(material.isValid());
    if (!cube.isValid() || !material.isValid()) return;
    SceneLights lights;
    auto spot = Light::spot({0,0,0}, {0,0,1}, 20, 20, .9f, .8f, {1,1,1});
    spot.castShadow = true;
    spot.shadowBias = .0001f;
    spot.intensity = 1200;
    lights.add(spot);
    fixture.shadow.setSceneLightsRef(&lights, false);
    FrameContext frame;
    frame.shadowBias = .0001f;
    frame.cameraPosition = {0,0,0};
    frame.view = Float4x4::identity();
    frame.projection = lh::perspective(radians(60.f), 1.f, .1f, 30.f);
    const auto optics = spotShadowProjection(spot.coneCosOuter, spot.range);
    const auto encoded = [&](float z) {
        return .5f + .5f * ((optics.farZ - optics.nearZ * optics.farZ / z)
            / (optics.farZ - optics.nearZ));
    };
    const auto hdrReadback = fixture.readback(ShadowGpuFixture::size, 1, bgfx::TextureFormat::RGBA16F);
    CHECK(bgfx::isValid(hdrReadback));
    if (!bgfx::isValid(hdrReadback)) return;
    bool sawPcfEdge = false;
    // createTexturedUnitCube authors vertices at +/-1, not +/-0.5.
    // A Z scale of .2 therefore moves its front face .2 toward the light.
    constexpr float zScale = .2f;
    constexpr float receiverOffset = 1.1f;
    for (float distance : {6.f, 13.f, 16.f, 18.f}) {
        RenderScene casters;
        auto transform = Float4x4::translation({0,0,distance});
        transform(2,2) = zScale;
        casters.add(cube, material, transform);
        PassExecContext cast{adapter, fixture.pool, casters, resources.meshes(), resources.textures(),
            resources.materials(), 0, 0, ShadowGpuFixture::size, ShadowGpuFixture::size, frame};
        cast.sceneLights = &lights;
        CHECK(fixture.shadow.execute(cast) == 1);
        CHECK(fixture.shadow.hasSampleableShadow());
        if (!fixture.shadow.hasSampleableShadow()) return;
        adapter.endFrame();
        const auto* rect = fixture.shadow.shadowSampleRects();
        const auto x = uint16_t(fixture.shadow.shadowSampleMapSize() * (rect[0] + rect[2]) * .5f);
        const auto y = uint16_t(fixture.shadow.shadowSampleMapSize() * (rect[1] + rect[3]) * .5f);
        float storedDepth = 1;
        const bool depthReady = fixture.read(depthReadback, fixture.shadow.shadowSampleTexture(),
            &storedDepth, sizeof(storedDepth), 1, 1, x, y);
        CHECK(depthReady);
        if (!depthReady) return;
        CHECK_FLOAT_EQ(storedDepth, encoded(distance - zScale), 0.000002f);
        CHECK(storedDepth < 1.0f);
        const float receiverFront = distance + receiverOffset - zScale;
        CHECK_FLOAT_EQ(ShadowDepthCodec::predictLitFactor(encoded(receiverFront), storedDepth, .0001f), 0.f, 0.f);

        RenderScene receivers;
        transform = Float4x4::translation({0,0,distance + receiverOffset});
        transform(0,0) = transform(1,1) = 4.f;
        transform(2,2) = zScale;
        receivers.add(cube, material, transform);
        PassExecContext shade{adapter, fixture.pool, receivers, resources.meshes(), resources.textures(),
            resources.materials(), 0, 0, ShadowGpuFixture::size, ShadowGpuFixture::size, frame};
        shade.sceneLights = &lights;
        shade.gbufferPass = &fixture.gbuffer;
        CHECK(fixture.gbuffer.execute(shade) == 1);
        std::array<std::vector<uint16_t>, 2> rows;
        for (unsigned index = 0; index < 2; ++index) {
            shade.shadowPass = index ? &fixture.shadow : nullptr;
            CHECK(fixture.lighting.execute(shade) == 1);
            rows[index].resize(ShadowGpuFixture::size * 4);
            const bool rowReady = fixture.read(hdrReadback,
                adapter.getFboAttachment(fixture.lighting.lightingOutputFbo(), 0), rows[index].data(),
                rows[index].size() * sizeof(uint16_t),
                ShadowGpuFixture::size, 1, 0, ShadowGpuFixture::size / 2);
            CHECK(rowReady);
            if (!rowReady) return;
        }
        const auto center = (ShadowGpuFixture::size / 2) * 4;
        const float lit = halfToFloat(rows[0][center]);
        const float shadowed = halfToFloat(rows[1][center]);
        CHECK(std::isfinite(lit)); CHECK(std::isfinite(shadowed));
        CHECK(lit > shadowed + .001f);
        CHECK_FLOAT_EQ(shadowed, .03f, .0001f);
        unsigned partial = 0, clear = 0;
        for (unsigned pixel = 0; pixel < ShadowGpuFixture::size; ++pixel) {
            const float unshadowed = halfToFloat(rows[0][pixel * 4]);
            const float value = halfToFloat(rows[1][pixel * 4]);
            CHECK(std::isfinite(unshadowed)); CHECK(std::isfinite(value));
            CHECK(unshadowed >= 0.0f); CHECK(value >= 0.0f);
            if (unshadowed <= .031f) continue;
            const float visibility = (value - .03f) / (unshadowed - .03f);
            CHECK(visibility >= -.03f && visibility <= 1.03f);
            partial += visibility > .05f && visibility < .95f;
            clear += visibility > .95f;
        }
        CHECK(clear > 0);
        sawPcfEdge = sawPcfEdge || partial > 0;
        std::cerr << "[ShadowHardeningGpu] " << backend << " caster=" << distance
            << " depth=" << storedDepth << " lit=" << lit << " shadow=" << shadowed
            << " pcfEdgePixels=" << partial << " clearPixels=" << clear << '\n';
        if (distance == 18.f) {
            // Any positive per-light override is authored data, including
            // values smaller than 1e-4. Only zero inherits the global bias.
            lights.lights[0].shadowBias = .00001f;
            frame.shadowBias = .003f;
            CHECK(fixture.shadow.execute(cast) == 1);
            CHECK(fixture.lighting.execute(shade) == 1);
            std::vector<uint16_t> tinyBias(ShadowGpuFixture::size * 4);
            const bool tinyBiasReady = fixture.read(hdrReadback,
                adapter.getFboAttachment(fixture.lighting.lightingOutputFbo(), 0), tinyBias.data(),
                tinyBias.size() * sizeof(uint16_t),
                ShadowGpuFixture::size, 1, 0, ShadowGpuFixture::size / 2);
            CHECK(tinyBiasReady);
            if (!tinyBiasReady) return;
            const float tinyBiasValue = halfToFloat(tinyBias[center]);
            CHECK(std::isfinite(tinyBiasValue));
            CHECK_FLOAT_EQ(tinyBiasValue, shadowed, .0001f);
            std::cerr << "[ShadowHardeningGpu] localBias=.00001 globalBias=.003 receiver="
                << tinyBiasValue << '\n';
            // The precision fix must not silently alter authored bias. A
            // large default NDC bias intentionally hides this small depth
            // separation; report it separately from the small-bias test.
            lights.lights[0].shadowBias = ShadowSettings::kBiasDefault;
            frame.shadowBias = ShadowSettings::kBiasDefault;
            CHECK(fixture.shadow.execute(cast) == 1);
            CHECK(fixture.lighting.execute(shade) == 1);
            std::vector<uint16_t> biased(ShadowGpuFixture::size * 4);
            const bool biasedReady = fixture.read(hdrReadback,
                adapter.getFboAttachment(fixture.lighting.lightingOutputFbo(), 0), biased.data(),
                biased.size() * sizeof(uint16_t),
                ShadowGpuFixture::size, 1, 0, ShadowGpuFixture::size / 2);
            CHECK(biasedReady);
            if (!biasedReady) return;
            const float defaultBiasValue = halfToFloat(biased[center]);
            CHECK(std::isfinite(defaultBiasValue));
            CHECK_FLOAT_EQ(ShadowDepthCodec::predictLitFactor(encoded(receiverFront),
                storedDepth, ShadowSettings::kBiasDefault), 1.f, 0.f);
            CHECK_FLOAT_EQ(defaultBiasValue, lit, .0002f);
            std::cerr << "[ShadowHardeningGpu] defaultNdcBias=" << ShadowSettings::kBiasDefault
                << " farReceiver=" << defaultBiasValue << " smallBiasReceiver=" << shadowed << '\n';
        }
    }
    CHECK(sawPcfEdge);
#else
    SKIP_TEST("Windows D3D11/12 device required");
#endif
}
void checkDeferredReceiveFlag(bool pcfEnabled)
{
#ifdef _WIN32
    const char* backend = std::getenv("AY_TAA_GPU_TEST");
    if (!backend || (std::string(backend) != "d3d11" && std::string(backend) != "d3d12"))
        SKIP_TEST("Requires an explicit isolated D3D11/12 device");
    ShadowGpuFixture fixture;
    const bool initialized = fixture.initialize(backend);
    CHECK(initialized); if (!initialized) return;
    fixture.shadow.setPcfEnabled(pcfEnabled);
    auto& adapter = fixture.adapter;
    auto& resources = fixture.resources;
    const auto readback = fixture.readback(1, 1, bgfx::TextureFormat::RGBA16F);
    CHECK(bgfx::isValid(readback)); if (!bgfx::isValid(readback)) return;
    const auto cube = resources.createTexturedUnitCube();
    const auto material = resources.createMaterialFromPhoskia(R"(
        material ReceiveFlagWall {
            vertex { in p:position; return modelViewProjection*vec4(p,1.0) }
            fragment { return vec4(1.0) }
        }
    )");
    CHECK(cube.isValid() && material.isValid());
    if (!cube.isValid() || !material.isValid()) return;
    SceneLights lights;
    auto spot = Light::spot({0,0,0}, {0,0,1}, 20, 20, .9f, .8f, {1,1,1});
    spot.castShadow = true; spot.shadowBias = .0001f; spot.intensity = 120;
    lights.add(spot);
    fixture.shadow.setSceneLightsRef(&lights, false);
    FrameContext frame;
    frame.shadowBias = .0001f;
    frame.cameraPosition = {0,0,0};
    frame.view = Float4x4::identity();
    frame.projection = lh::perspective(radians(60.f), 1.f, .1f, 30.f);
    RenderScene casters;
    auto casterTransform = Float4x4::translation({0,0,6});
    casterTransform(0,0) = casterTransform(1,1) = 4;
    casterTransform(2,2) = .2f;
    casters.add(cube, material, casterTransform);
    PassExecContext cast{adapter, fixture.pool, casters, resources.meshes(), resources.textures(),
        resources.materials(), 0, 0, ShadowGpuFixture::size, ShadowGpuFixture::size, frame};
    cast.sceneLights = &lights;
    CHECK(fixture.shadow.execute(cast) == 1);
    CHECK(fixture.shadow.hasSampleableShadow());
    if (!fixture.shadow.hasSampleableShadow()) return;
    adapter.endFrame();

    const auto readPixel = [&](bgfx::TextureHandle source, uint16_t x, uint16_t y,
                               std::array<float,4>& output) {
        std::array<uint16_t,4> bits{};
        const bool ready = fixture.read(readback, source, bits.data(), sizeof(bits), 1, 1, x, y);
        CHECK(ready); if (!ready) return false;
        for (size_t channel = 0; channel < 4; ++channel) {
            output[channel] = halfToFloat(bits[channel]);
            CHECK(std::isfinite(output[channel]));
        }
        return true;
    };
    const auto center = ShadowGpuFixture::size / 2;
    DrawPayload2D payload;
    payload.renderDomain = RenderDomain2D::WorldLit;
    for (int variant = 0; variant < 3; ++variant) {
        resources.setMaterialColor(material, "baseColor", 1, 1, 1, 1);
        resources.setMaterialSurfaceProperties(material, variant == 0 ? 0 : 1, .5f, true);
        DrawItem item;
        item.mesh = cube; item.material = material;
        item.world = Float4x4::translation({0,0,7.1f});
        item.world(0,0) = item.world(1,1) = 3;
        item.world(2,2) = .2f;
        item.payload = variant == 2 ? &payload : nullptr;
        RenderScene receivers;
        PassExecContext shade{adapter, fixture.pool, receivers, resources.meshes(), resources.textures(),
            resources.materials(), 0, 0, ShadowGpuFixture::size, ShadowGpuFixture::size, frame};
        shade.sceneLights = &lights; shade.gbufferPass = &fixture.gbuffer;
        std::array<std::array<float,4>,3> colors{};
        for (int mode = 0; mode < 3; ++mode) {
            item.shadowFlags = mode == 2 ? ShadowFlags::None : ShadowFlags::Receive;
            receivers.clear(); receivers.add(item);
            CHECK(fixture.gbuffer.execute(shade) == 1);
            std::array<float,4> surface{}, background{};
            if (!readPixel(fixture.gbuffer.gbufferMaterialRt(), center, center, surface)
                || !readPixel(fixture.gbuffer.gbufferMaterialRt(), 0, 0, background)) return;
            CHECK_FLOAT_EQ(surface[3], mode == 2 ? .75f : 1.f, .00001f);
            CHECK_FLOAT_EQ(background[3], 0.f, 0.f);
            shade.shadowPass = mode == 0 ? nullptr : &fixture.shadow;
            CHECK(fixture.lighting.execute(shade) == 1);
            if (!readPixel(adapter.getFboAttachment(fixture.lighting.lightingOutputFbo(), 0),
                center, center, colors[mode])) return;
            CHECK_FLOAT_EQ(colors[mode][3], 1.f, .00001f);
        }
        CHECK(colors[0][0] > colors[1][0] + .05f);
        CHECK_FLOAT_EQ(colors[2][0], colors[0][0], .0003f);
        std::cout << "receive pcf=" << pcfEnabled << " variant=" << variant << " noAtlas=" << colors[0][0]
                  << " on=" << colors[1][0] << " off=" << colors[2][0] << '\n';
        if (variant != 0) {
            // Discarded texels stay empty when receiving is disabled.
            resources.setMaterialColor(material, "baseColor", 1, 1, 1, 0);
            CHECK(fixture.gbuffer.execute(shade) == 1);
            std::array<float,4> discarded{};
            if (!readPixel(fixture.gbuffer.gbufferMaterialRt(), center, center, discarded)) return;
            CHECK_FLOAT_EQ(discarded[3], 0.f, 0.f);
        }
    }

    // Two equal-state instances per side should batch, while opposite receive
    // flags must remain separate batches even with one mesh and material.
    resources.setMaterialColor(material, "baseColor", 1, 1, 1, 1);
    resources.setMaterialSurfaceProperties(material, 0, 0, true);
    RenderScene mixed;
    for (int side = 0; side < 2; ++side) for (float y : {-.7f,.7f}) {
        DrawItem item; item.mesh = cube; item.material = material;
        item.world = Float4x4::translation({side ? 1.2f : -1.2f,y,7.1f});
        item.world(2,2) = .2f;
        item.shadowFlags = side ? ShadowFlags::Receive : ShadowFlags::None;
        mixed.add(item);
    }
    PassExecContext instanced{adapter, fixture.pool, mixed, resources.meshes(), resources.textures(),
        resources.materials(), 0, 0, ShadowGpuFixture::size, ShadowGpuFixture::size, frame};
    instanced.rigidInstancing = true;
    instanced.sceneLights = &lights; instanced.gbufferPass = &fixture.gbuffer;
    instanced.shadowPass = &fixture.shadow;
    CHECK(fixture.gbuffer.execute(instanced) == 2);
    CHECK(fixture.lighting.execute(instanced) == 1);
    std::array<std::array<float,4>,2> mixedColors{};
    const auto pixel = [](float world, bool flip) {
        const float ndc = world / (6.9f * std::tan(radians(30.f)));
        return uint16_t((.5f + (flip ? -.5f : .5f) * ndc) * ShadowGpuFixture::size);
    };
    for (int side = 0; side < 2; ++side) {
        const auto x = pixel(side ? 1.2f : -1.2f, false), y = pixel(.7f, true);
        std::array<float,4> metadata{};
        if (!readPixel(fixture.gbuffer.gbufferMaterialRt(), x, y, metadata)) return;
        CHECK_FLOAT_EQ(metadata[3], side ? 1.f : .75f, .00001f);
        if (!readPixel(adapter.getFboAttachment(fixture.lighting.lightingOutputFbo(), 0),
            x, y, mixedColors[side])) return;
    }
    CHECK(mixedColors[0][0] > mixedColors[1][0] + .05f);
#else
    (void)pcfEnabled;
    SKIP_TEST("Windows D3D11/12 device required");
#endif
}

TEST_CASE(deferred_receive_flag_controls_lighting_without_losing_geometry)
{
    checkDeferredReceiveFlag(true);
}

TEST_CASE(deferred_receive_flag_controls_hard_lighting_without_losing_geometry)
{
    checkDeferredReceiveFlag(false);
}

TEST_SUITE_END
} // namespace

// Compare the remapped resolve with its atlas under both view orders.
TEST_SUITE(ShadowResolveOrderGpu)
TEST_CASE(remapped_resolve_waits_for_every_atlas_producer_and_survives_later_independent_clear)
{
#ifdef _WIN32
    const char* backend=std::getenv("AY_TAA_GPU_TEST");
    if(!backend || (std::string(backend)!="d3d11" && std::string(backend)!="d3d12"))
        SKIP_TEST("Requires an explicit isolated D3D11/12 device");
    const auto require=[](bool okay,const char* why){if(!okay)throw std::runtime_error(why);};
    ShadowGpuFixture f;require(f.initialize(backend),"Shadow resolve fixture initialization failed");
    auto& adapter=f.adapter;constexpr uint16_t size=64;
    struct MapCleanup {ShadowMapResources map;BGFXAdapter& adapter;
        ~MapCleanup(){if(adapter.isInitialized())map.destroy(adapter);}} owned{{},adapter};
    auto& map=owned.map;map.ensure(adapter,size,"remapped-resolve-order");
    require(map.isValid() && bgfx::isValid(map.resolveTexture()),"R32F shadow resolve allocation failed");
    std::array<bgfx::TextureHandle,2> staging{
        f.readback(size,1,bgfx::TextureFormat::R32F),f.readback(size,1,bgfx::TextureFormat::R32F)};
    for(auto texture:staging)require(bgfx::isValid(texture),"Shadow resolve staging allocation failed");
    for(bool earlyPointView:{false,true}){
        configureRenderViewOrder(adapter);
        // Establish known black old contents. Reading a previous image must not
        // accidentally satisfy the following white-left/black-right oracle.
        map.bindShadowView(adapter,18,size,true);
        adapter.setViewClearRaw(18,BGFX_CLEAR_COLOR|BGFX_CLEAR_DEPTH,0x000000ff,1,0);
        adapter.touch(18);require(map.resolveForSampling(adapter,2),"Warm resolve rejected");
        adapter.setViewFrameBuffer(0,BGFX_INVALID_HANDLE);
        adapter.setViewRect(0,0,0,size,size);
        adapter.setViewClearRaw(0,BGFX_CLEAR_COLOR,0x0000ffff);adapter.touch(0);
        adapter.endFrame();

        configureRenderViewOrder(adapter);
        if(earlyPointView){
            adapter.setViewFrameBuffer(55,BGFX_INVALID_HANDLE);
            adapter.setViewRect(55,0,0,size,size);
            adapter.setViewClearRaw(55,BGFX_CLEAR_NONE);adapter.touch(55);
        }
        // Deterministic attachment writes replace shader-dependent caster
        // geometry while retaining the two production atlas view ranks.
        map.bindShadowView(adapter,18,size,true);adapter.touch(18);
        map.bindShadowView(adapter,19,size,false);
        adapter.setViewRect(19,size/2,0,size/2,size);
        adapter.setViewClearRaw(19,BGFX_CLEAR_COLOR,0x000000ff);adapter.touch(19);
        require(map.resolveForSampling(adapter,2),"Measured resolve rejected");
        // The first later active view clears a different attachment. A clear of
        // the copied source is intentionally not asserted to be supported.
        adapter.setViewFrameBuffer(0,BGFX_INVALID_HANDLE);
        adapter.setViewRect(0,0,0,size,size);
        adapter.setViewClearRaw(0,BGFX_CLEAR_COLOR,0xff0000ff);adapter.touch(0);
        const std::array sources{map.sampleTexture(),map.resolveTexture()};
        for(size_t route=0;route<staging.size();++route)
            bgfx::blit(255,staging[route],0,0,0,0,sources[route],0,0,size/2,0,size,1,1);
        adapter.endFrame(); // Complete the frame containing all sorted copies.

        std::array<std::array<float,size>,2> actual{};
        for(size_t route=0;route<staging.size();++route){
            const auto ready=bgfx::readTexture(staging[route],f.readbackStorage.data());
            require(ready!=UINT32_MAX,"Resolve readback rejected");
            for(int wait=0;wait<120 && adapter.gpuFrameCounter()<=ready;++wait)adapter.endFrame();
            require(adapter.gpuFrameCounter()>ready,"Resolve readback timed out");
            std::memcpy(actual[route].data(),f.readbackStorage.data(),sizeof(actual[route]));
        }
        std::array<unsigned,2> errors{};unsigned disagreements=0;
        for(size_t x=0;x<size;++x){
            const float expected=x<size/2?1.f:0.f;
            for(size_t route=0;route<staging.size();++route)
                if(actual[route][x]!=expected)++errors[route];
            if(actual[0][x]!=actual[1][x])++disagreements;
        }
        std::fprintf(stderr,"[Shadow resolve order] earlyPoint=%d sourceErrors=%u resolveErrors=%u disagreements=%u source=%g,%g resolve=%g,%g\n",
            int(earlyPointView),errors[0],errors[1],disagreements,
            actual[0][size/4],actual[0][size*3/4],actual[1][size/4],actual[1][size*3/4]);
        CHECK(errors[0]==0);CHECK(errors[1]==0);CHECK(disagreements==0);
    }
#else
    SKIP_TEST("Windows native GPU required");
#endif
}
TEST_SUITE_END
