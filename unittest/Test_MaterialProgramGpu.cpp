#if defined(_WIN32) && !defined(NOMINMAX)
#define NOMINMAX
#endif
#include "AYTest.h"
#include "AYMath/MathUtils.h"
#include "AYShader/ShaderResourcePool.h"
#include "detail/BGFXAdapter.h"
#include "detail/ForwardOpaquePass.h"
#include "detail/TransparentPass.h"
#include "detail/PassExecContext.h"
#include "detail/RenderResourceManager.h"
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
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

std::string materialSource(bool replacement) {
    return std::string("material NamedMatrices {\n")
        + (replacement ? "uniform mat4 MatrixB\nuniform mat4 MatrixA\n"
                       : "uniform mat4 MatrixA\nuniform mat4 MatrixB\n")
        + R"(
vertex { in pos : position; return modelViewProjection * vec4(pos, 1.0) }
fragment {
    let a = MatrixA * vec4(0.1, 0.2, 0.3, 1.0)
    let b = MatrixB * vec4(0.4, 0.3, 0.2, 1.0)
)" + (replacement ? "return vec4(a.x, b.y, 0.5, 1.0)\n}}\n"
                  : "return vec4(a.x, b.y, 0.25, 1.0)\n}}\n");
}

bool writeSource(const std::filesystem::path& path, const std::string& source) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(source.data(), static_cast<std::streamsize>(source.size()));
    stream.close();
    return bool(stream);
}

float positiveHalf(uint16_t bits) {
    if (bits & 0x8000u) return -1.0f;
    const auto exponent = (bits >> 10) & 31u;
    if (exponent == 31u) return INFINITY;
    if (!exponent) return std::ldexp(float(bits & 1023u), -24);
    return std::ldexp(float((bits & 1023u) + 1024u), int(exponent) - 25);
}

#ifdef _WIN32
struct MaterialGpuFixture {
    static constexpr uint16_t size = 32;
    HWND window = nullptr;
    BGFXAdapter adapter;
    ayt::shader::ShaderResourcePool pool;
    RenderResourceManager sceneResources{adapter, pool};
    RenderResourceManager previewResources{adapter, pool};
    ForwardOpaquePass opaque;
    TransparentPass transparent;
    bgfx::FrameBufferHandle target = BGFX_INVALID_HANDLE;
    bgfx::TextureHandle staging = BGFX_INVALID_HANDLE;
    std::filesystem::path sourcePath;
    // bgfx may retain the destination until frame completion. Keep it alive
    // through shutdown even if a timeout makes this draw fail.
    std::array<std::array<uint16_t, 4>, size * size> pixels{};
    bool readbackFailed = false;
    ~MaterialGpuFixture() {
        if (adapter.isInitialized()) {
            transparent.destroyResources(adapter);
            opaque.destroyResources(adapter);
            sceneResources.shutdown();
            previewResources.shutdown();
            if (bgfx::isValid(staging)) bgfx::destroy(staging);
            adapter.destroy(target);
            pool.shutdown();
            adapter.shutdown();
        }
        if (window) DestroyWindow(window);
        std::error_code error;
        if (!sourcePath.empty()) std::filesystem::remove(sourcePath, error);
    }
    bool initialize(const char* backend) {
        window = CreateWindowExW(0, L"STATIC", L"Shared material GPU regression",
            WS_OVERLAPPED, 0, 0, 64, 64, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!window) return false;
        BGFXInitParams init;
        init.nativeWindowHandle = window;
        init.backend = std::string(backend) == "d3d12" ? Backend::Direct3D12 : Backend::Direct3D11;
        init.width = init.height = 64;
        init.msaa = 0;
        init.vsync = false;
        if (!adapter.initialize(init)) return false;
        const auto expected = std::string(backend) == "d3d12"
            ? bgfx::RendererType::Direct3D12 : bgfx::RendererType::Direct3D11;
        if (bgfx::getRendererType() != expected) return false;
        const auto required = BGFX_CAPS_TEXTURE_READ_BACK | BGFX_CAPS_TEXTURE_BLIT;
        if ((bgfx::getCaps()->supported & required) != required) return false;
        pool.setShadercExecutable(AY_SHADER_SHADERC_HINT);
        pool.setBgfxIncludeDirs({AY_SHADER_BGFX_COMMON_HINT, AY_SHADER_BGFX_SRC_HINT});
        pool.resolvePlatformFromRenderer();
        target = adapter.createColorDepthFrameBuffer(size, size, bgfx::TextureFormat::RGBA16F);
        staging = bgfx::createTexture2D(size, size, false, 1, bgfx::TextureFormat::RGBA16F,
            BGFX_TEXTURE_READ_BACK | BGFX_TEXTURE_BLIT_DST);
        sourcePath = std::filesystem::temp_directory_path()
            / (std::string("material-program-") + backend + "-" + std::to_string(GetCurrentProcessId()) + ".phoskia");
        return bgfx::isValid(target) && bgfx::isValid(staging)
            && writeSource(sourcePath, materialSource(false));
    }
    bool draw(RenderResourceManager& resources, MeshHandle mesh, MaterialHandle material,
              bool alpha, const std::array<float, 4>& expected) {
        if (readbackFailed) return false;
        if (!resources.setMaterialBlendMode(material, alpha ? BlendMode::Alpha : BlendMode::Opaque)) return false;
        RenderScene scene;
        scene.add(mesh, material);
        FrameContext frame;
        frame.cameraPosition = FVector3(0, 0, -3);
        frame.view = lh::lookAt(frame.cameraPosition, FVector3(0, 0, 0), FVector3(0, 1, 0));
        frame.projection = lh::perspective(radians(60.0f), 1.0f, .1f, 20.0f);
        PassExecContext context{adapter, pool, scene, resources.meshes(), resources.textures(),
            resources.materials(), 0, 0, size, size, frame};
        context.viewId = 2;
        context.sceneFbo = target;
        adapter.setViewFrameBuffer(0, target);
        adapter.setViewRect(0, 0, 0, size, size);
        adapter.setViewClearRaw(0, BGFX_CLEAR_COLOR | BGFX_CLEAR_DEPTH, 0, 1.0f);
        adapter.touch(0);
        if ((alpha ? transparent.execute(context) : opaque.execute(context)) != 1) return false;
        bgfx::blit(99, staging, 0, 0, adapter.getFboAttachment(target, 0));
        const auto ready = bgfx::readTexture(staging, pixels.data());
        for (int i = 0; i < 120 && adapter.gpuFrameCounter() < ready; ++i) adapter.endFrame();
        if (adapter.gpuFrameCounter() < ready) {
            readbackFailed = true;
            return false;
        }
        bool valid = true;
        for (int y = size / 2 - 1; y <= size / 2 + 1; ++y)
            for (int x = size / 2 - 1; x <= size / 2 + 1; ++x)
                for (size_t c = 0; c < 4; ++c)
                    valid &= std::abs(positiveHalf(pixels[y * size + x][c]) - expected[c]) < .003f;
        const auto& center = pixels[(size / 2) * size + size / 2];
        std::cout << (alpha ? "transparent" : "opaque") << " matrix rgba="
            << positiveHalf(center[0]) << ',' << positiveHalf(center[1]) << ','
            << positiveHalf(center[2]) << ',' << positiveHalf(center[3]) << '\n';
        return valid;
    }
};
#endif
}

TEST_SUITE(AYRenderer_MaterialProgramGpu)
TEST_CASE(shared_material_owners_keep_named_matrix_pixels_across_release_and_explicit_reload)
{
#ifdef _WIN32
    const char* backend = std::getenv("AY_TAA_GPU_TEST");
    if (!backend || !backend[0]) SKIP_TEST("Isolated D3D11/12 device required");
    const bool knownBackend = std::string(backend) == "d3d11" || std::string(backend) == "d3d12";
    CHECK(knownBackend); if (!knownBackend) return;
    MaterialGpuFixture fixture;
    const bool ready = fixture.initialize(backend);
    CHECK(ready); if (!ready) return;
    const auto baselinePrograms = bgfx::getStats()->numPrograms;
    const auto path = fixture.sourcePath.string();
    auto& scene = fixture.sceneResources;
    auto& preview = fixture.previewResources;
    const auto sceneMesh = scene.createTexturedUnitCube();
    const auto previewMesh = preview.createTexturedUnitCube();
    auto sceneMaterial = scene.createMaterialFromFile(path);
    auto previewMaterial = preview.createMaterialFromFile(path);
    CHECK(sceneMesh.isValid() && previewMesh.isValid());
    CHECK(sceneMaterial.isValid() && previewMaterial.isValid());
    if (!sceneMaterial.isValid() || !previewMaterial.isValid()) return;
    const auto shared = scene.materials().at(sceneMaterial.id).shader;
    CHECK(shared == preview.materials().at(previewMaterial.id).shader);
    auto externalOwner = fixture.pool.retainProgram(shared);
    CHECK(externalOwner.isValid());
    auto a = Float4x4::identity();
    a(0, 0) = .5f; a(0, 1) = .2f; a(0, 2) = .1f; a(0, 3) = .25f;
    auto b = Float4x4::identity();
    b(1, 0) = .2f; b(1, 1) = .3f; b(1, 2) = .4f; b(1, 3) = .2f;
    const auto configure = [&](RenderResourceManager& resources, MaterialHandle material, bool previewValues) {
        auto authoredA = a; auto authoredB = b;
        if (previewValues) { authoredA(0, 3) = .55f; authoredB(1, 3) = .35f; }
        resources.setMaterialMatrix4(material, "MatrixA", authoredA);
        resources.setMaterialMatrix4(material, "MatrixB", authoredB);
        resources.setMaterialSurfaceProperties(material, 0, 0, true);
    };
    configure(scene, sceneMaterial, false);
    configure(preview, previewMaterial, true);
    for (bool alpha : {false, true}) {
        CHECK(fixture.draw(scene, sceneMesh, sceneMaterial, alpha, {.37f, .45f, .25f, 1}));
        CHECK(fixture.draw(preview, previewMesh, previewMaterial, alpha, {.67f, .60f, .25f, 1}));
    }
    scene.destroyMaterial(sceneMaterial);
    fixture.pool.collectReleasedPrograms();
    CHECK(shared.isValid());
    CHECK(fixture.draw(preview, previewMesh, previewMaterial, true, {.67f, .60f, .25f, 1}));
    sceneMaterial = scene.createMaterialFromFile(path);
    CHECK(sceneMaterial.isValid()); if (!sceneMaterial.isValid()) return;
    CHECK(scene.materials().at(sceneMaterial.id).shader == shared);
    configure(scene, sceneMaterial, false);
    CHECK(writeSource(fixture.sourcePath, "material Broken { fragment { return ; } }"));
    CHECK(scene.reloadMaterialsForShaderFile(path) == 0);
    CHECK(preview.reloadMaterialsForShaderFile(path) == 0);
    CHECK(fixture.draw(scene, sceneMesh, sceneMaterial, false, {.37f, .45f, .25f, 1}));
    CHECK(fixture.draw(preview, previewMesh, previewMaterial, true, {.67f, .60f, .25f, 1}));
    CHECK(writeSource(fixture.sourcePath, materialSource(true)));
    CHECK(scene.reloadMaterialsForShaderFile(path) == 1);
    CHECK(preview.reloadMaterialsForShaderFile(path) == 1);
    const auto replacement = scene.materials().at(sceneMaterial.id).shader;
    CHECK(replacement.isValid() && replacement != shared);
    CHECK(replacement == preview.materials().at(previewMaterial.id).shader);
    CHECK(externalOwner.isValid());
    for (bool alpha : {false, true}) {
        CHECK(fixture.draw(preview, previewMesh, previewMaterial, alpha, {.67f, .60f, .5f, 1}));
        CHECK(fixture.draw(scene, sceneMesh, sceneMaterial, alpha, {.37f, .45f, .5f, 1}));
    }
    scene.destroyMaterial(sceneMaterial);
    preview.destroyMaterial(previewMaterial);
    externalOwner.reset();
    fixture.pool.collectReleasedPrograms();
    CHECK_FALSE(shared.isValid());
    CHECK_FALSE(replacement.isValid());
    for (int i = 0; i < 6; ++i) fixture.adapter.endFrame();
    CHECK(bgfx::getStats()->numPrograms == baselinePrograms);
#else
    SKIP_TEST("Windows D3D11/12 GPU regression");
#endif
}
TEST_SUITE_END
