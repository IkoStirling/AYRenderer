#include "AYRenderer/RenderScene.h"
#include "AYTest.h"

#include "detail/BGFXAdapter.h"
#include "detail/Draw2D.h"
#include "detail/GpuResources.h"
#include "detail/ShadowMapResources.h"
#include "detail/ShadowCaster.h"
#include "AYShader/Phoskia.h"
#include "AYShader/BGFXConverter.h"

#include <filesystem>
#include <unordered_map>
#include <vector>

using ayt::render::DrawItem;
using ayt::render::RenderScene;
using ayt::render::ShadowFlags;
using ayt::render::castsShadow;
using ayt::render::kShadowCastAndReceive;
using ayt::render::makeShadowFlags;
using ayt::render::detail::BGFXAdapter;
using ayt::render::detail::GpuMesh;
using ayt::render::detail::GpuMaterial;
using ayt::render::detail::GpuTexture;
using ayt::render::detail::ShadowCaster;
using ayt::render::detail::ShadowMapResources;

TEST_SUITE(ShadowCaster)

TEST_CASE(shadow_flags_helpers_match_mesh_component_semantics)
{
    CHECK(castsShadow(kShadowCastAndReceive));
    CHECK(castsShadow(ShadowFlags::Cast));
    CHECK(castsShadow(makeShadowFlags(true, false)) == true);
    CHECK(castsShadow(makeShadowFlags(false, true)) == false);
    CHECK(castsShadow(ShadowFlags::Receive) == false);
    CHECK(castsShadow(ShadowFlags::None) == false);
}

TEST_CASE(draw_item_defaults_to_cast_and_receive)
{
    DrawItem item;
    CHECK(castsShadow(item.shadowFlags));
    CHECK(item.shadowFlags == kShadowCastAndReceive);
}

TEST_CASE(shadow_domain_excludes_overlay_but_accepts_world_lit_2d)
{
    DrawItem mesh3d;
    CHECK(ayt::render::detail::isShadowDomainItem(mesh3d));

    ayt::render::DrawPayload2D overlayPayload;
    DrawItem overlay;
    overlay.payload = &overlayPayload;
    CHECK_FALSE(ayt::render::detail::isShadowDomainItem(overlay));

    ayt::render::DrawPayload2D worldPayload;
    worldPayload.renderDomain = ayt::render::RenderDomain2D::WorldLit;
    DrawItem worldLit;
    worldLit.payload = &worldPayload;
    CHECK(ayt::render::detail::isShadowDomainItem(worldLit));
}

TEST_CASE(draw_casters_empty_scene_returns_zero)
{
    BGFXAdapter adapter;
    ShadowCaster caster;
    RenderScene scene;
    std::unordered_map<uint64_t, GpuMesh> meshes;
    std::unordered_map<uint64_t, GpuTexture> textures;
    std::unordered_map<uint64_t, GpuMaterial> materials;

    CHECK(caster.drawCasters(adapter,
                             1,
                             ShadowMapResources::casterDrawState(),
                             scene,
                             meshes,
                             textures,
                             materials) == 0);
}

TEST_CASE(owned_capacity_recovers_opaque_and_mask_programs_independently)
{
    using namespace ayt::shader;
    if (!std::filesystem::exists(AY_SHADER_SHADERC_HINT))
        SKIP_TEST("Configured shaderc is unavailable");

    BGFXAdapter adapter;
    struct DeviceCleanup {
        BGFXAdapter& adapter;
        ~DeviceCleanup() { adapter.shutdown(); }
    } deviceCleanup{adapter};
    ayt::render::detail::BGFXInitParams init;
    init.backend = ayt::render::Backend::Noop;
    const bool initialized = adapter.initialize(init);
    CHECK(initialized); if (!initialized) return;

    BGFXCompileOptions options;
    options.shadercPath = AY_SHADER_SHADERC_HINT;
    options.platform = "windows"; options.profile = "s_5_0";
    options.includeDirs = {AY_SHADER_BGFX_COMMON_HINT, AY_SHADER_BGFX_SRC_HINT};
    CompiledShaderProgram compiled;
    phoskia::Compiler compiler;
    compiler.compileToProgram(
        "material CapacityFiller { vertex { in p : position; return vec4(p,1.0); } "
        "fragment { return vec4(0.5,0.5,0.5,1.0); } }", {}, options, compiled);
    CHECK(compiled.success); if (!compiled.success) return;

    ShaderResourcePool pool;
    pool.setShadercExecutable(AY_SHADER_SHADERC_HINT);
    pool.setBgfxIncludeDirs(options.includeDirs);
    pool.bindRendererTypeForTests(0, "windows", "s_5_0");
    std::vector<ShaderProgramOwner> owners;
    owners.reserve(256);
    // Compile the filler once; each acquire creates a distinct logical identity.
    for (size_t i = 0; i < 256; ++i) {
        auto owner = pool.retainProgram(pool.acquire(compiled));
        CHECK(owner.isValid()); if (!owner.isValid()) return;
        owners.push_back(std::move(owner));
    }

    ShadowCaster caster;
    caster.ensureProgram(pool);
    CHECK_FALSE(caster.isProgramReady());
    CHECK_FALSE(caster.isMaskProgramReady());
    CHECK(pool.lastProgramAcquireFailure() == ShaderProgramAcquireFailure::Capacity);
    auto misses = pool.cacheStats();
    caster.ensureProgram(pool);
    CHECK(pool.cacheStats().sourceMisses == misses.sourceMisses);
    CHECK(pool.cacheStats().binaryMisses == misses.binaryMisses);

    // One free slot is sufficient for opaque, but not the separate mask program.
    owners[0].reset();
    pool.collectReleasedPrograms();
    caster.ensureProgram(pool);
    CHECK(caster.isProgramReady());
    CHECK_FALSE(caster.isMaskProgramReady());
    CHECK(pool.lastProgramAcquireFailure() == ShaderProgramAcquireFailure::Capacity);
    misses = pool.cacheStats();
    const auto oneSlotRevision = pool.programCapacityRevision();
    pool.collectReleasedPrograms();
    caster.ensureProgram(pool);
    CHECK(pool.programCapacityRevision() == oneSlotRevision);
    CHECK(pool.cacheStats().sourceMisses == misses.sourceMisses);
    CHECK(pool.cacheStats().binaryMisses == misses.binaryMisses);

    owners[1].reset();
    pool.collectReleasedPrograms();
    CHECK(pool.programCapacityRevision() != oneSlotRevision);
    caster.ensureProgram(pool);
    CHECK(caster.isProgramReady());
    CHECK(caster.isMaskProgramReady());
    CHECK(pool.lastProgramAcquireFailure() == ShaderProgramAcquireFailure::None);
    for (size_t i = 2; i < owners.size(); ++i) CHECK(owners[i].isValid());

    caster.destroy(adapter);
    pool.collectReleasedPrograms();
    pool.shutdown();
}

TEST_SUITE_END
