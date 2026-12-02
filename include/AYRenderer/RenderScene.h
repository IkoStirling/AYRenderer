#pragma once
// AYRenderer/RenderScene.h — frame draw list (engine-facing, no GPU types)

#include "AYRenderer/RenderTypes.h"
#include "AYRenderer/ParticleDraw.h"

#include <vector>
#include <memory>
#include <utility>

namespace ayt::render
{

// §5.5 cleanup (2026-07-22) — RenderScene no longer holds an F1-diagnostic
// Light struct / _lights vector / addLight() API. That storage was the
// §5.5 PR-F1' C' forbidden combo (RenderScene::Light combined with
// default-on Shadow and FrameContext shadow writeback). E5 ships
// default-on Shadow WITHOUT a Light struct or writeback; the storage
// is permanently retired. Hosts that want to drive directional light
// state still call Renderer::setDirectionalLight(dir, color) which
// feeds FrameContext::lightDirection (the existing primitive) — no
// Light struct ever needed on the render path.
// 2026-10-21: optional owned SceneLights metadata uses the existing lighting
// value type. It does not revive RenderScene::Light/addLight or add any
// FrameContext fields/writeback; absent metadata retains the Host policy.
// CM-1 (2026-08-11) — per-instance 2D draw data carried by
// DrawItem.payload (Forward2DOpaquePass lane). Pure POD, no GPU
// types, no allocators — alignof == 16 (FVector2/FVector4 are
// __m128-backed). NEVER #pragma pack this struct; MSVC SIMD
// alignment depends on the natural layout. The per-atlas texture
// is NOT part of the payload — it lives on DrawItem.material
// (shader `albedoMap` binding), so one material = one atlas =
// one batch key (AY2D design.md §7.1).
struct DrawPayload2D {
    ayt::math::FVector2 sourceRectMin{0.0f, 0.0f};  // UV-space source rect (min corner)
    ayt::math::FVector2 sourceRectMax{1.0f, 1.0f};  // UV-space source rect (max corner)
    ayt::math::FVector4 tintRGBA{1.0f, 1.0f, 1.0f, 1.0f};
    ayt::math::FVector2 atlasTexelSize{0.0f, 0.0f}; // inverse atlas dimensions
    uint8_t  flip = 0;          // 1 = horizontal, 2 = vertical (SpriteFlip bit semantics)
    uint8_t  reserved[3] = {};
    uint32_t packedSortKey = 0; // (layer << 24) | (sortingKey & 0x00FFFFFF)
    // Tail-appended routing discriminator. SceneOverlay preserves the legacy
    // alpha-blended/no-depth lane; WorldLit is consumed by GBuffer using the
    // main world camera and is excluded from the overlay pass.
    RenderDomain2D renderDomain = RenderDomain2D::SceneOverlay;
    UvMapping2D uvMapping = UvMapping2D::SourceRectBottomLeft;
    TilemapSamplingQuality samplingQuality = TilemapSamplingQuality::Linear;
    uint8_t reservedDomain = 0;
};

struct DrawItem {
    MeshHandle     mesh;
    MaterialHandle material;
    ayt::math::Float4x4 world = ayt::math::Float4x4::identity();
    const ayt::math::Float4x4* boneMatrices = nullptr;
    uint32_t                   jointCount   = 0;
    int32_t                    sortKey      = 0;
    ShadowFlags                shadowFlags  = kShadowCastAndReceive;
    // When true, TransparentPass draws the mesh's projected silhouette and
    // composites a fixed-width screen-space outer border after Present.
    bool                       outlineHull  = false;
    // Original mesh world retained for hosts that still pass a legacy padded
    // selection world. New editor hosts leave this disabled.
    bool                       hasOutlineDepthWorld = false;
    ayt::math::Float4x4        outlineDepthWorld = ayt::math::Float4x4::identity();
    // CM-1 (2026-08-11) — per-instance 2D data. Append-only borrowed
    // pointer, mirroring boneMatrices: when non-null, Forward2DOpaquePass
    // draws this item on the 2D lane. Lifetime contract (same as
    // SceneLights / boneMatrices): the pointed-to DrawPayload2D must
    // remain valid across the synchronous render() call. Default
    // nullptr ⇒ pre-CM-1 behavior — 3D passes never see this field.
    //
    // §P1 L3 (2026-08-24) — lifetime contract is a HOST responsibility.
    // The DrawPayload2D* is borrowed; if the host frees the backing
    // memory before render() returns, the pass will read freed data
    // (UB / crash). Two safe shapes:
    //   1) Heap-allocate per-frame with shared ownership and pass via
    //      std::shared_ptr<const DrawPayload2D> through a wrapper.
    //   2) Pool the payload alongside the DrawItem so the host's
    //      scene-builder owns both for the full frame.
    // Today the engine does neither; tests that exercise Forward2D
    // allocate payload on the stack of the scene-builder lambda and
    // rely on render() being synchronous, which is true but undocumented.
    const DrawPayload2D*       payload      = nullptr;
    // Optional submesh index range. Tail-appended to preserve every existing
    // DrawItem field offset. indexCount == 0 keeps the whole-mesh contract;
    // otherwise passes submit this clamped slice.
    uint32_t                   firstIndex   = 0;
    uint32_t                   indexCount   = 0;
    // Optional draw-local slot -> global pose index table. When null,
    // jointCount addresses the first matrices directly (legacy/procedural).
    const uint32_t*            boneRemap = nullptr;
    // Bounds for validating boneRemap. Required whenever boneRemap is set.
    uint32_t                   skeletonJointCount = 0;
    // Stable host-side identity used only to match this draw with its
    // previous rendered frame. Zero disables temporal history for this draw:
    // without identity, static and moving surfaces cannot be distinguished.
    // Multiple submeshes of one object should share the same id.
    uint64_t                   motionObjectId = 0;
    // Borrowed batch data must outlive synchronous render(); particle draws cast no shadows.
    const ParticleDrawData* particleBatch = nullptr;
    /// Disable for custom vertex displacement with no conservative mesh bounds.
    /// Skin/morph/particle/2D/selection draws already bypass static culling.
    bool allowFrustumCulling = true;
    /// 3D visibility membership; 2D payloads use their existing packed layer.
    uint32_t cameraLayerMask = 1u;
    /// Optional presentation provenance for editor diagnostics; never a rendering authority.
    uint32_t sourceEntityId=0;
    uintptr_t sourceWorld=0;
    /// Zero is unpartitioned legacy content. Explicit portal views may select
    /// one region; items in other regions are not visible through that view.
    uint32_t spaceRegionId=0;
};

// Camera used by the camera-overlay 2D composition domain. It is independent
// from FrameContext's perspective camera so one RenderScene can contain 3D
// geometry and 2D sprites/tilemaps in the same frame. `valid == false` keeps
// legacy callers on the frame camera.
struct OverlayCamera2D {
    ayt::math::Float4x4 view       = ayt::math::Float4x4::identity();
    ayt::math::Float4x4 projection = ayt::math::Float4x4::identity();
    uint32_t             layerMask = 0xFFFFFFFFu;
    bool                 valid     = false;
};

// RenderScene crosses static-library boundaries. DrawItem is intentionally a
// public value type, so every consumer must be rebuilt when its layout changes.
struct SceneLights;

class RenderScene {
public:
    enum class DrawDataOwnership {
        Borrowed,
        OwnedCpu,
    };

    /// OwnedCpu copies pointer-backed CPU data at add(), while the producer's
    /// arrays are still alive. Copies of this scene share immutable backing.
    /// GPU stream callbacks and mesh/material handles are NOT resource leases:
    /// an owner-thread resource fence is still required before asynchronous use.
    RenderScene() = default;
    explicit RenderScene(DrawDataOwnership ownership)
        : _ownership(ownership) {}

    RenderScene(const RenderScene&) = default;
    RenderScene(RenderScene&&) noexcept = default;
    RenderScene& operator=(const RenderScene& other) {
        if (this != &other) {
            RenderScene copy(other);
            swap(copy);
        }
        return *this;
    }
    RenderScene& operator=(RenderScene&&) noexcept = default;
    void swap(RenderScene& other) noexcept {
        _items.swap(other._items);
        std::swap(_overlayCamera2D, other._overlayCamera2D);
        std::swap(_ownership, other._ownership);
        _ownedDrawData.swap(other._ownedDrawData);
    }

    void clear() {
        _items.clear();
        _ownedDrawData.clear();
        _overlayCamera2D = {};
    }

    void add(const DrawItem& item);
    // Shares a precomputed full skeleton across sections, including in a
    // borrowed scene. The owner must back item.boneMatrices.
    void add(const DrawItem& item,
             const std::shared_ptr<const std::vector<ayt::math::Float4x4>>& skinOwner);
    /// Copy a bounded, immutable lighting snapshot into this scene packet.
    /// A present empty snapshot explicitly disables direct lights; no snapshot
    /// preserves the renderer Host's existing light/fallback policy. Copies of
    /// RenderScene share this backing safely. Count above capacity is refused.
    bool setSceneLights(const SceneLights& lights);
    void clearSceneLights() noexcept;
    /// Borrowed immutable view, valid until this packet's lighting is replaced
    /// or cleared, or the packet is destroyed. Never retain across mutations.
    const SceneLights* sceneLights() const noexcept;

    [[nodiscard]] DrawDataOwnership drawDataOwnership() const noexcept {
        return _ownership;
    }
    /// Reports the borrowed GPU-stream boundary even in an OwnedCpu scene.
    /// This is a necessary check, not a complete asynchronous-safety guarantee.
    [[nodiscard]] bool hasBorrowedGpuStreams() const noexcept;

    void add(MeshHandle mesh, MaterialHandle material,
             const ayt::math::Float4x4& world = ayt::math::Float4x4::identity())
    {
        DrawItem item;
        item.mesh         = mesh;
        item.material     = material;
        item.world        = world;
        item.boneMatrices = nullptr;
        item.jointCount   = 0;
        item.sortKey      = 0;
        item.shadowFlags  = kShadowCastAndReceive;
        add(item);
    }

    void add(MeshHandle mesh, MaterialHandle material,
             const ayt::math::Float4x4& world,
             const ayt::math::Float4x4* boneMatrices,
             uint32_t jointCount)
    {
        DrawItem item;
        item.mesh = mesh;
        item.material = material;
        item.world = world;
        item.boneMatrices = boneMatrices;
        item.jointCount = (boneMatrices != nullptr) ? jointCount : 0;
        item.shadowFlags = kShadowCastAndReceive;
        add(item);
    }

    const std::vector<DrawItem>& items() const noexcept { return _items; }
    bool empty() const noexcept { return _items.empty(); }

    void setOverlayCamera2D(const ayt::math::Float4x4& view,
                            const ayt::math::Float4x4& projection,
                            uint32_t layerMask = 0xFFFFFFFFu) noexcept
    {
        _overlayCamera2D.view = view;
        _overlayCamera2D.projection = projection;
        _overlayCamera2D.layerMask = layerMask;
        _overlayCamera2D.valid = true;
    }

    void clearOverlayCamera2D() noexcept { _overlayCamera2D = {}; }
    bool hasOverlayCamera2D() const noexcept { return _overlayCamera2D.valid; }
    const OverlayCamera2D& overlayCamera2D() const noexcept {
        return _overlayCamera2D;
    }

private:
    std::vector<DrawItem> _items;
    // ABI note: RenderScene crosses static-library boundaries. Keep this
    // field tail-appended and clean-rebuild every consumer after changes.
    OverlayCamera2D _overlayCamera2D{};
    struct OwnedDrawData;
    DrawDataOwnership _ownership = DrawDataOwnership::Borrowed;
    // Packet lighting, when present, occupies the first immutable CPU backing
    // record; draw backing follows. This keeps metadata lookup O(1) without
    // changing RenderScene layout across static-library boundaries.
    std::vector<std::shared_ptr<const OwnedDrawData>> _ownedDrawData;
};

// §P5.5 A (2026-07-23) — host-facing multi-light DataSource. Drives
// the Deferred LightingPass's accumulation loop (see
// d:\Projects\AYRuntime\AYRenderer\src\detail\LightingPass.cpp).
//
// Constraints (cutsheet §5.3 red line + §5.5 cleanup notes + §10):
//   - ❌ NEVER reintroduce RenderScene::Light (永久退休 per §5.5).
//   - ❌ NEVER add fields to FrameContext (FrameContext stays
//     pure per-frame state).
//   - ✅ Lives on the *host* side; renderer consumes a const borrowed
//     pointer via PassExecContext::sceneLights — lifetime is the
//     host's responsibility, exactly like PassExecContext::shadowPass
//     / gbufferPass / lightingPass borrowed pointer pattern (cutsheet
//     pass-lessons-from-deferred.md:329 + execution-plan.md:94-98).
//   - ✅ POD-only (LightType + FVector3 + scalars); no GPU types.
//
// Layout (light type tag introduced in §P5.5 A):
//   - `LightType { Directional=0, Point=1, Spot=2 }` enum — A only
//     emits `Directional` to the GPU (`record[i].w = 0.0`); B will
//     branch CPU-side per type (directional = -direction, point/spot
//     = +position) and activate full attenuation / spot cone math.
//     Today A keeps `type == Directional` for every default-constructed
//     Light so behaviour is byte-equivalent to B7's 8-directional path.
//   - Each Light carries direction (Directional only), position
//     (Point/Spot only — A leaves it zero), color (all types).
//   - Host fills the lights vector by calling `add(...)` per light;
//     the renderer mirrors them into the Phoskia UBO record array
//     each frame.
//
// Capacity rule:
//   - kMaxSceneLights is the hard ceiling; add() past the cap is a
//     silent no-op (host code that's already at the cap on
//     Editor Play is a debug-only concern; runtime breakage
//     avoidance is more important than loud assertion here).
//   - Default-constructed SceneLights is a no-op DataSource
//     (count=0) — exactly the same shape as B5's single light
//     driven via FrameContext (cutsheet deferred-pass.md:191
//     "1 盏方向光是 B5 ship 形态, 多光走 ctx.lights").
//
// §P5.5 A source-compat: `using DirectionalLight = Light;` is kept so
// any host code / test that still references the B7 name keeps
// compiling unchanged. `Light { type=Directional, direction=B5-default,
// color=white }` default-constructor matches the pre-A
// `DirectionalLight { direction=B5-default, color=white }` byte-for-byte.
constexpr uint32_t kMaxSceneLights = 8;

enum class LightType : uint8_t {
    Directional = 0,
    Point       = 1,
    Spot        = 2,
};

// §P5.5 A POD — single LightType byte + 3×FVector3 (= 1 + 12 + 12 + 12
// = 37 bytes; C++ struct alignment pads to 40 on MSVC with no trailing
// vec3 padding needed). Field order is chosen for stability across
// binary reads (`LightType` first, then vec3 dir / pos / color).
//
// §P5.5 B (2026-07-23) — POD widened with per-light params
// (`range` / `intensity` / `coneCosInner` / `coneCosOuter`) and
// `spotDirection` for Spot light type. A's 4 fields stay intact;
// the new fields are appended in std140-friendly order (4 × float32
// then 1 × FVector3 = 12B) so the C++ struct stays 4-byte aligned
// and `sizeof(Light) ≈ 68` on MSVC. `static_assert` ceiling bumped
// from `≤ 64` to `≤ 96` to give room for the B fields; std140
// single-block read breaks on some backends around 128B, so `≤ 96`
// is the last comfortable plateau before a POD restructure.
//
// Field layout (verified at compile time on MSVC):
//   - bytes [0,  4): LightType byte + 3 padding (struct alignment
//                     forces next field to offset 4)
//   - bytes [4, 16): direction (FVector3, 12B)
//   - bytes [16,28): position (FVector3, 12B)
//   - bytes [28,40): color (FVector3, 12B)
//   - bytes [40,44): range (float32)
//   - bytes [44,48): intensity (float32)
//   - bytes [48,52): coneCosInner (float32)
//   - bytes [52,56): coneCosOuter (float32)
//   - bytes [56,68): spotDirection (FVector3, 12B)
//   - bytes [68,72): castShadow (uint8 / bool + 3 padding to align float)
//   - bytes [72,76): shadowBias (float32)
//   - bytes [76,80): trailing pad to next 8-byte boundary
//                  → final sizeof = 80B (well under ≤ 96 cap)
struct Light {
    LightType             type      = LightType::Directional;
    ayt::math::FVector3   direction = ayt::math::FVector3(0.3f, -0.8f, -0.4f);
    ayt::math::FVector3   position  = ayt::math::FVector3(0.0f, 0.0f, 0.0f);
    ayt::math::FVector3   color     = ayt::math::FVector3(1.0f, 1.0f, 1.0f);
    // §P5.5 B (2026-07-23) — Point + Spot per-light params.
    // Directional lights leave all 4 fields default (range = 0
    // = ignored, intensity = 1.0 = no attenuation scaling,
    // coneCosInner/Outer = 0 = not a spot). Phoskia FS gates on
    // `dirs[i].w = LightType` before reading these (cutsheet
    // §P5.5 C #1 footgun's fix — forward-declared in A's CPU
    // pack code at LightingPass.cpp:633).
    float                 range          = 0.0f;   // Point/Spot cutoff (m)
    float                 intensity      = 1.0f;   // Point/Spot strength multiplier
    float                 coneCosInner   = 0.0f;   // Spot inner cone cos
    float                 coneCosOuter   = 0.0f;   // Spot outer cone cos
    ayt::math::FVector3   spotDirection  = ayt::math::FVector3(0.0f, -1.0f, 0.0f);
    // §P5.5 C (2026-07-23) — per-light shadow opt-in + bias override.
    // Default castShadow=false ⇒ pre-C behavior (single key-light
    // shadow multiply path, lights[1..7] unshadowed). When true,
    // ShadowPass renders this light's caster pass and uploads the
    // light-space VP into shadowAtlasRects[slot] + lightViewProjs[slot]
    // for LightingPass to consume. shadowBias is per-light override
    // in ndc01 units (0 ⇒ use the global `shadowBias` uniform
    // uploaded by RenderPass::tryBindShadowSampler).
    //
    // Point omni-shadow remains unsupported: Point castShadow=true is logged
    // and skipped (its lighting contribution stays fully lit). Spot occupies
    // one atlas tile with a perspective cone projection. The first ordered
    // Directional caster may use two extra stabilized CSM tiles in deferred
    // Lighting; the original one-slot projection remains its far/legacy
    // fallback for forward and custom receiver shaders.
    bool                  castShadow     = false;
    float                 shadowBias     = 0.0f;

    // Construction helper for the host pattern that pre-§P5.5 A used:
    //   sceneLights.add(DirectionalLight{ direction, color });
    // — keep accepted even after the `DirectionalLight` rename:
    static Light directional(const ayt::math::FVector3& dir,
                            const ayt::math::FVector3& col) noexcept
    {
        Light l;
        l.type      = LightType::Directional;
        l.direction = dir;
        l.color     = col;
        return l;
    }

    // §P5.5 B (2026-07-23) — Point factory (mirror `directional()`).
    // Defaults spotDirection / coneCosInner / coneCosOuter to neutral
    // values; Point lights ignore these (FS branch on `ltype < 1.5`
    // never reads `spotDir[]` or `coneCos*`).
    static Light point(const ayt::math::FVector3& pos,
                       float range,
                       float intensity,
                       const ayt::math::FVector3& col) noexcept
    {
        Light l;
        l.type        = LightType::Point;
        l.position    = pos;
        l.range       = range;
        l.intensity   = intensity;
        l.color       = col;
        return l;
    }

    // §P5.5 B (2026-07-23) — Spot factory (mirror `directional()`).
    // Spot direction is `dir` (normalized inside the FS); cone falloff
    // uses `coneCosInner` (full-intensity threshold) and
    // `coneCosOuter` (zero-intensity threshold) with smoothstep
    // interpolation between them.
    static Light spot(const ayt::math::FVector3& pos,
                      const ayt::math::FVector3& dir,
                      float range,
                      float intensity,
                      float coneCosInner,
                      float coneCosOuter,
                      const ayt::math::FVector3& col) noexcept
    {
        Light l;
        l.type           = LightType::Spot;
        l.position       = pos;
        l.spotDirection  = dir;
        l.range          = range;
        l.intensity      = intensity;
        l.coneCosInner   = coneCosInner;
        l.coneCosOuter   = coneCosOuter;
        l.color          = col;
        return l;
    }

    // §P5.5 C (2026-07-23) — fluent opt-in helpers for per-light
    // shadow. Mirror the existing directional/point/spot factories;
    // default castShadow=false + shadowBias=0, callers opt-in by
    // mutating the returned Light (e.g.
    //   sceneLights.add(Light::spot(...).withShadow(0.005f));).
    Light& withShadow(float bias = 0.0f) noexcept {
        castShadow = true;
        shadowBias = bias;
        return *this;
    }
};

static_assert(sizeof(Light) <= 128,
              "§P5.5 C: Light POD size budget — keep ≤ 128B (std140 "
              "single-block read starts to break on some backends past "
              "that). If this trips, restructure the POD; do NOT just "
              "raise the cap. Verified measured sizeof = 80B with the "
              "current field order on MSVC x64.");

// §P5.5 A source-compat alias — B7 hosts / Test_B7 references
// `DirectionalLight` directly. The alias keeps compile success
// without source edits.
using DirectionalLight = Light;

// §Skybox0 (2026-07-23) — host-facing Skybox DataSource.
// Single equirect texture (current default) OR single cube map
// (§P5.5 D). Lives on the host; renderer borrows via
// PassExecContext::skySource — mirror SceneLights borrowed-ptr
// pattern.
//
// Constraints (cutsheet §10 pass-lessons-from-deferred.md + §Skybox0 +
// §P5.5 D):
//   - ❌ NO bgfx:: types in this header (public surface; mirror Light).
//   - ❌ NO RenderScene mutation (sky is a *scene-exterior* property,
//     like SceneLights — RenderScene holds only DrawItems).
//   - ✅ POD-only (enum + TextureHandle); no allocators, no strings,
//     no GPU types.
//   - ✅ Borrowed-ptr pattern: host owns the SkySource instance,
//     passes its address into Renderer::setSkySource(); the renderer
//     reads the pointer through PassExecContext::skySource per frame
//     without copying. Lifetime contract: the SkySource must remain
//     valid across any in-flight render() call (easiest lifetime =
//     a host member, populated once at startup or per scene change).
//
// MVP A scope (equirect only, 2026-07-23):
//   - `kind == Equirect` ⇒ SkyboxPass renders via `texture2d skyEquirect`.
//
// §P5.5 D (2026-07-23) — CubeMap kind upgraded to a real
// `samplerCube` path. The previously reserved `uint64_t cubeReserve`
// placeholder is upgraded to `TextureHandle cubeMap` (TextureHandle
// already in AYRenderer/RenderTypes.h; no new public type). The renderer
// drives the cube kind via TWO inputs:
//   1. `SkySource::kind` (host-declared scene state; default Equirect)
//   2. `Renderer::setSkySourceCube(TextureHandle)` — host uploads the
//      cube handle. Valid cube ⇒ CubeMap path; invalid/cleared ⇒
//      fallback to equirect.
// Hard rule: the two paths are MUTUALLY EXCLUSIVE per frame — never
// "each draws half". A valid cube handle always wins.
enum class SkySourceKind : uint8_t {
    Equirect = 0,  // 2D panoramic sphere (current default).
    CubeMap  = 1,  // samplerCube — §P5.5 D ships the cube path
                   // (SkyboxPass FS dual-kind + LightingPass ambient
                   // cube lookup).
};

struct SkySource {
    SkySourceKind kind = SkySourceKind::Equirect;
    TextureHandle equirect{};  // 2D equirect texture (kind==Equirect)
    // §P5.5 D (2026-07-23) — cube sampler handle. Replaces the
    // pre-D `uint64_t cubeReserve` placeholder (was a reserved field
    // with no semantics; now holds a real TextureHandle). Host
    // uploads the handle via Renderer::setSkySourceCube() — see
    // AYRenderer.h for the upload contract and the
    // invalid-handle-clears-the-path semantics.
    TextureHandle cubeMap{};

    bool hasEquirect() const noexcept { return equirect.isValid(); }
    // §P5.5 D — cube-side presence predicate. The renderer treats
    // `setSkySourceCube` as the source of truth for whether the cube
    // path is active (the cube handle is stored on Renderer::Impl,
    // not in SkySource — mirror equirect borrowed-ptr pattern + the
    // cube handle is a host-owned Resource). SkySource::cubeMap
    // exists so the host can introspect its own state (e.g. the
    // UI scene tree listing the active sky); isActive() does NOT
    // read it directly.
    bool hasCubeMap()  const noexcept { return cubeMap.isValid(); }
    // §P5.5 D — isActive() branches on kind. Equirect path unchanged
    // (A-ship). CubeMap path requires the cubeMap handle to be valid
    // AND the host to have called Renderer::setSkySourceCube with a
    // valid handle (see LightingPass::execute + SkyboxPass::execute
    // for the dual-guard). The SkySource::kind alone is not
    // sufficient — a CubeMap SkySource with no uploaded cube handle
    // early-returns 0 on SkyboxPass and uploads cubeActive=0 on
    // LightingPass, preserving the equirect/pre-D fallback.
    bool isActive()    const noexcept {
        return (kind == SkySourceKind::Equirect && hasEquirect())
            || (kind == SkySourceKind::CubeMap  && hasCubeMap());
    }
};

struct SceneLights {
    Light     lights[kMaxSceneLights]{};
    uint32_t  count = 0;

    // Append one light. Returns the assigned slot index, or
    // UINT32_MAX if full (host code beyond kMaxSceneLights gets a
    // soft no-op rather than OOB — debug-only concern per the
    // capacity rule above).
    uint32_t add(const Light& light) noexcept
    {
        if (count >= kMaxSceneLights) {
            return UINT32_MAX;
        }
        lights[count] = light;
        return count++;
    }

    bool empty() const noexcept { return count == 0; }
};

} // namespace ayt::render
