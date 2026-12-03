#pragma once
// AYRenderer.h — engine renderer entry (pimpl; no bgfx in this header)

#include "AYRenderer/ColorStylizationSettings.h"
#include "AYRenderer/PbrSurfaceSettings.h"
#include "AYRenderer/RenderScene.h"
#include "AYRenderer/RenderTypes.h"
#include "AYRenderer/SsrSettings.h"
#include "AYRenderer/ScreenSpaceIndirect.h"
#include "AYRenderer/LensEffects.h"
#include "AYRenderer/VolumetricSettings.h"
#include "AYRenderer/CloudSettings.h"
#include "AYRenderer/VolumetricDensity.h"
#include "AYRenderer/DeferredDecal.h"
#include "AYRenderer/CameraViews.h"
#include "AYRenderer/PerformanceLighting.h"

#include "AYMath/MathTypes.h"
#include "AYMath/MathUtils.h"

#include <cstdint>
#include <memory>
#include <string>
#include <span>

namespace ayt::shader {
class ShaderResourcePool;
}
namespace ayt::resource { class Material; }

namespace ayt::render
{

class UIRenderBackend;
class RendererSubSystem;
struct PreviewSceneCamera;
struct PreviewSceneSettings;
struct MeshSubmissionInfo;
struct ResourceResidencySnapshot;
struct ResourceLogicalPayloadObservation;

namespace detail {
class BGFXAdapter;
class RenderTargetPool;
class GpuPointContext;
class GpuPointState;
struct CameraViewsTestAccess;
}


enum class DebugDrawVisibility : uint8_t { Visible, FrustumCulled, CullingBypassed, InvalidHandles, MissingMaterial };
struct RenderDebugDraw {
    uint32_t entityId=0; uintptr_t world=0; uint64_t mesh=0;
    DebugDrawVisibility visibility=DebugDrawVisibility::Visible;
    bool boundsValid=false,deformed=false;
    ayt::math::FVector3 corners[8]{};
};
struct RenderDebugSnapshot {
    uint64_t frame=0; size_t dropped=0;
    std::vector<RenderDebugDraw> draws;
    SceneLights lights;
    std::vector<ayt::math::Float4x4> shadowViewProjections;
    bool homogeneousDepth=false,shadowsEnabled=false;
};

// High-level renderer: frame loop, resource handles, draw submission.
// GPU backend details live in src/detail/ only.
class Renderer {
    friend struct detail::CameraViewsTestAccess;
    friend class RendererSubSystem;
public:
    Renderer();
    ~Renderer();

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;
    Renderer(Renderer&&) noexcept;
    Renderer& operator=(Renderer&&) noexcept;

    /// Initializes the device and matching production shader packages beside
    /// the executable. Published games/Release default never invoke shaderc; missing,
    /// stale or corrupt packages fail real-device initialization with a report.
    /// Debug development and an explicit authoring editor role retain source
    /// compilation/hot reload; authoring installs carry relative compiler tools.
    bool initialize(const InitDesc& desc);
    void shutdown();
    bool isInitialized() const noexcept;
    /// Advanced integration cache identity, unique across successful device contexts.
    /// Zero while uninitialized; changes after shutdown/reinitialize and follows moves.
    /// This is neither a resource content revision nor a GPU lease. Owner-thread only.
    uint64_t resourceContextId() const noexcept;

    /// Clear RGB is a finite, clamped scene-linear background on both main
    /// pipelines; tone mapping and color effects include uncovered pixels.
    void beginFrame(const ClearDesc& clear = {});
    // Full-window clear on view 0; subsequent render() draws 3D on view 1 with CLEAR_NONE.
    // Use with UIRenderBackend so chrome pixels are not left uncleared.
    // Main scene background uses the same RGB through post-processing; pixels
    // outside the scene viewport keep the raw window clear and are not styled.
    void beginCompositeFrame(const ClearDesc& clear, uint16_t fbWidth, uint16_t fbHeight);
    void render(const RenderScene& scene);
    /// Submit up to 16 independent Forward views in one frame. Validates the entire batch
    /// before submission; each view owns a GPU view range, sorting and visibility context.
    /// One successful batch per begin/end frame; repeated submission fails without writes.
    /// Deferred post effects/temporal histories and editor overlays remain on render().
    bool renderViews(std::span<const CameraRenderView> views);
    /// Acquire a sampleable RGBA8 + depth output; dimensions are pixels. Failure returns zero.
    CameraOutputHandle createCameraOutput(uint16_t width, uint16_t height);
    /// Borrow the color texture for material/UI sampling until destroyCameraOutput/shutdown.
    TextureHandle cameraOutputTexture(CameraOutputHandle output) const noexcept;
    /// Queue an asynchronous copy of a camera output rendered in this frame.
    /// Call after renderViews and before endFrame. At most three requests and
    /// 32 MiB of staging data may be in flight; zero means unsupported/full.
    CameraReadbackHandle requestCameraOutputReadback(CameraOutputHandle output);
    /// Poll on the Renderer owner thread in subsequent frames. Ready consumes
    /// the handle and moves a premultiplied RGBA8 frame into output. Pending and
    /// Invalid leave output intact. The host owns the resulting CPU frame.
    CameraReadbackStatus pollCameraOutputReadback(CameraReadbackHandle handle,
                                                  CameraReadbackFrame& output);
    /// Discard a request while retaining its GPU destination until completion.
    void discardCameraOutputReadback(CameraReadbackHandle handle) noexcept;
    /// Project a previously rendered child camera output onto a portal quad.
    /// The quad's screen coordinates determine sample coordinates. Use a
    /// distinct material per output; producer views render before consumers.
    MaterialHandle createPortalSurfaceMaterial(CameraOutputHandle output);
    /// Release color/depth storage and invalidate the handle; stale handles are harmless.
    void destroyCameraOutput(CameraOutputHandle output);
    /// Bounded owned last-main-render diagnostics. Disabled by default; owner thread only.
    void setDebugCaptureEnabled(bool enabled);
    RenderDebugSnapshot debugSnapshot() const;
    /// Conservative static-mesh and Deferred projector culling defaults on.
    /// Shadows remain independent. Disable for comparisons or unbounded deformation.
    void setFrustumCullingEnabled(bool enabled);
    bool frustumCullingEnabled() const noexcept;
    /// Merge contiguous compatible rigid opaque GBuffer/shadow submissions.
    /// Transparent, skinned, cutout and custom Forward draws retain their order.
    void setRigidInstancingEnabled(bool enabled);
    bool rigidInstancingEnabled() const noexcept;
    void endFrame();

    void resize(uint32_t width, uint32_t height);
    void setViewportRect(uint16_t x, uint16_t y, uint16_t width, uint16_t height);

    /// Owner-thread upload. Rejects vertex/index byte counts outside the
    /// adapter's 32-bit range before reading source buffers; optional
    /// wireframe uploads are checked against the same limit.
    MeshHandle createMesh(const void* vertices,
                          uint32_t vertexCount,
                          const VertexLayoutDesc& layout,
                          const uint16_t* indices,
                          uint32_t indexCount);
    /// Same pre-read byte-bound validation, including optional wireframe data.
    MeshHandle createMesh32(const void* vertices,
                            uint32_t vertexCount,
                            const VertexLayoutDesc& layout,
                            const uint32_t* indices,
                            uint32_t indexCount);
    /// Advanced host upload option: false omits feature-line extraction and its GPU index buffer.
    /// Solid rendering/bounds are preserved; global wireframe falls back to solid for this mesh.
    /// Copies input data on the renderer owner thread. Existing five-argument uploads keep wireframe enabled.
    MeshHandle createMesh32(const void* vertices,
                            uint32_t vertexCount,
                            const VertexLayoutDesc& layout,
                            const uint32_t* indices,
                            uint32_t indexCount,
                            bool buildWireframe);
    MeshHandle loadMesh(const std::string& path);
    /// Submission-owner query for the metadata published with this uploaded mesh.
    /// Reload success replaces GPU buffers and this immutable snapshot together;
    /// failure preserves both. Null for missing handles and raw/procedural meshes.
    /// A retained snapshot owns CPU metadata only; it never keeps GPU buffers alive.
    std::shared_ptr<const MeshSubmissionInfo> meshSubmissionInfo(MeshHandle mesh) const noexcept;
    /// Submission-owner table-presence query for a handle from the current
    /// resource context. Does not validate foreign numeric ids, shader readiness,
    /// or acquire a GPU lease. Use resourceContextId before reusing cached handles.
    bool isMaterialResident(MaterialHandle material) const noexcept;
    bool hasMorphTargets(MeshHandle mesh) const noexcept;
    uint32_t morphTargetCount(MeshHandle mesh) const noexcept;
    std::string morphTargetName(MeshHandle mesh, uint32_t targetIndex) const;
    bool setMorphWeight(MeshHandle mesh, uint32_t targetIndex, float weight);
    bool setMorphWeight(MeshHandle mesh, const std::string& targetName, float weight);
    float morphWeight(MeshHandle mesh, uint32_t targetIndex) const noexcept;
    MeshHandle createUnitCube();
    /// Unit cube with UVs and a face-local normal/tangent basis for lit materials.
    MeshHandle createTexturedUnitCube();
    // CM-1 (2026-08-11) — unit quad in the XY plane (z=0), UV (0,0)..(1,1),
    // 2 triangles / 6 indices. Mirrors createUnitCube laziness: returns
    // an invalid handle on uninitialized adapter. The 2D lane
    // (Forward2DOpaquePass) draws every tile / sprite through this mesh
    // + a per-draw DrawPayload2D.
    MeshHandle createUnitQuad();
    /// Advanced 2D Host: fixed-topology mutable SceneOverlay mesh. Vertices
    /// are local XY and final UVs; 3..4096 vertices and at most 24576
    /// triangle indices. UVs require DrawPayload2D::uvMapping=BakedAtlas.
    /// Only the Forward2D overlay pass consumes it. Destroy the MeshHandle
    /// when the owning presentation layer is removed.
    MeshHandle createDynamicMesh2D(const DynamicVertex2D* vertices,
        uint32_t vertexCount, const uint16_t* indices, uint32_t indexCount);
    /// Rewrite all vertices on an existing dynamic mesh, keeping topology.
    /// Invalid handles/counts/coordinates preserve the previous GPU version.
    bool updateDynamicMesh2D(MeshHandle mesh, const DynamicVertex2D* vertices,
        uint32_t vertexCount);

    MaterialHandle createMaterialFromPhoskia(const std::string& source,
                                             const std::string& cacheKey = "");
    MaterialHandle createMaterialFromBgfxSc(const std::string& vertexSc,
                                            const std::string& fragmentSc,
                                            const std::string& varyingDefSc,
                                            const std::string& cacheKey = "");
    /// Create an independent material from a UTF-8 Phoskia file path.
    /// Source compilation follows the configured runtime/package policy;
    /// compiled programs may be shared. Destroy the material when finished.
    MaterialHandle createMaterialFromFile(const std::string& path);
    /// Advanced Host: upload an independent concrete resource snapshot for
    /// authoring previews, using the same supported parameters as loadMaterial.
    /// ownerPath resolves shader/texture references; the input is consumed
    /// synchronously and is never adopted or registered in the material cache.
    /// Destroy the returned material when finished; shared texture resources
    /// remain Renderer-owned. Compiled programs are shared with Scene materials;
    /// destroying a snapshot preserves programs still used by another material.
    /// StandardLit resource factors omitted by a file use per-instance defaults
    /// (metallic 0, roughness .5, AO/opacity/normal-Y 1, emission 0).
    /// Material file edits require a fresh snapshot.
    MaterialHandle createMaterialFromResource(const ayt::resource::Material& material,
                                              const std::string& ownerPath);
    MaterialHandle loadMaterial(const std::string& path);
    // Creates a shared 2D surface material. WorldLit2D opaque/cutout draws
    // consume it in GBuffer; SceneOverlay keeps using ordinary Phoskia
    // materials. Missing optional maps resolve to renderer-owned fallbacks.
    MaterialHandle createMaterial2D(const Material2DDesc& desc,
                                    const std::string& cacheKey = "");

    TextureHandle createTextureFromRgba8(uint32_t width, uint32_t height,
                                         const uint8_t* pixels,
                                         const std::string& cacheKey = "");
    // Mutable RGBA8 texture for per-frame CPU→GPU uploads (AYVideo V3
    // frame texture bridge). Not cache-keyed — each call is a new GPU
    // resource. Pair with updateTextureFromRgba8 each present tick.
    TextureHandle createDynamicTextureRgba8(uint32_t width, uint32_t height);
    // Full-rect pixel rewrite. Returns false when the handle is invalid,
    // not dynamic, size-mismatched, or pixels is null.
    bool updateTextureFromRgba8(TextureHandle texture, const uint8_t* pixels);
    /// Advanced Host: six tightly packed RGBA8 faces in +X,-X,+Y,-Y,+Z,-Z order.
    /// Base level only; the caller supplies size*size*4*6 readable bytes.
    /// Size must fit uint16 and the device; the six-face upload is at most
    /// 256 MiB. Invalid requests are rejected before cache lookup or copying.
    /// Noop returns invalid. Renderer owns the GPU and retained CPU face copy.
    TextureHandle createCubeTextureFromRgba8(uint32_t size,
                                             const uint8_t* rgba8Faces,
                                             const std::string& cacheKey = "");
    TextureHandle createTextureFromFile(const std::string& path,
                                        const std::string& cacheKey = "");
    TextureHandle loadTexture(const std::string& path);
    // Color maps should request sRGB; normal/roughness/data maps must request
    // linear. Sampling mode participates in the renderer cache key.
    TextureHandle loadTexture(const std::string& path, bool srgb);

    void setMaterialColor(MaterialHandle material, const char* propertyName,
                          float r, float g, float b, float a = 1.0f);

    // U1 — material-level blend mode. Default = Opaque for all
    // materials created before this PR (no behavior change). Set to
    // A transparent BlendMode (Alpha/Additive) makes TransparentPass submit it.
    // with BGFX_STATE_BLEND_ALPHA in its second-pass slot. No-op on
    // unknown handle.
    void setMaterialBlendMode(MaterialHandle material, BlendMode blendMode);

    /// Selects the opaque Deferred lighting model: StandardLit, Unlit,
    /// ToonLit, or SoftDiffuseLit. ToonLit quantizes direct light into four
    /// bands; SoftDiffuseLit broadens direct diffuse at grazing angles but
    /// retains PBR specular. It is not subsurface scattering or transmission.
    /// Forward, transparent and custom shader paths keep their existing look.
    /// Coverage remains independent from the model in the GBuffer.
    void setMaterialModel(MaterialHandle material, MaterialModel model);

    // P2.1 diagnostics and host-side surface overrides. alphaMode uses the
    // resource contract values: 0=Opaque, 1=Mask, 2=Blend.
    /// 0=Opaque, 1=Mask, 2=Blend. Mask cutoff applies to the built-in PBR
    /// Forward and Deferred paths and their alpha-aware shadow/motion replay.
    /// Cutoff clamps to 0..1 (non-finite -> .5); non-Mask PBR draws reset it to 0.
    void setMaterialSurfaceProperties(MaterialHandle material, int alphaMode,
                                      float alphaCutoff, bool doubleSided);

    void setMaterialFloat(MaterialHandle material, const char* uniformName, float value);
    /// Advanced Host PBR override; copied/sanitized on the submission owner thread.
    /// Persists through .mat parameters uvTransform(Float4), normalStrength(Float)
    /// and roughnessBias(Float). Missing/invalid handles are safe no-ops/defaults.
    /// Default controls are also supplied to legacy materials on each draw.
    void setMaterialPbrSurfaceSettings(MaterialHandle material,const PbrSurfaceSettings& settings);
    PbrSurfaceSettings materialPbrSurfaceSettings(MaterialHandle material) const;
    void setMaterialVec3(MaterialHandle material, const char* uniformName,
                         float x, float y, float z);

    /// Store a named matrix independently from other material parameters.
    /// Forward/transparent draws upload column-major GPU data; successful
    /// shader replacement resolves the retained name against the new version.
    void setMaterialMatrix4(MaterialHandle material, const char* uniformName,
                            const ayt::math::Float4x4& matrix);

    void setMaterialTexture(MaterialHandle material, const char* textureBindingName,
                            TextureHandle texture);

    void setMainCamera(const ayt::math::Float4x4& view,
                       const ayt::math::Float4x4& projection);
    void setMainCamera(const ayt::math::Float4x4& view,
                       const ayt::math::Float4x4& projection,
                       const ayt::math::FVector3& position);

    // Build a left-handed view/projection pair. fovYDegrees is expressed in
    // degrees for compatibility with the original bx-backed API.
    void setMainCameraLookAtPerspective(const ayt::math::FVector3& eye,
                                        const ayt::math::FVector3& at,
                                        const ayt::math::FVector3& up,
                                        float fovYDegrees,
                                        float aspect,
                                        float nearZ,
                                        float farZ);

    // Eye position last written by setMainCameraLookAtPerspective (default
    // until then). Used by RenderSystem for Transparent back-to-front sortKey.
    ayt::math::FVector3 mainCameraPosition() const noexcept;

    // Returns the unjittered main-camera matrices currently used to build the
    // frame. False means no camera has been authored yet; scene builders must
    // fail open instead of culling against the identity defaults.
    bool mainCameraMatrices(ayt::math::Float4x4& outView,
                            ayt::math::Float4x4& outProjection) const noexcept;

    void setDirectionalLight(const ayt::math::FVector3& direction,
                             const ayt::math::FVector3& color);

    // §P5 B7+ (2026-07-22) — host-facing multi-light DataSource.
    // Drives the Deferred LightingPass's accumulation loop.
    // B5's single light via setDirectionalLight still works (the
    // renderer mirrors it into SceneLights::lights[0] as a fallback
    // when host has not called setSceneLights yet).
    //
    // Wiring contract: the renderer borrows the `lights` pointer
    // for the duration of one render() call. The SceneLights
    // instance must therefore outlive render(). Easiest lifetime
    // is a member of the host class (e.g. AppState / EditorApp),
    // populated by host game logic between render() calls.
    //
    // Passing a lights pointer with count == 0 silences the
    // multi-light upload (LightingPass falls back to the B5 single
    // light via FrameContext — see setDirectionalLight above).
    void setSceneLights(const SceneLights* lights);

    /// Owned Spot/surface-only Point packet for the main Deferred view. Replaces direct
    /// scene lighting while active; ambient/IBL is retained. Empty clears it.
    /// Copy/validate before publication, max256; false preserves old state.
    /// Texture-pattern lights require a live Renderer-owned goboTexture; keep
    /// it alive through render. shadowSoftness optionally filters atlas edges.
    /// Owner thread only; priority then input order determines budget admission.
    /// Shadows, surface and volume costs are separately bounded. Forward views ignore it.
    bool setPerformanceLights(std::span<const PerformanceLight> lights,
                              PerformanceLightBudget budget = {}, std::string* error = nullptr);
    PerformanceLightStats performanceLightStats() const noexcept;

    // §Skybox0 (2026-07-23) — host-facing Skybox DataSource.
    // Drives the Deferred SkyboxPass's equirect-panorama blit.
    // Default Forward pipeline (RenderPipelineDesc::makeDefault())
    // does NOT include the Skybox slot — Skybox is opt-in via
    // `configurePipeline(makeDeferred())`. Forward hosts that call
    // setSkySource() see 0 behavior change (Skybox slot absent in
    // the pipeline ⇒ SkyboxPass not instantiated ⇒ renderer
    // silently ignores the borrowed pointer).
    //
    // Lifetime contract: same shape as setSceneLights — the
    // SkySource instance must outlive any in-flight render() call.
    // Easiest lifetime = a host member, populated once at startup
    // or per scene change.
    //
    // Passing a nullptr (or an inactive SkySource — see
    // `SkySource::isActive()`) silences the sky blit. Hosts that
    // want a per-frame sky swap can mutate the SkySource in
    // place; the renderer reads the borrowed pointer each frame.
    void setSkySource(const SkySource* sky);
    const SkySource* skySource() const noexcept;

    // §P5.5 D (2026-07-23) — IBL MVP (Ambient Diffuse Cube Lookup).
    // Host-side upload setter for the cube map (samplerCube)
    // consumed by SkyboxPass::execute (kind=CubeMap path) AND
    // LightingPass::execute (ambient cube lookup term).
    //
    // The cube handle is a host-owned TextureHandle resource
    // (mirror equirect `texture2d` path semantics — same Texture
    // Resource lifetime; the renderer borrows the bgfx::TextureHandle
    // lookup via ctx.textures). Default = TextureHandle{} (invalid)
    // = cube path inactive = SkyboxPass kind stays Equirect (or
    // no-op if no equirect) and LightingPass uploads cubeActive=0
    // ⇒ pre-D byte-equivalent flat ambient + flat backdrop.
    //
    // Hard rule (owner-confirmed 2026-07-23): cube handle valid ⇒
    // CubeMap path; invalid (or setSkySourceCube never called) ⇒
    // fallback to the equirect setSkySource path. The two paths are
    // MUTUALLY EXCLUSIVE per frame — never "each draws half". The
    // SkyboxPass FS uses `mix(equirectColor, cubeColor, skyKind)`
    // with skyKind derived from `kind == CubeMap && hasValidCube`;
    // the LightingPass FS uses `ambientFlat + ambientCube *
    // cubeActive` with cubeActive derived from the same predicate.
    //
    // Pass an invalid TextureHandle to clear the cube path and
    // revert to equirect.
    //
    // Lifetime: the TextureHandle must outlive any in-flight
    // render() call (mirror equirect handle lifetime). Easiest
    // lifetime = a host member, populated once at startup or per
    // scene change. For hosts that want to dynamically swap cube
    // maps (e.g. room-to-room IBL transition), swap the handle
    // between render() calls — pass the new handle, then call
    // render().
    //
    // Host-side cube upload: Renderer::createCubeTextureFromRgba8
    // (6×RGBA8 faces). HDR / file-based cube load can follow later.
    void setSkySourceCube(TextureHandle cube);
    TextureHandle skySourceCube() const noexcept;

    // §P5.5 D — IBL ambient cube strength (LightingPass ambientStrength.x).
    // Default 0.6; Editor acceptance uses ~0.85 for visible env tint.
    void  setAmbientStrength(float strength);
    float ambientStrength() const noexcept;

    // Quality / style knobs (safe to call after initialize).
    // msaa: 0=off, 2/4/8/16. Applies via bgfx::reset (backbuffer).
    void setMsaaSampleCount(uint32_t samples);
    uint32_t msaaSampleCount() const noexcept;
    // Soft shadow PCF (3x3). false → hard 1-tap (stylized edges).
    void setShadowPcfEnabled(bool enabled);
    bool shadowPcfEnabled() const noexcept;

    // Live shadow producer/receiver switch. Disabling keeps the pass mounted
    // but makes receivers bind the fully-lit fallback, which is useful both
    // as a quality control and for isolating shadow-vs-material artifacts.
    void setShadowsEnabled(bool enabled);

    // E5 (§5.4, 2026-07-22) — live read of the Shadow slot's enabled
    // flag in the current pipeline. Default ctor + configurePipeline(
    // makeDefault()) + configurePipeline(makeForwardWithShadows()) all
    // return true (Shadow enabled by default). Pass a custom desc that
    // omits RenderPassSlot::Shadow to opt out; returns false then.
    // Const noexcept; no mirror field — reads the pass directly via
    // findPass("Shadow").
    bool shadowsEnabled() const noexcept;

    // §P5 B3 (2026-07-22) — live read of the Lighting slot's enabled
    // flag in the current pipeline. Default ctor + configurePipeline(
    // makeDefault()) return false (no Lighting slot mounted on
    // Forward path). After configurePipeline(makeDeferred()), returns
    // true (Lighting slot enabled by RenderPass base default
    // _enabled == true). Pass a custom desc that omits
    // RenderPassSlot::Lighting to opt out; returns false then.
    // Const noexcept; no mirror field — reads the pass directly via
    // findPass("Lighting").
    bool lightingEnabled() const noexcept;

    // P4.2 (§P4, 2026-07-22) — global shadow receiver bias. Host
    // controls this in ndc01 units (same as the Phoskia receiver
    // shadowBias property — see AYRenderer/ShadowShaderSources.h:81 + the
    // simple_lit_shadow.phoskia receiver contract). The renderer
    // uploads this value into every receiver material's `shadowBias`
    // uniform via tryBindShadowSampler; per-material
    // setMaterialVec3(material, "shadowBias", v) still works for
    // overrides (the global value lands AFTER per-material writes
    // for that frame; future per-material override machinery can
    // gate that ordering).
    //
    // Typical values: 0.001–0.005. Default 0.003f matches the
    // Phoskia property default + ShadowSettings::kBiasDefault.
    // Set 0 to disable global bias (per-material still active).
    // Noop/headless: setter is a no-op until initialize(); getter
    // returns the stored value.
    void   setShadowBias(float bias);
    float  shadowBias() const noexcept;

    // R5+ (Phase PostProcess) — knobs → FrameContext each frame.
    // Defaults: bloom=0, exposure=1, gamma=2.2, tonemap=None
    // (Editor Deferred sets TonemapMode::ACES).
    // Shader uniforms are vec4 slots (.x used); see
    // docs/pass-lessons-from-shadow.md §3.1.
    void setPostProcessBloomStrength(float strength);
    // Scene-linear extraction threshold and fractional soft-knee [0,1].
    // Defaults are 1.0 and 0.5 respectively.
    void setPostProcessBloomThreshold(float threshold);
    void setPostProcessBloomSoftKnee(float softKnee);
    void setPostProcessExposure(float exposure);
    /// Camera glare from current, depth-occluded HDR highlights. Defaults off;
    /// sanitized controls apply before exposure/tonemap, shared Bloom extraction
    /// can run with Bloom strength0. Does not trace a physical camera lens.
    void setLensEffects(const LensEffectsSettings& settings);
    /// Stored sanitized camera glare settings; Renderer owns the copy.
    LensEffectsSettings lensEffects() const noexcept;
    // GPU scene-luminance metering with a persistent 1x1 adaptation history.
    // Manual exposure remains as an artistic compensation multiplier.
    void setAutoExposureEnabled(bool enabled);
    bool autoExposureEnabled() const noexcept;
    void setAutoExposureKey(float keyValue);
    void setAutoExposureRange(float minimum, float maximum);
    void setAutoExposureAdaptation(float brightenSpeed, float darkenSpeed);
    // Display gamma for final blit encode (pow(c, 1/gamma)). Default 2.2.
    void setPostProcessGamma(float gamma);
    // Freeze FrameContext.timeSeconds. When paused, render() keeps the
    // last sampled value so Editor Pause freezes time-driven PP knobs
    // without stopping the composite blit.
    void setPostProcessClockPaused(bool paused);
    bool isPostProcessClockPaused() const noexcept;
    // Drive FrameContext.timeSeconds from the host simulation clock
    // (typically GameLoop::getElapsedTime). When set, overrides the
    // wall-clock path. Call once per composite frame.
    void setSimulationTimeSeconds(float seconds);
    // Final-blit tonemap before gamma. 0=None, 1=Reinhard, 2=ACES.
    enum class TonemapMode : uint8_t {
        None     = 0,
        Reinhard = 1,
        ACES     = 2,
    };
    void setPostProcessTonemapMode(TonemapMode mode);

    // Display-referred FXAA between final tone-map/gamma and presentation.
    // Enabled by default; disabling keeps PresentSource on FinalLdrColor and
    // avoids both the transient target and fullscreen draw.
    void setFxaaEnabled(bool enabled);
    bool fxaaEnabled() const noexcept;

    // Three-stage SMAA 1x after tone-map/gamma and before color grading.
    // Defaults disabled at the renderer level. Enabling it disables FXAA;
    // enabling FXAA disables SMAA, preventing accidental double filtering.
    void setSmaaEnabled(bool enabled);
    bool smaaEnabled() const noexcept;

    // Deferred temporal AA. Uses camera jitter plus persistent history and
    // GBuffer world-position reprojection. Defaults disabled. Enabling it
    // disables both spatial AA alternatives; Forward pipelines ignore it.
    void setTaaEnabled(bool enabled);
    /// Explicit discontinuity: invalidate TAA, object velocity and exposure
    /// histories without changing feature settings or waiting for thresholds.
    void notifyCameraCut();
    bool taaEnabled() const noexcept;
    // Session-only diagnostics: 0 final, 1 rejection, 2 feedback, 3 clipping,
    // 4 motion in pixels, 5 reprojected history. Never written into history.
    void setTaaDebugView(uint8_t mode);
    uint8_t taaDebugView() const noexcept;

    // Display-referred 32^3 LUT grading after FXAA. The LUT is represented as
    // a portable 2D strip so D3D11/D3D12 share one shader/resource path.
    // Defaults disabled, strength 0.75, preset Warm.
    void setColorGradingEnabled(bool enabled);
    bool colorGradingEnabled() const noexcept;
    void setColorGradingStrength(float strength);
    float colorGradingStrength() const noexcept;
    void setColorGradingPreset(ColorGradingPreset preset);
    ColorGradingPreset colorGradingPreset() const noexcept;

    /// Main Forward/Deferred looks: independent outline after AA, then grading,
    /// color mapping/print, temporal feedback and display simulation. UI remains outside.
    /// Owner-thread copied settings are sanitized and survive pipeline rebuilds.
    /// Disabled/identity settings omit the graph target and draw. Explicit renderViews
    /// do not run this post chain. Color/outline preserve sampled alpha; feedback blends
    /// RGBA over time. Bayer uses virtual pixel cells. Active feedback owns two RGBA8
    /// history targets and releases them when disabled; resize/cuts reset their content.
    void setColorStylizationSettings(const ColorStylizationSettings& settings);
    /// Drop only stylized feedback history (not TAA/exposure), e.g. for an art
    /// direction transition. Camera cuts should use notifyCameraCut for all histories.
    void resetStylizationHistory();
    /// Returns the copied, sanitized settings, including when the stage is bypassed.
    ColorStylizationSettings colorStylizationSettings() const noexcept;

    // §S4d — Depth-aware haze knobs → FrameContext each frame.
    // Renderer defaults: enabled=false, strength=0 (K3 zero-behavior).
    // Editor may enable with density≈0.04 and fogColor≈(0.7,0.75,0.8).
    // Pass early-returns (no FBO) when !enabled OR strength<=0.
    void setDepthHazeEnabled(bool enabled);
    bool depthHazeEnabled() const noexcept;
    void setDepthHazeStrength(float strength);
    float depthHazeStrength() const noexcept;
    void setDepthHazeDensity(float density);
    float depthHazeDensity() const noexcept;
    void setDepthHazeColor(const ayt::math::FVector3& color);
    ayt::math::FVector3 depthHazeColor() const noexcept;
    // Convenience: density + fog color (does not change enabled/strength).
    void setDepthHazeParams(float density, const ayt::math::FVector3& fogColor);

    /// Deferred opaque SSR; misses retain IBL. Requires an active IBL v2 cube.
    /// Owner-thread settings are sanitized; disabled/zero strength allocates nothing.
    void setSsrSettings(const SsrSettings& settings);
    SsrSettings ssrSettings() const noexcept;
    /// Copy/sanitize bounded screen-space diffuse bounce settings on the owner thread.
    /// Main Deferred only; requires current opaque Lighting/GBuffer. No offscreen GI.
    void setScreenSpaceIndirectSettings(const ScreenSpaceIndirectSettings& settings);
    ScreenSpaceIndirectSettings screenSpaceIndirectSettings() const noexcept;

    /// Deferred-only medium, owner-thread setter; copied finite settings, default off.
    /// Optional noiseStrength/Scale/Time vary density consistently for extinction
    /// and scattering; the host supplies time each frame when animation is wanted.
    /// downsample1/2/4 changes scattering only; full-resolution extinction and
    /// depth-aware reconstruction retain scene RGB/alpha and avoid depth-edge bleeding.
    /// Optional froxel uses a bounded coefficient grid instead of per-ray steps;
    /// tile/slice/cell caps and device fallback are reported by frame statistics.
    void setVolumetricSettings(const VolumetricSettings& settings);
    VolumetricSettings volumetricSettings() const noexcept;
    /// Advanced host: single-layer raymarched clouds on the main Deferred view, default off.
    /// Owner-thread sanitized value copy; borrowed atlas/map textures remain host-owned through endFrame.
    /// Optional structure.blend composes base/cellular/billow density from packed linear atlases; zero retains legacy.
    /// Optional light.overrideScene supplies incident linear sun/moon radiance before ground occlusion;
    /// default uses the first scene directional light. Does not alter scene lights or surface illumination.
    void setCloudSettings(const CloudSettings& settings);
    CloudSettings cloudSettings() const noexcept;
    /// Owner-thread: discard only volume history after seek/scene replacement.
    /// Safe before initialization; automatic cuts/resize/gaps also invalidate it.
    void resetVolumetricHistory();
    /// Owner-thread: pair an immutable density grid with its live Renderer atlas.
    /// Both empty clears; invalid/unpaired bindings preserve the previous medium.
    /// Active grids enforce local=true; numeric settings refreshes preserve binding.
    /// Texture destruction/shutdown clears the pair and history; no ECS serialization.
    bool setVolumetricDensityField(VolumetricDensityBinding binding,std::string* error=nullptr);
    /// Value snapshot; profile is shared, atlas remains borrowed from this Renderer.
    VolumetricDensityBinding volumetricDensityField() const noexcept;
    /// Owner-thread, copies up to16 positive-scale projectors in stable order.
    /// Texture resources must remain alive through rendering. No ECS serialization yet.
    /// Main Deferred rendering conservatively skips offscreen projectors; the
    /// frustum-culling switch restores every projector for comparison. A missing
    /// resource anywhere in a nonempty visible transaction rejects the whole batch.
    void setDeferredDecals(const std::vector<DeferredDecal>& decals);
    const std::vector<DeferredDecal>& deferredDecals() const noexcept;
    void setDeferredDecalsEnabled(bool enabled);
    bool deferredDecalsEnabled() const noexcept;

    // §S2 v1 — SSAO knobs → FrameContext each frame.
    // Renderer defaults: enabled=false, strength=0 (K-SSAO-1 zero alloc).
    // Editor may enable (Deferred-only; Forward remains no-op).
    // Pass / FG cull when !enabled OR strength<=0.
    void setSsaoEnabled(bool enabled);
    bool ssaoEnabled() const noexcept;
    void setSsaoStrength(float strength);
    float ssaoStrength() const noexcept;
    void setSsaoRadius(float radius);
    float ssaoRadius() const noexcept;
    void setSsaoBias(float bias);
    float ssaoBias() const noexcept;
    // Convenience: radius + bias (does not change enabled/strength).
    void setSsaoParams(float radius, float bias);

    // Renderer texture diagnostics on view 250. Existing GBuffer values stay
    // stable: 0 Albedo, 1 Normal, 2 WorldPos, 3 Material, 4 Depth,
    // 5 MaterialModel. R6-6 appends 6 MotionVectors, 7 SSAO,
    // 8 TAA History and 9 Shadow Atlas. Default is disabled/Albedo, so the
    // feature remains zero-draw and zero-allocation until explicitly enabled.
    void setGBufferDebugEnabled(bool enabled);
    bool gbufferDebugEnabled() const noexcept;
    void setGBufferDebugChannel(uint8_t channel);
    uint8_t gbufferDebugChannel() const noexcept;

    // Rebuild the RenderPipeline from an ordered pass-slot list.
    // Default ctor builds makeDefault() which mounts Shadow at slot 0
    // *enabled* (E5 §5.4, 2026-07-22). To opt out, pass a custom desc
    // that omits RenderPassSlot::Shadow. Empty `passes` falls back to
    // makeDefault(). Preserves any UI backend previously injected via
    // setUiBackend. Live state via shadowsEnabled().
    void configurePipeline(const RenderPipelineDesc& desc);
    const RenderPipelineDesc& pipelineDesc() const noexcept;

    void destroyMesh(MeshHandle& mesh);
    void destroyMaterial(MaterialHandle& material);
    void destroyTexture(TextureHandle& texture);

    void pollShaderHotReload();

    // P2: tick ResourceManager hot-reload (FileWatcher + mtime). When an
    // asset file changes, L2 is invalidated/reloaded and L3 GPU for that
    // path is re-uploaded (stable handle ids). Call once per frame alongside
    // pollShaderHotReload().
    void pollResourceHotReload();

    // Re-compile materials already loaded from UTF-8 `shaderPath` (e.g. after
    // EditorPlayRuntime rewrites a .phoskia on disk). No-op when renderer
    // is not initialized or no matching materials are loaded yet.
    uint32_t reloadMaterialsForShaderFile(const std::string& shaderPath);

    // Editor-only camera orientation widget. It is rendered procedurally in
    // the lower-left of the active scene viewport after FinalPP and before UI.
    // Generic renderer instances default off; editor hosts opt in explicitly.
    void setViewportOrientationAxisEnabled(bool enabled);
    bool viewportOrientationAxisEnabled() const noexcept;

    // Editor-only object transform manipulator. Generic/game renderers keep
    // the default hidden state; editor hosts publish the selected transform.
    void setEditorTransformGizmoState(const EditorTransformGizmoState& state);
    EditorTransformGizmoState editorTransformGizmoState() const noexcept;
    void setEditorGrid2DState(const EditorGrid2DState& state);
    /// Owner-thread owned copy. Reject nonfinite/over-budget batches without
    /// changing prior geometry. Empty clears; only editor pipelines draw it.
    bool setEditorDebugLines(const std::vector<EditorDebugLine>& lines);
    size_t editorDebugLineCount() const noexcept;
    /// False: x-ray after Present. True: scene-depth-tested before postprocessing.
    void setEditorDebugDepthTest(bool enabled);
    bool editorDebugDepthTest() const noexcept;
    EditorGrid2DState editorGrid2DState() const noexcept;
    void setEditorSelectionOutline2DState(
        const EditorSelectionOutline2DState& state);
    EditorSelectionOutline2DState editorSelectionOutline2DState() const noexcept;

    /// Enable the text HUD and backend per-view GPU timestamps; default off.
    /// Profiler queries have a cost and require a supported native backend.
    void setDebugOverlayEnabled(bool enabled);
    bool isDebugOverlayEnabled() const noexcept;
    /// Hide HUD text while retaining enabled per-view GPU profiling.
    void setDebugOverlaySuppressed(bool suppressed);
    bool isDebugOverlaySuppressed() const noexcept;
    // Editor presentation aid. bgfx applies this to submitted geometry while
    // preserving the normal scene packet, materials and visibility filters.
    void setWireframeEnabled(bool enabled);
    bool isWireframeEnabled() const noexcept;
    void resetDebugOverlayStats();
    /// Borrowed owner-thread diagnostics; copy values to retain a fixed sample
    /// across frames or Renderer teardown. CPU rows describe current dispatch;
    /// GPU values describe completed backend queries identified by gpuFrameNumber.
    /// Pass GPU time attributes canonical fixed Views (including clear/resolve),
    /// not dynamic camera/preview/UI-offscreen work or a pure kernel budget.
    /// Zero can mean no valid timer sample; this is not a same-input-frame fence.
    const RenderFrameStats& getFrameStats() const noexcept;
    /// Explicit owner-thread observation outside resource mutation. Copies bounded
    /// diagnostic rows without loading/uploading/evicting or acquiring GPU leases.
    /// maxTextureRows=0 gives full-table totals only; rows clamp to the public
    /// ResourceResidency limit and sort by id. Mesh totals cover current
    /// vertex/index/optional wireframe upload lengths; logical bytes are not total VRAM.
    /// Uninitialized renderers return available=false. Not a gameplay loader.
    ResourceResidencySnapshot resourceResidencySnapshot(uint32_t maxTextureRows = 128) const;
    /// Owner-thread table observations for one current handle. False clears out
    /// when the Renderer is unavailable or the handle is not resident. Logical
    /// bytes never stand in for device allocation size or a Region lease.
    bool observeMeshLogicalPayload(MeshHandle mesh,
        ResourceLogicalPayloadObservation& out) const;
    bool observeTextureLogicalPayload(TextureHandle texture,
        ResourceLogicalPayloadObservation& out) const;

    /// Queue a backbuffer capture for this frame. Call after render(), before endFrame().
    /// The last request before endFrame wins. Returns false for an invalid backend/empty path
    /// or a full (32 in-flight captures) queue. Accepted does not imply disk success.
    /// Captures the default window frame submitted by that endFrame.
    /// Writes {base}.tga and {base}.png after the asynchronous GPU callback completes;
    /// subsequent endFrame calls drain results, and shutdown performs a final drain.
    /// Windows may stage the callback at a shorter path before publishing those files.
    bool captureScreenshot(const std::string& filePath);

    // RD-07: path-cache introspection for unit tests / diagnostics.
    // Returns the number of distinct (normalized) asset paths currently
    // cached by RenderResourceManager for meshes and materials. Lets
    // tests assert that repeated loadMesh(loadMaterial) calls do not
    // grow the cache (the per-frame 0 disk-I/O invariant). O(1).
    size_t meshCacheSize() const;
    size_t materialCacheSize() const;

    // Debug: dump generated vs/fs/varying.def.sc under dir (creates dir if missing).
    void setShaderIntermediateDumpDirectory(const std::string& dir);

    // Persistent compiled shader cache (ShaderResourcePool Tier-1/2).
    void setShaderCacheDirectory(const std::string& dir);

    bool initializeUiRenderBackend(UIRenderBackend& backend);
    void shutdownUiRenderBackend(UIRenderBackend& backend);

    // U1+ — inject a UIRenderBackend into the RenderPipeline's UIPass
    // so the renderer can dispatch UI draws from Renderer::render.
    // Replaces the AYEditorApp hand-roll that bypassed
    // initializeUiRenderBackend. Null is allowed (UIPass::execute
    // short-circuits to 0 draws). Pointer is non-owning; backend
    // lifetime is the host's responsibility.
    void setUiBackend(UIRenderBackend* backend);

private:
    friend class UIRenderBackend;
    friend class EmissivePointCloud;
    void beginMainPresentation();
    void endMainPresentation();
    std::shared_ptr<detail::GpuPointState> createGpuPointState(std::string* error);
    bool cameraOutputMatches(CameraOutputHandle output, uint16_t width, uint16_t height) const noexcept;
    bool renderPreviewScene(const RenderScene& scene, const PreviewSceneCamera& camera,
                            uint16_t framebuffer, uint16_t width, uint16_t height,
                            uint8_t firstView, uint32_t clearRgba,
                            const PreviewSceneSettings& settings,uint16_t hdrFramebuffer);

    detail::BGFXAdapter* bgfxAdapter() noexcept;
    const detail::BGFXAdapter* bgfxAdapter() const noexcept;
    detail::RenderTargetPool* renderTargetPool() noexcept;
    const detail::RenderTargetPool* renderTargetPool() const noexcept;
    ayt::shader::ShaderResourcePool* shaderPool() noexcept;
    const ayt::shader::ShaderResourcePool* shaderPool() const noexcept;

    struct Impl;
    std::unique_ptr<Impl> _impl;
};

} // namespace ayt::render
