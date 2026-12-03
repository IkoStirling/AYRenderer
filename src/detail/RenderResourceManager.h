#pragma once

#include "AYRenderer/RenderTypes.h"
#include "AYRenderer/PbrSurfaceSettings.h"
#include "AYShader/ShaderResourcePool.h"
#include <AYResource/ResourceRefresh.h>
#include <AYRenderer/ResourceResidency.h>
#include "detail/BGFXAdapter.h"
#include "detail/GpuResources.h"

#include <string>
#include <memory>
#include <unordered_map>

namespace ayt::resource {
class ITexture;
struct MeshMorphContract;
}

namespace ayt::render::detail
{

struct TextureUploadPlan;

// L3 owner: GPU maps + opaque Mesh/Material/Texture handles.
// Upload copies L2 CPU data; RRM does not retain shared_ptr<IResource>.
// L2 unload/trim does not destroy GPU — only destroy* / shutdown / hot-reload
// path refresh (stable handle ids). See AYResource/docs/ownership-contracts.md.
class RenderResourceManager {
public:
    RenderResourceManager(BGFXAdapter& adapter, shader::ShaderResourcePool& shaderPool);

    void shutdown();

    MeshHandle createMesh(const void* vertices,
                          uint32_t vertexCount,
                          const VertexLayoutDesc& layout,
                          const uint16_t* indices,
                          uint32_t indexCount);
    MeshHandle createMesh32(const void* vertices,
                            uint32_t vertexCount,
                            const VertexLayoutDesc& layout,
                            const uint32_t* indices,
                            uint32_t indexCount, bool buildWireframe = true);
    struct MeshMorphContractDesc {
        bool     hasMorphTargets = false;
        uint32_t targetCount = 0;
        uint32_t deltaCount = 0;
        uint8_t  payloadChannels = 0;
        std::shared_ptr<const ayt::resource::MeshMorphContract> contract;
    };
    MeshHandle createMeshFromResourceData(const void* vertices,
                                          uint32_t vertexCount,
                                          uint32_t vertexStride,
                                          const VertexLayoutDesc& layout,
                                          const uint32_t* indices,
                                          uint32_t indexCount,
                                          bool hasSkinWeights = false,
                                          const MeshMorphContractDesc& morph = {},
                                          std::shared_ptr<const MeshSubmissionInfo> submissionInfo = {});
    MeshHandle loadMesh(const std::string& path);
    MeshHandle createUnitCube();
    MeshHandle createTexturedUnitCube();
    // CM-1 (2026-08-11) — unit quad (XY plane, z=0), UV (0,0)..(1,1).
    MeshHandle createUnitQuad();
    MeshHandle createDynamicMesh2D(const DynamicVertex2D* vertices,
        uint32_t vertexCount, const uint16_t* indices, uint32_t indexCount);
    bool updateDynamicMesh2D(MeshHandle mesh,
        const DynamicVertex2D* vertices, uint32_t vertexCount);
    void destroyMesh(MeshHandle& mesh);
    bool hasMorphTargets(MeshHandle mesh) const noexcept;
    uint32_t morphTargetCount(MeshHandle mesh) const noexcept;
    std::string morphTargetName(MeshHandle mesh, uint32_t targetIndex) const;
    bool setMorphWeight(MeshHandle mesh, uint32_t targetIndex, float weight);
    bool setMorphWeight(MeshHandle mesh, const std::string& targetName, float weight);
    float morphWeight(MeshHandle mesh, uint32_t targetIndex) const noexcept;

    MaterialHandle createMaterialFromPhoskia(const std::string& source,
                                             const std::string& cacheKey = "");
    MaterialHandle createMaterialFromBgfxSc(const std::string& vertexSc,
                                            const std::string& fragmentSc,
                                            const std::string& varyingDefSc,
                                            const std::string& cacheKey = "");
    MaterialHandle createMaterialFromFile(const std::string& path);
    MaterialHandle loadMaterial(const std::string& path);
    MaterialHandle createMaterial2D(const Material2DDesc& desc,
                                    const std::string& cacheKey = "");
    void destroyMaterial(MaterialHandle& material);

    // Accept a changed shader revision once. Failed refresh retains the owned
    // GPU version; a later source change or explicit reload can retry it.
    void refreshMaterialsAfterHotReload();

    // Re-compile every loaded material that was built from `shaderPath`
    // (normalized path compare). Returns the number of materials updated.
    uint32_t reloadMaterialsForShaderFile(const std::string& shaderPath);

    // P2: L2 file changed → drop GPU for that path (keep handle id) and re-upload.
    // No-op when the path was never GPU-cached. Returns true if something refreshed.
    bool onResourceFileChanged(const std::string& path);
    std::vector<ayt::resource::ResourceConsumerRefresh> onResourceFileChangedWithReport(
        const std::string& path, uint64_t contextId);
    bool reloadMeshFromPath(const std::string& path);
    bool reloadMaterialFromPath(const std::string& path);
    bool reloadTextureFromPath(const std::string& path);

    void setMaterialColor(MaterialHandle material, const char* propertyName,
                          float r, float g, float b, float a);
    void setMaterialFloat(MaterialHandle material, const char* uniformName, float value);
    void setMaterialPbrSurfaceSettings(MaterialHandle material,const PbrSurfaceSettings& settings);
    PbrSurfaceSettings materialPbrSurfaceSettings(MaterialHandle material) const;
    void setMaterialVec2(MaterialHandle material, const char* uniformName,
                         float x, float y);
    void setMaterialVec3(MaterialHandle material, const char* uniformName,
                         float x, float y, float z);
    void setMaterialMatrix4(MaterialHandle material, const char* uniformName,
                            const ayt::math::Float4x4& matrix);
    void setMaterialTexture(MaterialHandle material, const char* textureBindingName,
                            TextureHandle texture);
    void setMaterialTexture(MaterialHandle material, const char* textureBindingName,
                            TextureHandle texture, uint32_t samplerFlags);
    void setMaterialSurfaceProperties(MaterialHandle material, int alphaMode,
                                      float alphaCutoff, bool doubleSided);
    void setMaterialPremultipliedAlpha(MaterialHandle material, bool premultiplied);
    // §P1 H2 (2026-08-24) — proper blend-mode setter. Routes through the
    // manager so the change is reflected in shader-pool dirty tracking
    // and any external caches that key off blendMode (Forward/Transparent
    // pass routing). Returns false when the handle is invalid.
    bool setMaterialBlendMode(MaterialHandle material, BlendMode blendMode);
    bool setMaterialModel(MaterialHandle material, MaterialModel model);

    TextureHandle createTextureFromRgba8(uint32_t width, uint32_t height,
                                         const uint8_t* pixels,
                                         const std::string& cacheKey = "");
    TextureHandle createTextureFromRgba8(uint32_t width, uint32_t height,
                                         const uint8_t* pixels,
                                         const std::string& cacheKey,
                                         bool srgb);
    // Internal validated, owned CPU upload. Cache publication follows a
    // successful GPU creation; hot reload uses an anonymous temporary entry.
    TextureUploadPlan prepareTextureUploadForDevice(const ayt::resource::ITexture& texture, bool srgb) const;
    TextureHandle createTextureFromPlan(const TextureUploadPlan& plan,
                                         const std::string& cacheKey = "");
    // Mutable RGBA8 texture for per-frame CPU uploads (AYVideo V3).
    // Never cached — each call allocates a fresh GPU texture.
    TextureHandle createDynamicTextureRgba8(uint32_t width, uint32_t height);
    // Full-rect rewrite. Returns false on invalid handle / size mismatch /
    // non-dynamic texture / null pixels.
    bool updateTextureFromRgba8(TextureHandle texture, const uint8_t* pixels);
    // §P5.5 D-upload — RGBA8 cubemap. `rgba8Faces` layout matches
    // bgfx::createTextureCube (6 faces × size² × 4).
    TextureHandle createCubeTextureFromRgba8(uint32_t size,
                                             const uint8_t* rgba8Faces,
                                             const std::string& cacheKey = "");
    TextureHandle createTextureFromData(uint32_t width, uint32_t height,
                                        uint32_t bgfxTextureFormat,
                                        const void* data, uint32_t size,
                                        const std::string& cacheKey = "");
    TextureHandle createTextureFromData(uint32_t width, uint32_t height,
                                        uint32_t bgfxTextureFormat,
                                        const void* data, uint32_t size,
                                        const std::string& cacheKey,
                                        bool srgb);
    TextureHandle createTextureFromFile(const std::string& path,
                                        const std::string& cacheKey = "");
    TextureHandle createTextureFromFile(const std::string& path,
                                        const std::string& cacheKey,
                                        bool srgb);
    TextureHandle loadTexture(const std::string& path);
    TextureHandle loadTexture(const std::string& path, bool srgb);
    void destroyTexture(TextureHandle& texture);
    // Internal attachment registration; framebuffer ownership stays with Renderer.
    TextureHandle registerBorrowedTexture(bgfx::TextureHandle texture, uint16_t width, uint16_t height);

    const std::unordered_map<uint64_t, GpuMesh>& meshes() const { return _meshes; }
    std::unordered_map<uint64_t, GpuMaterial>& materials() { return _materials; }
    const std::unordered_map<uint64_t, GpuMaterial>& materials() const { return _materials; }
    const std::unordered_map<uint64_t, GpuTexture>& textures() const { return _textures; }

    // Phase 1 SC-01: path-keyed lookup. Returns an invalid handle
    // when the path was never loaded. Use this from gameplay/ECS
    // code (e.g. SkinnedMeshRenderSystem) to reuse the existing
    // GPU mesh/material that loadMesh/loadMaterial already cached.
    // Both lookups are O(1) against `_meshCacheByKey` /
    // `_materialCacheByKey`. Normalizes `\` → `/` so the same
    // physical path resolves identically regardless of separator.
    MeshHandle    getMeshHandleByPath(const std::string& path) const;
    MaterialHandle getMaterialHandleByPath(const std::string& path) const;

    // RD-07: cache-size introspection for unit tests / diagnostics.
    // Lets RD-07 tests assert "N unique paths → N cache entries" and
    // "second loadMesh of same path doesn't grow the cache". These
    // are O(1) and safe to call from release builds.
    size_t meshCacheSize() const     { return _meshCacheByKey.size(); }
    size_t materialCacheSize() const { return _materialCacheByKey.size(); }
    ResourceResidencySnapshot resourceResidencySnapshot(uint64_t contextId,
        uint32_t maxTextureRows) const;
    bool observeMeshLogicalPayload(MeshHandle mesh, uint64_t contextId,
        ResourceLogicalPayloadObservation& out) const;
    bool observeTextureLogicalPayload(TextureHandle texture, uint64_t contextId,
        ResourceLogicalPayloadObservation& out) const;

private:
    BGFXAdapter&                 _adapter;
    shader::ShaderResourcePool&  _shaderPool;

    uint64_t _nextMeshId     = 1;
    uint64_t _nextMaterialId = 1;
    uint64_t _nextTextureId  = 1;

    std::unordered_map<uint64_t, GpuMesh>     _meshes;
    std::unordered_map<uint64_t, GpuMaterial> _materials;
    std::unordered_map<uint64_t, GpuTexture>  _textures;

    std::unordered_map<std::string, uint64_t> _materialCacheByKey;
    std::unordered_map<std::string, uint64_t> _textureCacheByKey;
    std::unordered_map<std::string, uint64_t> _meshCacheByKey;

    void releaseAllMaterials();
    void destroyAllMeshes();
    void destroyAllTextures();
    void removeMaterialCacheEntry(uint64_t id);
    void removeTextureCacheEntry(uint64_t id);
    void removeMeshCacheEntry(uint64_t id);
    void destroyMeshGpuOnly(uint64_t id);
    void destroyTextureGpuOnly(uint64_t id);
    void destroyMaterialGpuOnly(uint64_t id);
    bool reloadTextureFromPathImpl(const std::string& path,
        std::vector<ayt::resource::ResourceConsumerRefresh>* outcomes, uint64_t contextId);
    // ShaderResource is a borrowed token; the pool tracks explicit holders
    // across materials, Passes, UI and other same-pool hosts.
    void releaseMaterialShader(GpuMaterial& material);
    bool replaceMaterialShader(GpuMaterial& material, shader::ShaderProgramOwner owner);

    void resetMaterialBindingCache(GpuMaterial& material);
    void rebindMaterialAfterShaderSwap(GpuMaterial& material);

    MeshHandle uploadMeshInternal(const void* vertices,
                                  uint32_t vertexCount,
                                  uint32_t vertexStride,
                                  const VertexLayoutDesc& layout,
                                  const void* indices,
                                  uint32_t indexCount,
                                  bool use32BitIndices,
                                  bool hasSkinWeights = false,
                                  const MeshMorphContractDesc& morph = {}, bool buildWireframe = true,
                                  std::shared_ptr<const MeshSubmissionInfo> submissionInfo = {});
};

} // namespace ayt::render::detail
