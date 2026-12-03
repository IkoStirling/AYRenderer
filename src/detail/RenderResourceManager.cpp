#include "detail/RenderResourceManager.h"
#include "detail/OwnedProgram.h"
#include "detail/WireframeGeometry.h"
#include "detail/PbrSurfaceBinding.h"
#include "detail/BgfxMatrix.h"

#include "detail/RenderAssetBridge.h"
#include "detail/TextureImageLoader.h"
#include "detail/TextureUploadPlan.h"
#include "detail/TextureStorageAccounting.h"
#include "detail/VertexLayoutBridge.h"
#include "detail/WorldLit2DMaterialSource.h"

#include "AYResource/AssetPath.h"
#include "AYResource/MeshMorphContract.h"
#include "AYResource/ResourceManager.h"
#include "AYResource/assetsDefs/IMaterial.h"
#include "AYResource/assetsDefs/IMesh.h"
#include "AYResource/assetsDefs/ITexture.h"
#include <AYAssetFormat/AssetFormat.h>

#include <AYIO/File.h>

#include <bgfx/bgfx.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <vector>

namespace ayt::render::detail
{

namespace {

std::string textureSamplingCacheKey(const std::string& path, bool srgb)
{
    std::string key = normalizeAssetPathKey(path);
    if (!key.empty()) {
        key += srgb ? "#srgb" : "#linear";
    }
    return key;
}

void describeTextureCreation(GpuTexture& texture, bgfx::TextureFormat::Enum format,
                             uint8_t levels, uint32_t uploadBytes, bool hasSource)
{
    texture.storageFormat = format;
    texture.storageDescriptionKnown = true;
    texture.mipCount = levels;
    texture.creationUploadBytesKnown = true;
    texture.uploadBytes = uploadBytes;
    texture.sourcePayloadKnown = hasSource;
    if (hasSource) {
        texture.sourceFormatName = textureStorageFormatName(format);
        texture.sourceMipCount = levels;
        texture.sourcePayloadBytes = uploadBytes;
    }
}

uint32_t vertexElementSize(const VertexElement& element) noexcept
{
    const uint32_t scalarSize = element.componentType == VertexComponentType::Float
        ? sizeof(float) : sizeof(uint8_t);
    return static_cast<uint32_t>(element.componentCount) * scalarSize;
}

bool computeMeshLocalBounds(const void* vertices,
                            uint32_t vertexCount,
                            uint32_t vertexStride,
                            const VertexLayoutDesc& layout,
                            ayt::math::FVector3& outMin,
                            ayt::math::FVector3& outMax) noexcept
{
    if (vertices == nullptr || vertexCount == 0u || vertexStride == 0u) {
        return false;
    }

    uint32_t positionOffset = 0u;
    const VertexElement* position = nullptr;
    for (uint8_t i = 0; i < layout.elementCount; ++i) {
        const VertexElement& element = layout.elements[i];
        if (element.attribute == VertexAttribute::Position) {
            position = &element;
            break;
        }
        positionOffset += vertexElementSize(element);
    }
    if (position == nullptr
        || position->componentType != VertexComponentType::Float
        || position->componentCount < 2u
        || position->componentCount > 4u
        || positionOffset + vertexElementSize(*position) > vertexStride) {
        return false;
    }

    const uint8_t* bytes = static_cast<const uint8_t*>(vertices);
    bool initialized = false;
    for (uint32_t i = 0; i < vertexCount; ++i) {
        float value[3] = {0.0f, 0.0f, 0.0f};
        const uint32_t copiedComponents = std::min<uint32_t>(
            position->componentCount, 3u);
        std::memcpy(value,
                    bytes + static_cast<size_t>(i) * vertexStride
                          + positionOffset,
                    static_cast<size_t>(copiedComponents) * sizeof(float));
        if (!std::isfinite(value[0]) || !std::isfinite(value[1])
            || !std::isfinite(value[2])) {
            return false;
        }

        const ayt::math::FVector3 point(value[0], value[1], value[2]);
        if (!initialized) {
            outMin = point;
            outMax = point;
            initialized = true;
            continue;
        }
        outMin.x = std::min(outMin.x, point.x);
        outMin.y = std::min(outMin.y, point.y);
        outMin.z = std::min(outMin.z, point.z);
        outMax.x = std::max(outMax.x, point.x);
        outMax.y = std::max(outMax.y, point.y);
        outMax.z = std::max(outMax.z, point.z);
    }
    return initialized;
}

bool extractWireframePositions(const void* vertices,
                               uint32_t vertexCount,
                               uint32_t vertexStride,
                               const VertexLayoutDesc& layout,
                               std::vector<WireframePosition>& out)
{
    if (vertices == nullptr || vertexCount == 0u || vertexStride == 0u) {
        return false;
    }
    uint32_t positionOffset = 0u;
    const VertexElement* position = nullptr;
    for (uint8_t i = 0; i < layout.elementCount; ++i) {
        const VertexElement& element = layout.elements[i];
        if (element.attribute == VertexAttribute::Position) {
            position = &element;
            break;
        }
        positionOffset += vertexElementSize(element);
    }
    if (position == nullptr
        || position->componentType != VertexComponentType::Float
        || position->componentCount < 2u
        || positionOffset + vertexElementSize(*position) > vertexStride) {
        return false;
    }
    out.clear();
    out.reserve(vertexCount);
    const uint8_t* bytes = static_cast<const uint8_t*>(vertices);
    for (uint32_t i = 0; i < vertexCount; ++i) {
        float value[3] = {0.0f, 0.0f, 0.0f};
        std::memcpy(value,
                    bytes + static_cast<size_t>(i) * vertexStride
                          + positionOffset,
                    static_cast<size_t>(std::min<uint32_t>(
                        position->componentCount, 3u)) * sizeof(float));
        if (!std::isfinite(value[0]) || !std::isfinite(value[1])
            || !std::isfinite(value[2])) {
            out.clear();
            return false;
        }
        out.push_back({value[0], value[1], value[2]});
    }
    return true;
}

// §P1 M1 (2026-08-24) — return bool + log on drop. Previously silent:
// a 128B array or null binding would silently not register, leaving
// the shader uniform un-set with no signal to the host. Now callers
// can react and the diag log tells the developer exactly which
// uniform was dropped and why (size / binding / null).
bool storeUniformSlot(GpuMaterial& material, const char* name,
                      shader::BindingId binding,
                      const void* data, size_t size,bool semantic=false)
{
    if (name == nullptr || (binding == shader::InvalidBinding && !semantic) || data == nullptr
        || size == 0 || size > 64) {
        std::fprintf(stderr,
                     "[RenderResourceManager] storeUniformSlot dropped name=%s "
                     "binding=%u size=%zu (cause: %s)\n",
                     name ? name : "(null)",
                     static_cast<unsigned>(binding), size,
                     (name == nullptr) ? "null name"
                     : (binding == shader::InvalidBinding) ? "invalid binding"
                     : (data == nullptr) ? "null data"
                     : (size == 0) ? "zero size"
                     : "size > 64");
        return false;
    }

    for (GpuMaterial::UniformSlot& slot : material.uniformSlots) {
        if (slot.name == name) {
            slot.binding = binding;
            std::memcpy(slot.data, data, size);
            slot.size = static_cast<uint16_t>(size);
            return true;
        }
    }

    GpuMaterial::UniformSlot slot;
    slot.name    = name;
    slot.binding = binding;
    std::memcpy(slot.data, data, size);
    slot.size = static_cast<uint16_t>(size);
    material.uniformSlots.push_back(slot);
    return true;
}

struct PosVertex {
    float x;
    float y;
    float z;
};

struct PosUvVertex {
    float x;
    float y;
    float z;
    float u;
    float v;
};

bool packDynamic2D(const DynamicVertex2D* vertices, uint32_t count,
                   std::vector<PosUvVertex>& packed) {
    if (!vertices || count < 3 || count > 4096) return false;
    packed.clear();
    packed.reserve(count);
    for (uint32_t i=0;i<count;++i) {
        const auto& vertex=vertices[i];
        if (!std::isfinite(vertex.x) || !std::isfinite(vertex.y) ||
            !std::isfinite(vertex.u) || !std::isfinite(vertex.v) ||
            std::abs(vertex.x)>1.0e7f || std::abs(vertex.y)>1.0e7f ||
            vertex.u<0 || vertex.u>1 || vertex.v<0 || vertex.v>1)
            return false;
        packed.push_back({vertex.x,vertex.y,0.0f,vertex.u,vertex.v});
    }
    return true;
}

const PosVertex kUnitCubeVertices[] = {
    {-1.0f, -1.0f, -1.0f}, {1.0f, -1.0f, -1.0f}, {1.0f,  1.0f, -1.0f}, {-1.0f,  1.0f, -1.0f},
    {-1.0f, -1.0f,  1.0f}, {1.0f, -1.0f,  1.0f}, {1.0f,  1.0f,  1.0f}, {-1.0f,  1.0f,  1.0f},
};

const uint16_t kUnitCubeIndices[] = {
    // Canonical CW front faces (geometric normals point outwards).
    4, 5, 6,  4, 6, 7,
    0, 2, 1,  0, 3, 2,
    1, 2, 6,  1, 6, 5,
    0, 4, 7,  0, 7, 3,
    3, 6, 2,  3, 7, 6,
    0, 1, 5,  0, 5, 4,
};

// CM-1 (2026-08-11) — unit quad in the XY plane. The 2D lane builds
// per-tile / per-sprite world matrices on top of this unit square
// (uv = tile source rect in the fragment shader via srcRect uniform).
const PosUvVertex kUnitQuadVertices[] = {
    {-0.5f, -0.5f, 0.0f, 0.0f, 0.0f},
    { 0.5f, -0.5f, 0.0f, 1.0f, 0.0f},
    { 0.5f,  0.5f, 0.0f, 1.0f, 1.0f},
    {-0.5f,  0.5f, 0.0f, 0.0f, 1.0f},
};

const uint16_t kUnitQuadIndices[] = {
    0, 1, 2,  0, 2, 3,
};

const PosUvVertex kTexturedCubeVertices[] = {
    // -Z
    {-1.0f, -1.0f, -1.0f, 0.0f, 1.0f}, {1.0f, -1.0f, -1.0f, 1.0f, 1.0f},
    {1.0f,  1.0f, -1.0f, 1.0f, 0.0f}, {-1.0f,  1.0f, -1.0f, 0.0f, 0.0f},
    // +Z
    {-1.0f, -1.0f,  1.0f, 0.0f, 1.0f}, {1.0f, -1.0f,  1.0f, 1.0f, 1.0f},
    {1.0f,  1.0f,  1.0f, 1.0f, 0.0f}, {-1.0f,  1.0f,  1.0f, 0.0f, 0.0f},
    // +X
    {1.0f, -1.0f, -1.0f, 0.0f, 1.0f}, {1.0f, -1.0f,  1.0f, 1.0f, 1.0f},
    {1.0f,  1.0f,  1.0f, 1.0f, 0.0f}, {1.0f,  1.0f, -1.0f, 0.0f, 0.0f},
    // -X
    {-1.0f, -1.0f,  1.0f, 0.0f, 1.0f}, {-1.0f, -1.0f, -1.0f, 1.0f, 1.0f},
    {-1.0f,  1.0f, -1.0f, 1.0f, 0.0f}, {-1.0f,  1.0f,  1.0f, 0.0f, 0.0f},
    // +Y
    {-1.0f,  1.0f, -1.0f, 0.0f, 1.0f}, {1.0f,  1.0f, -1.0f, 1.0f, 1.0f},
    {1.0f,  1.0f,  1.0f, 1.0f, 0.0f}, {-1.0f,  1.0f,  1.0f, 0.0f, 0.0f},
    // -Y
    {-1.0f, -1.0f,  1.0f, 0.0f, 1.0f}, {1.0f, -1.0f,  1.0f, 1.0f, 1.0f},
    {1.0f, -1.0f, -1.0f, 1.0f, 0.0f}, {-1.0f, -1.0f, -1.0f, 0.0f, 0.0f},
};

const uint16_t kTexturedCubeIndices[] = {
    // Canonical CW front faces (geometric normals point outwards).
    0, 2, 1,  0, 3, 2,
    4, 5, 6,  4, 6, 7,
    8, 10, 9,  8, 11, 10,
    12, 14, 13,  12, 15, 14,
    16, 18, 17,  16, 19, 18,
    20, 22, 21,  20, 23, 22,
};

} // namespace

RenderResourceManager::RenderResourceManager(BGFXAdapter& adapter,
                                             shader::ShaderResourcePool& shaderPool)
    : _adapter(adapter)
    , _shaderPool(shaderPool)
{
}

void RenderResourceManager::shutdown()
{
    releaseAllMaterials();
    destroyAllMeshes();
    destroyAllTextures();
    _materialCacheByKey.clear();
    _textureCacheByKey.clear();
    _meshCacheByKey.clear();
}

void RenderResourceManager::releaseAllMaterials()
{
    for (auto it = _materials.begin(); it != _materials.end(); ++it) {
        releaseMaterialShader(it->second);
        it->second = GpuMaterial{};
    }
    _materials.clear();
    _materialCacheByKey.clear();
    _shaderPool.collectReleasedPrograms();
}

void RenderResourceManager::destroyAllMeshes()
{
    for (auto& [id, mesh] : _meshes) {
        (void)id;
        _adapter.destroy(mesh.vertexBuffer);
        _adapter.destroy(mesh.dynamicVertexBuffer);
        _adapter.destroy(mesh.indexBuffer);
        _adapter.destroy(mesh.wireframeIndexBuffer);
    }
    _meshes.clear();
}

void RenderResourceManager::destroyAllTextures()
{
    for (auto& [id, tex] : _textures) {
        (void)id;
        if (!tex.borrowed) _adapter.destroy(tex.handle);
    }
    _textures.clear();
    _textureCacheByKey.clear();
}

void RenderResourceManager::removeMaterialCacheEntry(uint64_t id)
{
    for (auto it = _materialCacheByKey.begin(); it != _materialCacheByKey.end();) {
        if (it->second == id) {
            it = _materialCacheByKey.erase(it);
        } else {
            ++it;
        }
    }
}

void RenderResourceManager::removeTextureCacheEntry(uint64_t id)
{
    for (auto it = _textureCacheByKey.begin(); it != _textureCacheByKey.end();) {
        if (it->second == id) {
            it = _textureCacheByKey.erase(it);
        } else {
            ++it;
        }
    }
}

void RenderResourceManager::removeMeshCacheEntry(uint64_t id)
{
    for (auto it = _meshCacheByKey.begin(); it != _meshCacheByKey.end();) {
        if (it->second == id) {
            it = _meshCacheByKey.erase(it);
        } else {
            ++it;
        }
    }
}

void RenderResourceManager::destroyMeshGpuOnly(uint64_t id)
{
    const auto it = _meshes.find(id);
    if (it == _meshes.end()) {
        return;
    }
    _adapter.destroy(it->second.vertexBuffer);
    _adapter.destroy(it->second.dynamicVertexBuffer);
    _adapter.destroy(it->second.indexBuffer);
    _adapter.destroy(it->second.wireframeIndexBuffer);
    _meshes.erase(it);
}

void RenderResourceManager::destroyTextureGpuOnly(uint64_t id)
{
    const auto it = _textures.find(id);
    if (it == _textures.end()) {
        return;
    }
    if (!it->second.borrowed) _adapter.destroy(it->second.handle);
    _textures.erase(it);
}

void RenderResourceManager::destroyMaterialGpuOnly(uint64_t id)
{
    const auto it = _materials.find(id);
    if (it == _materials.end()) {
        return;
    }
    releaseMaterialShader(it->second);
    _materials.erase(it);
}

void RenderResourceManager::releaseMaterialShader(GpuMaterial& material)
{
    material.shaderOwner.reset();
    // The pool sees every explicit holder, including other RRM instances,
    // Passes, UI backends and advanced hosts sharing this program.
    _shaderPool.release(material.shader);
    material.lastShaderReloadAttempt = 0;
    material.lastShaderReloadAttemptSucceeded = false;
    material.shaderReloadFailure.reset();
}

bool RenderResourceManager::replaceMaterialShader(GpuMaterial& material, shader::ShaderProgramOwner owner)
{
    if (!owner.isValid()) return false;
    const auto shader = owner.resource();
    if (material.shader != shader) {
        // Pin the replacement before releasing anything: source deduplication
        // can otherwise make a replacement destroy its own backing program.
        releaseMaterialShader(material);
        material.shader = shader;
    }
    material.shaderOwner = std::move(owner);
    material.lastShaderReloadAttempt = _shaderPool.programSourceRevision(shader);
    material.lastShaderReloadAttemptSucceeded = true;
    material.shaderReloadFailure.reset();
    return true;
}

MeshHandle RenderResourceManager::uploadMeshInternal(const void* vertices,
                                                     uint32_t vertexCount,
                                                     uint32_t vertexStride,
                                                     const VertexLayoutDesc& layout,
                                                     const void* indices,
                                                     uint32_t indexCount,
                                                     bool use32BitIndices,
                                                     bool hasSkinWeights,
                                                     const MeshMorphContractDesc& morph,
                                                     bool buildWireframe,
                                                     std::shared_ptr<const MeshSubmissionInfo> submissionInfo)
{
    MeshHandle out;
    if (!_adapter.isInitialized() || vertices == nullptr || indices == nullptr
        || vertexCount == 0 || indexCount == 0 || vertexStride == 0 || !layout.isValid()) {
        return out;
    }

    bgfx::VertexLayout bgfxLayout;
    if (!buildBgfxVertexLayout(layout, bgfxLayout)) {
        std::fprintf(stderr,
                     "[RenderResourceManager] buildBgfxVertexLayout failed (decl=%u bgfx=%u)\n",
                     layout.strideBytes(), bgfxLayout.getStride());
        return out;
    }

    const uint32_t uploadStride = bgfxLayout.getStride() > 0 ? bgfxLayout.getStride() : vertexStride;
    const uint64_t indexStride = use32BitIndices
        ? sizeof(uint32_t) : sizeof(uint16_t);
    const uint64_t sourceBytesWide = uint64_t(vertexStride) * vertexCount;
    const uint64_t vertexBytesWide = uint64_t(uploadStride) * vertexCount;
    const uint64_t indexBytesWide = uint64_t(indexCount) * indexStride;
    // The adapter accepts 32-bit byte counts. Reject before scanning source
    // data or allocating optional wireframe indices; wrapping would upload a
    // shorter buffer than the mesh metadata describes.
    if (sourceBytesWide > UINT32_MAX || vertexBytesWide > UINT32_MAX ||
        indexBytesWide > UINT32_MAX ||
        (buildWireframe && uint64_t(indexCount) * 2u * indexStride > UINT32_MAX))
        return out;
    const uint32_t vertexBytes = static_cast<uint32_t>(vertexBytesWide);
    const uint32_t indexBytes = static_cast<uint32_t>(indexBytesWide);
    const uint16_t indexFlags   = use32BitIndices ? BGFX_BUFFER_INDEX32 : BGFX_BUFFER_NONE;

    GpuMesh mesh;
    mesh.layout = layout;
    mesh.vertexCount     = vertexCount;
    mesh.indexCount      = indexCount;
    mesh.vertexBufferBytes = vertexBytes;
    mesh.indexBufferBytes = indexBytes;
    mesh.hasSkinWeights  = hasSkinWeights;
    mesh.submissionInfo = std::move(submissionInfo);
    mesh.hasMorphTargets = morph.hasMorphTargets;
    mesh.morphTargetCount = morph.targetCount;
    mesh.morphDeltaCount = morph.deltaCount;
    mesh.morphPayloadChannels = morph.payloadChannels;
    mesh.morphContract = morph.contract;
    mesh.localBoundsValid = computeMeshLocalBounds(
        vertices, vertexCount, vertexStride, layout,
        mesh.localBoundsMin, mesh.localBoundsMax);
    if (mesh.morphContract != nullptr) {
        mesh.morphWeights.reserve(mesh.morphContract->targets.size());
        for (const ayt::resource::MeshMorphTarget& target : mesh.morphContract->targets) {
            mesh.morphWeights.push_back(target.defaultWeight);
        }
    }
    mesh.vertexBuffer = _adapter.createVertexBuffer(vertices, vertexBytes, bgfxLayout);
    mesh.indexBuffer  = _adapter.createIndexBuffer(indices, indexBytes, indexFlags);

    if (buildWireframe) {
        std::vector<WireframePosition> wirePositions;
        const bool hasWirePositions = extractWireframePositions(
            vertices, vertexCount, vertexStride, layout, wirePositions);
        if (use32BitIndices) {
            const auto wireIndices = hasWirePositions
                ? buildFeatureWireframeIndices(
                    static_cast<const uint32_t*>(indices), indexCount,
                    wirePositions.data(), vertexCount)
                : buildTriangleWireframeIndices(
                    static_cast<const uint32_t*>(indices), indexCount);
            mesh.wireframeIndexCount = static_cast<uint32_t>(wireIndices.size());
            if (!wireIndices.empty()) {
                mesh.wireframeIndexBuffer = _adapter.createIndexBuffer(
                    wireIndices.data(),
                    static_cast<uint32_t>(wireIndices.size() * sizeof(uint32_t)),
                    BGFX_BUFFER_INDEX32);
                if (bgfx::isValid(mesh.wireframeIndexBuffer))
                    mesh.wireframeIndexBufferBytes = wireIndices.size() * sizeof(uint32_t);
            }
        } else {
            const auto wireIndices = hasWirePositions
                ? buildFeatureWireframeIndices(
                    static_cast<const uint16_t*>(indices), indexCount,
                    wirePositions.data(), vertexCount)
                : buildTriangleWireframeIndices(
                    static_cast<const uint16_t*>(indices), indexCount);
            mesh.wireframeIndexCount = static_cast<uint32_t>(wireIndices.size());
            if (!wireIndices.empty()) {
                mesh.wireframeIndexBuffer = _adapter.createIndexBuffer(
                    wireIndices.data(),
                    static_cast<uint32_t>(wireIndices.size() * sizeof(uint16_t)),
                    BGFX_BUFFER_NONE);
                if (bgfx::isValid(mesh.wireframeIndexBuffer))
                    mesh.wireframeIndexBufferBytes = wireIndices.size() * sizeof(uint16_t);
            }
        }

    }
    if (!bgfx::isValid(mesh.vertexBuffer) || !bgfx::isValid(mesh.indexBuffer)) {
        std::fprintf(stderr,
                     "[RenderResourceManager] GPU mesh upload failed (stride=%u verts=%u indices=%u)\n",
                     uploadStride, vertexCount, indexCount);
        _adapter.destroy(mesh.vertexBuffer);
        _adapter.destroy(mesh.indexBuffer);
        _adapter.destroy(mesh.wireframeIndexBuffer);
        return out;
    }

    const uint64_t id = _nextMeshId++;
    _meshes.emplace(id, mesh);
    out.id = id;
    return out;
}

MeshHandle RenderResourceManager::createMesh(const void* vertices,
                                             uint32_t vertexCount,
                                             const VertexLayoutDesc& layout,
                                             const uint16_t* indices,
                                             uint32_t indexCount)
{
    return uploadMeshInternal(vertices, vertexCount, layout.strideBytes(), layout, indices,
                              indexCount, false);
}

MeshHandle RenderResourceManager::createMesh32(const void* vertices,
                                               uint32_t vertexCount,
                                               const VertexLayoutDesc& layout,
                                               const uint32_t* indices,
                                               uint32_t indexCount, bool buildWireframe)
{
    return uploadMeshInternal(vertices, vertexCount, layout.strideBytes(), layout, indices,
                              indexCount, true, false, {}, buildWireframe);
}

MeshHandle RenderResourceManager::createMeshFromResourceData(const void* vertices,
                                                             uint32_t vertexCount,
                                                             uint32_t vertexStride,
                                                             const VertexLayoutDesc& layout,
                                                             const uint32_t* indices,
                                                             uint32_t indexCount,
                                                             bool hasSkinWeights,
                                                             const MeshMorphContractDesc& morph,
                                                             std::shared_ptr<const MeshSubmissionInfo> submissionInfo)
{
    if (indices == nullptr || indexCount == 0 ||
        uint64_t(vertexCount) * vertexStride > UINT32_MAX ||
        uint64_t(indexCount) * sizeof(uint32_t) > UINT32_MAX) {
        return {};
    }

    // §P1 L1 (2026-08-24) — short-circuit the O(N) index scan when
    // the mesh has fewer than 65536 vertices. maxIndex cannot exceed
    // vertexCount-1 for any well-formed mesh, so the scan is
    // guaranteed-safe to skip. Hot-reload paths re-call this function
    // every frame for the same mesh, so the elimination matters more
    // than the bound itself.
    if (vertexCount >= 65536u) {
        uint32_t maxIndex = 0;
        for (uint32_t i = 0; i < indexCount; ++i) {
            maxIndex = std::max(maxIndex, indices[i]);
        }
        if (maxIndex < 65536u) {
            std::vector<uint16_t> narrowed(indexCount);
            for (uint32_t i = 0; i < indexCount; ++i) {
                narrowed[i] = static_cast<uint16_t>(indices[i]);
            }
            return uploadMeshInternal(vertices, vertexCount, vertexStride, layout, narrowed.data(),
                                      indexCount, false, hasSkinWeights, morph,true,std::move(submissionInfo));
        }
        return uploadMeshInternal(vertices, vertexCount, vertexStride, layout, indices,
                                  indexCount, true, hasSkinWeights, morph,true,std::move(submissionInfo));
    }
    // vertexCount < 65536 ⇒ every index fits in uint16. Narrow
    // without scanning.
    std::vector<uint16_t> narrowed(indexCount);
    for (uint32_t i = 0; i < indexCount; ++i) {
        narrowed[i] = static_cast<uint16_t>(indices[i]);
    }
    return uploadMeshInternal(vertices, vertexCount, vertexStride, layout, narrowed.data(),
                              indexCount, false, hasSkinWeights, morph,true,std::move(submissionInfo));
}

MeshHandle RenderResourceManager::loadMesh(const std::string& assetReference)
{
    if (assetReference.empty()) {
        return {};
    }

    // Scene components store portable references. ResourceManager's loose
    // loader expects a filesystem path; resolve before loading and caching.
    const std::string path = ayt::resource::resolveAssetPath({}, assetReference);

    const std::string key = normalizeAssetPathKey(path);
    if (!key.empty()) {
        const auto cached = _meshCacheByKey.find(key);
        if (cached != _meshCacheByKey.end()) {
            MeshHandle out;
            out.id = cached->second;
            return out;
        }
    }

    // P0: L2 load must go through ResourceManager (cache/deps/pak/hot-reload).
    // Do not call ResourceRegistry::loadByPath from the renderer path.
    const std::shared_ptr<ayt::resource::IMesh> mesh =
        ayt::resource::ResourceManager::instance().load<ayt::resource::IMesh>(path);
    if (!mesh) {
        std::fprintf(stderr, "[RenderResourceManager] loadMesh failed: ResourceManager '%s'\n",
                     path.c_str());
        return {};
    }

    const MeshHandle handle = uploadMeshFromResource(*this, *mesh);
    if (!handle.isValid()) {
        std::fprintf(stderr,
                     "[RenderResourceManager] loadMesh failed: GPU upload '%s' (verts=%u stride=%u)\n",
                     path.c_str(), mesh->getVertexCount(), mesh->getVertexStride());
    }
    if (handle.isValid() && !key.empty()) {
        _meshCacheByKey.emplace(key, handle.id);
    }
    return handle;
}

MeshHandle RenderResourceManager::createUnitCube()
{
    if (!_adapter.isInitialized()) {
        return {};
    }
    return createMesh(kUnitCubeVertices,
                      static_cast<uint32_t>(sizeof(kUnitCubeVertices) / sizeof(PosVertex)),
                      VertexLayoutDesc::position3(),
                      kUnitCubeIndices,
                      static_cast<uint32_t>(sizeof(kUnitCubeIndices) / sizeof(uint16_t)));
}

MeshHandle RenderResourceManager::createTexturedUnitCube()
{
    if (!_adapter.isInitialized()) {
        return {};
    }
    // The cube is also used by the built-in PBR/Deferred paths. Preserve its
    // existing positions, winding and UVs while supplying their vertex inputs.
    struct Vertex {
        float position[3], normal[3], uv[2], tangent[4];
        uint8_t boneIndices[4];
        float boneWeights[4];
    };
    constexpr size_t vertexCount = sizeof(kTexturedCubeVertices) / sizeof(PosUvVertex);
    std::array<Vertex, vertexCount> vertices{};
    const ayt::math::FVector3 normals[] = {
        {0,0,-1}, {0,0,1}, {1,0,0}, {-1,0,0}, {0,1,0}, {0,-1,0},
    };
    static_assert(sizeof(normals) / sizeof(normals[0]) * 4 == vertexCount);
    const auto position = [](const PosUvVertex& vertex) {
        return ayt::math::FVector3{vertex.x, vertex.y, vertex.z};
    };
    for (size_t face = 0; face < vertexCount / 4; ++face) {
        const auto* corners = kTexturedCubeVertices + face * 4;
        const auto tangent = (position(corners[1]) - position(corners[0])) * .5f;
        const auto bitangent = (position(corners[0]) - position(corners[3])) * .5f;
        const auto& normal = normals[face];
        const float sign = normal.cross(tangent).dot(bitangent) < 0.f ? -1.f : 1.f;
        for (size_t i = 0; i < 4; ++i) {
            const auto& p = corners[i];
            vertices[face * 4 + i] = {{p.x, p.y, p.z}, {normal.x, normal.y, normal.z},
                {p.u, p.v}, {tangent.x, tangent.y, tangent.z, sign}, {0,0,0,0}, {1,0,0,0}};
        }
    }
    auto layout = VertexLayoutDesc::position3Normal3TexCoord2();
    if (!layout.add({VertexAttribute::Tangent, 4, VertexComponentType::Float, false})
        || !layout.add({VertexAttribute::BoneIndices, 4, VertexComponentType::Uint8, false})
        || !layout.add({VertexAttribute::BoneWeights, 4, VertexComponentType::Float, false})
        || layout.strideBytes() != sizeof(Vertex)) return {};
    return createMesh(vertices.data(), static_cast<uint32_t>(vertexCount), layout,
                      kTexturedCubeIndices,
                      static_cast<uint32_t>(sizeof(kTexturedCubeIndices) / sizeof(uint16_t)));
}

MeshHandle RenderResourceManager::createUnitQuad()
{
    if (!_adapter.isInitialized()) {
        return {};
    }
    return createMesh(kUnitQuadVertices,
                      static_cast<uint32_t>(sizeof(kUnitQuadVertices) / sizeof(PosUvVertex)),
                      VertexLayoutDesc::position3TexCoord2(),
                      kUnitQuadIndices,
                      static_cast<uint32_t>(sizeof(kUnitQuadIndices) / sizeof(uint16_t)));
}

MeshHandle RenderResourceManager::createDynamicMesh2D(
    const DynamicVertex2D* vertices, uint32_t vertexCount,
    const uint16_t* indices, uint32_t indexCount) {
    if (!_adapter.isInitialized() || !indices || !indexCount ||
        indexCount>24576 || indexCount%3) return {};
    std::vector<PosUvVertex> packed;
    if (!packDynamic2D(vertices,vertexCount,packed)) return {};
    for (uint32_t i=0;i<indexCount;i+=3)
        if (indices[i]>=vertexCount || indices[i+1]>=vertexCount ||
            indices[i+2]>=vertexCount || indices[i]==indices[i+1] ||
            indices[i]==indices[i+2] || indices[i+1]==indices[i+2])
            return {};
    const auto layout=VertexLayoutDesc::position3TexCoord2();
    bgfx::VertexLayout gpuLayout;
    if (!buildBgfxVertexLayout(layout,gpuLayout) ||
        gpuLayout.getStride()!=sizeof(PosUvVertex)) return {};
    GpuMesh mesh;
    mesh.layout=layout;
    mesh.vertexCount=vertexCount;
    mesh.indexCount=indexCount;
    mesh.vertexBufferBytes=std::uint64_t(vertexCount)*sizeof(PosUvVertex);
    mesh.indexBufferBytes=std::uint64_t(indexCount)*sizeof(uint16_t);
    mesh.localBoundsValid=computeMeshLocalBounds(packed.data(),vertexCount,
        sizeof(PosUvVertex),layout,mesh.localBoundsMin,mesh.localBoundsMax);
    mesh.dynamicVertexBuffer=_adapter.createDynamicVertexBuffer(
        packed.data(),std::uint32_t(mesh.vertexBufferBytes),gpuLayout);
    mesh.indexBuffer=_adapter.createIndexBuffer(indices,
        std::uint32_t(mesh.indexBufferBytes));
    if (!BGFXAdapter::isValid(mesh.dynamicVertexBuffer) ||
        !BGFXAdapter::isValid(mesh.indexBuffer)) {
        _adapter.destroy(mesh.dynamicVertexBuffer);
        _adapter.destroy(mesh.indexBuffer);
        return {};
    }
    const auto id=_nextMeshId++;
    _meshes.emplace(id,std::move(mesh));
    return MeshHandle{id};
}

bool RenderResourceManager::updateDynamicMesh2D(
    MeshHandle handle, const DynamicVertex2D* vertices, uint32_t vertexCount) {
    const auto found=_meshes.find(handle.id);
    if (found==_meshes.end() ||
        !BGFXAdapter::isValid(found->second.dynamicVertexBuffer) ||
        vertexCount!=found->second.vertexCount) return false;
    std::vector<PosUvVertex> packed;
    if (!packDynamic2D(vertices,vertexCount,packed)) return false;
    ayt::math::FVector3 boundsMin,boundsMax;
    const bool boundsValid=computeMeshLocalBounds(packed.data(),vertexCount,
        sizeof(PosUvVertex),found->second.layout,boundsMin,boundsMax);
    if (!boundsValid || !_adapter.updateDynamicVertexBuffer(
            found->second.dynamicVertexBuffer,packed.data(),
            std::uint32_t(found->second.vertexBufferBytes))) return false;
    found->second.localBoundsMin=boundsMin;
    found->second.localBoundsMax=boundsMax;
    found->second.localBoundsValid=true;
    return true;
}

void RenderResourceManager::destroyMesh(MeshHandle& mesh)
{
    if (!mesh.isValid()) {
        mesh = {};
        return;
    }

    removeMeshCacheEntry(mesh.id);
    // §P1 M7 (2026-08-24) — only the entry for this mesh was stale;
    // clearing the entire cache forced every other mesh to re-upload on
    // its next loadMesh(samePath). The path-keyed cache is dedup-safe
    // (one key = one mesh), so removing the dead entry is sufficient.
    // Full LRU eviction remains future work; until then any cross-key
    // stale lookup is no worse than before and we avoid the O(n) clear.

    const auto it = _meshes.find(mesh.id);
    if (it != _meshes.end()) {
        _adapter.destroy(it->second.vertexBuffer);
        _adapter.destroy(it->second.dynamicVertexBuffer);
        _adapter.destroy(it->second.indexBuffer);
        _adapter.destroy(it->second.wireframeIndexBuffer);
        _meshes.erase(it);
    }
    mesh = {};
}

bool RenderResourceManager::hasMorphTargets(MeshHandle mesh) const noexcept
{
    const auto it = _meshes.find(mesh.id);
    return it != _meshes.end() && it->second.hasMorphTargets
        && it->second.morphContract != nullptr;
}

uint32_t RenderResourceManager::morphTargetCount(MeshHandle mesh) const noexcept
{
    const auto it = _meshes.find(mesh.id);
    return it != _meshes.end() ? it->second.morphTargetCount : 0u;
}

std::string RenderResourceManager::morphTargetName(MeshHandle mesh, uint32_t targetIndex) const
{
    const auto it = _meshes.find(mesh.id);
    if (it == _meshes.end() || it->second.morphContract == nullptr
        || targetIndex >= it->second.morphContract->targets.size()) {
        return {};
    }
    return it->second.morphContract->targets[targetIndex].name;
}

bool RenderResourceManager::setMorphWeight(MeshHandle mesh,
                                           uint32_t targetIndex,
                                           float weight)
{
    const auto it = _meshes.find(mesh.id);
    if (it == _meshes.end() || !std::isfinite(weight)
        || targetIndex >= it->second.morphWeights.size()) {
        return false;
    }
    it->second.morphWeights[targetIndex] = weight;
    return true;
}

bool RenderResourceManager::setMorphWeight(MeshHandle mesh,
                                           const std::string& targetName,
                                           float weight)
{
    const auto it = _meshes.find(mesh.id);
    if (it == _meshes.end() || it->second.morphContract == nullptr
        || !std::isfinite(weight)) {
        return false;
    }
    const auto& targets = it->second.morphContract->targets;
    const auto targetIt = std::find_if(targets.begin(), targets.end(),
        [&](const ayt::resource::MeshMorphTarget& target) {
            return target.name == targetName;
        });
    if (targetIt == targets.end()) return false;
    return setMorphWeight(mesh, static_cast<uint32_t>(targetIt - targets.begin()), weight);
}

float RenderResourceManager::morphWeight(MeshHandle mesh, uint32_t targetIndex) const noexcept
{
    const auto it = _meshes.find(mesh.id);
    if (it == _meshes.end() || targetIndex >= it->second.morphWeights.size()) {
        return 0.0f;
    }
    return it->second.morphWeights[targetIndex];
}

MaterialHandle RenderResourceManager::createMaterialFromPhoskia(const std::string& source,
                                                                const std::string& cacheKey)
{
    MaterialHandle out;
    if (source.empty()) {
        return out;
    }

    if (!cacheKey.empty()) {
        const auto cached = _materialCacheByKey.find(cacheKey);
        if (cached != _materialCacheByKey.end()) {
            out.id = cached->second;
            return out;
        }
    }

    auto shader = acquireProgramOwner(_shaderPool, [&] { return _shaderPool.acquire(source, cacheKey); });
    if (!shader.isValid()) {
        for (const std::string& err : _shaderPool.lastCompileErrors()) {
            std::fprintf(stderr, "  shader: %s\n", err.c_str());
        }
        return out;
    }

    GpuMaterial material;
    if (!replaceMaterialShader(material, std::move(shader))) return out;

    const uint64_t id = _nextMaterialId++;
    _materials.emplace(id, std::move(material));
    if (!cacheKey.empty()) {
        _materialCacheByKey.emplace(cacheKey, id);
    }
    out.id = id;
    return out;
}

MaterialHandle RenderResourceManager::createMaterialFromBgfxSc(const std::string& vertexSc,
                                                               const std::string& fragmentSc,
                                                               const std::string& varyingDefSc,
                                                               const std::string& cacheKey)
{
    MaterialHandle out;
    if (vertexSc.empty() || fragmentSc.empty() || varyingDefSc.empty()) {
        return out;
    }

    // Always allocate a NEW GpuMaterial instance. The shader pool still
    // dedupes compile artifacts via cacheKey+source; material instances
    // must stay unique so cube/ground (same .sc program, different
    // baseColor/albedo) cannot overwrite each other.
    std::fprintf(stderr, "[RenderResourceManager] compiling bgfx .sc material '%s'\n",
                 cacheKey.empty() ? "(anonymous)" : cacheKey.c_str());
    std::fflush(stderr);

    auto shader = acquireProgramOwner(_shaderPool, [&] { return _shaderPool.acquireFromBgfxSc(vertexSc, fragmentSc, varyingDefSc, cacheKey); });
    if (!shader.isValid()) {
        std::fprintf(stderr,
                     "[RenderResourceManager] createMaterialFromBgfxSc failed '%s'\n",
                     cacheKey.c_str());
        for (const std::string& err : _shaderPool.lastCompileErrors()) {
            std::fprintf(stderr, "  shader: %s\n", err.c_str());
        }
        std::fflush(stderr);
        return out;
    }

    GpuMaterial material;
    if (!replaceMaterialShader(material, std::move(shader))) return out;
    const uint64_t id = _nextMaterialId++;
    _materials.emplace(id, std::move(material));
    out.id = id;
    std::fprintf(stderr,
                 "[RenderResourceManager] bgfx .sc material ready '%s' id=%llu\n",
                 cacheKey.c_str(),
                 static_cast<unsigned long long>(id));
    std::fflush(stderr);
    return out;
}

MaterialHandle RenderResourceManager::createMaterial2D(
    const Material2DDesc& desc, const std::string& cacheKey)
{
    if (!desc.albedo.isValid()
        || _textures.find(desc.albedo.id) == _textures.end()) {
        return {};
    }
    const auto isKnownOptionalTexture = [this](TextureHandle texture) {
        return !texture.isValid()
            || _textures.find(texture.id) != _textures.end();
    };
    if (!isKnownOptionalTexture(desc.normal)
        || !isKnownOptionalTexture(desc.roughnessMap)
        || !isKnownOptionalTexture(desc.emissiveMap)) {
        return {};
    }
    if (desc.alphaMode >= Material2DAlphaMode::Count) {
        return {};
    }

    MaterialHandle material = createMaterialFromPhoskia(
        kWorldLit2DMaterialPhoskiaSource, cacheKey);
    if (!material.isValid()) {
        return {};
    }

    setMaterialTexture(material, "albedoMap", desc.albedo);
    if (desc.normal.isValid()) {
        setMaterialTexture(material, "normalMap", desc.normal);
    }
    if (desc.roughnessMap.isValid()) {
        setMaterialTexture(material, "roughnessMap", desc.roughnessMap);
    }
    if (desc.emissiveMap.isValid()) {
        setMaterialTexture(material, "emissiveMap", desc.emissiveMap);
    }

    const auto finiteClamped = [](float value, float fallback,
                                  float minimum, float maximum) noexcept {
        return std::clamp(std::isfinite(value) ? value : fallback,
                          minimum, maximum);
    };
    const float metallic = finiteClamped(desc.metallic, 0.0f, 0.0f, 1.0f);
    const float roughness = finiteClamped(desc.roughness, 0.75f, 0.045f, 1.0f);
    const float ao = finiteClamped(desc.ambientOcclusion, 1.0f, 0.0f, 1.0f);
    const float emissive = finiteClamped(
        desc.emissiveStrength, 0.0f, 0.0f, 64.0f);
    const float alphaCutoff = finiteClamped(
        desc.alphaCutoff, 0.5f, 0.0f, 1.0f);

    setMaterialFloat(material, "metallic", metallic);
    setMaterialFloat(material, "roughness", roughness);
    setMaterialFloat(material, "ao", ao);
    setMaterialFloat(material, "normalYSign", desc.invertNormalY ? -1.0f : 1.0f);
    setMaterialVec3(material, "emissive", emissive, emissive, emissive);
    setMaterialModel(material, MaterialModel::StandardLit);
    setMaterialSurfaceProperties(
        material, static_cast<int>(desc.alphaMode), alphaCutoff,
        desc.doubleSided);
    return material;
}

void RenderResourceManager::resetMaterialBindingCache(GpuMaterial& material)
{
    material.colorBinding = shader::InvalidBinding;
    material.mat4Binding  = shader::InvalidBinding;
    material.boneBlockBinding = shader::InvalidBinding;
}

void RenderResourceManager::rebindMaterialAfterShaderSwap(GpuMaterial& material)
{
    resetMaterialBindingCache(material);

    for (GpuMaterial::UniformSlot& slot : material.uniformSlots) {
        if (slot.name.empty()) {
            slot.binding = shader::InvalidBinding;
            continue;
        }
        slot.binding = material.shader.getUniformBinding(slot.name);
    }
    for (GpuMaterial::TextureSlot& slot : material.textures) {
        if (slot.name.empty()) {
            slot.binding = shader::InvalidBinding;
            continue;
        }
        slot.binding = material.shader.getTextureBinding(slot.name);
    }
}

MaterialHandle RenderResourceManager::createMaterialFromFile(const std::string& path)
{
    if (path.empty()) {
        std::fprintf(stderr, "[RenderResourceManager] createMaterialFromFile: empty path\n");
        return MaterialHandle{};
    }
    if (!ayt::io::File::existsUtf8(path)) {
        std::fprintf(stderr, "[RenderResourceManager] createMaterialFromFile: missing '%s'\n",
                     path.c_str());
        return MaterialHandle{};
    }

    // Always create a NEW GpuMaterial instance. Many .aymat files share one
    // .phoskia; caching materials by shader path made the second aymat
    // overwrite the first (cube + ground both became ground's gray-green,
    // same tex.idx, no distinct colors / broken shadow readback).
    // The ShaderResourcePool still shares the compiled GPU program.
    auto shader = acquireProgramOwner(_shaderPool, [&] { return _shaderPool.compileFromFile(path); });
    if (!shader.isValid()) {
        for (const std::string& err : _shaderPool.lastCompileErrors()) {
            std::fprintf(stderr, "  shader: %s\n", err.c_str());
        }
        return MaterialHandle{};
    }

    GpuMaterial material;
    if (!replaceMaterialShader(material, std::move(shader))) return MaterialHandle{};
    material.shaderSourcePath = path;

    const uint64_t id = _nextMaterialId++;
    _materials.emplace(id, std::move(material));

    MaterialHandle out;
    out.id = id;
    return out;
}

void RenderResourceManager::refreshMaterialsAfterHotReload()
{
    for (auto& [materialId, material] : _materials) {
        (void)materialId;
        if (material.shaderSourcePath.empty()) {
            continue;
        }
        const uint64_t revision = _shaderPool.programSourceRevision(material.shader);
        if (material.shader.isValid()
            && (!_shaderPool.isProgramStale(material.shader)
                || (revision == material.lastShaderReloadAttempt
                    && (material.lastShaderReloadAttemptSucceeded
                        || material.shaderReloadFailure.blocked(_shaderPool))))) {
            continue;
        }
        material.lastShaderReloadAttempt = revision;
        material.lastShaderReloadAttemptSucceeded = false;

        std::fprintf(stderr,
                     "[RenderResourceManager] hot-reload refresh '%s'\n",
                     material.shaderSourcePath.c_str());

        auto fresh = acquireProgramOwner(_shaderPool, [&] { return _shaderPool.compileFromFile(material.shaderSourcePath); });
        if (!fresh.isValid()) {
            material.shaderReloadFailure.record(_shaderPool);
            for (const std::string& err : _shaderPool.lastCompileErrors()) {
                std::fprintf(stderr, "  shader reload: %s\n", err.c_str());
            }
            continue;
        }

        if (replaceMaterialShader(material, std::move(fresh))) {
            rebindMaterialAfterShaderSwap(material);
        } else {
            material.shaderReloadFailure.record(_shaderPool);
        }
    }
}

uint32_t RenderResourceManager::reloadMaterialsForShaderFile(const std::string& shaderPath)
{
    if (shaderPath.empty()) {
        return 0;
    }

    const std::string key = normalizeAssetPathKey(shaderPath);
    uint32_t updated = 0;
    for (auto& [materialId, material] : _materials) {
        (void)materialId;
        if (material.shaderSourcePath.empty()) {
            continue;
        }
        if (normalizeAssetPathKey(material.shaderSourcePath) != key) {
            continue;
        }

        std::fprintf(stderr,
                     "[RenderResourceManager] reload shader '%s' for material id=%llu\n",
                     shaderPath.c_str(),
                     static_cast<unsigned long long>(materialId));

        auto fresh = acquireProgramOwner(_shaderPool, [&] { return _shaderPool.compileFromFile(shaderPath); });
        if (!fresh.isValid()) {
            for (const std::string& err : _shaderPool.lastCompileErrors()) {
                std::fprintf(stderr, "  shader reload: %s\n", err.c_str());
            }
            continue;
        }

        if (replaceMaterialShader(material, std::move(fresh))) {
            rebindMaterialAfterShaderSwap(material);
            ++updated;
        }
    }
    return updated;
}

bool RenderResourceManager::reloadMeshFromPath(const std::string& path)
{
    const std::string key = normalizeAssetPathKey(path);
    if (key.empty()) {
        return false;
    }
    const auto cached = _meshCacheByKey.find(key);
    if (cached == _meshCacheByKey.end()) {
        return false;
    }
    const uint64_t id = cached->second;

    const auto mesh = ayt::resource::ResourceManager::instance().load<ayt::resource::IMesh>(path);
    if (!mesh || !mesh->isLoaded() || ayt::resource::ResourceManager::instance().hasLoadFailed(path)) {
        std::fprintf(stderr, "[RenderResourceManager] reloadMesh L2 miss '%s'\n", path.c_str());
        return false;
    }

    // Prepare the replacement while the last good GPU buffers remain resident.
    // A rejected upload must leave the stable handle usable by existing draws.
    const MeshHandle fresh = uploadMeshFromResource(*this, *mesh);
    if (!fresh.isValid()) {
        std::fprintf(stderr, "[RenderResourceManager] reloadMesh upload failed '%s'\n",
                     path.c_str());
        return false;
    }

    if (fresh.id != id) {
        std::swap(_meshes.at(id), _meshes.at(fresh.id));
        destroyMeshGpuOnly(fresh.id);
    }
    _meshCacheByKey[key] = id;
    std::fprintf(stderr, "[RenderResourceManager] reloadMesh ok '%s' id=%llu\n",
                 path.c_str(), static_cast<unsigned long long>(id));
    return true;
}

bool RenderResourceManager::reloadMaterialFromPath(const std::string& path)
{
    const std::string key = normalizeAssetPathKey(path);
    if (key.empty()) {
        return false;
    }
    const auto cached = _materialCacheByKey.find(key);
    if (cached == _materialCacheByKey.end()) {
        return false;
    }
    const uint64_t id = cached->second;

    const auto material =
        ayt::resource::ResourceManager::instance().load<ayt::resource::IMaterial>(path);
    if (!material || !material->isLoaded() || ayt::resource::ResourceManager::instance().hasLoadFailed(path)) {
        std::fprintf(stderr, "[RenderResourceManager] reloadMaterial L2 miss '%s'\n",
                     path.c_str());
        return false;
    }

    // Stage a distinct instance before retiring the last good Scene material.
    // Failed shader acquisition must preserve both the stable handle and cache.
    MaterialHandle fresh = bindMaterialFromResource(*this, *material, path);
    if (!fresh.isValid()) {
        std::fprintf(stderr, "[RenderResourceManager] reloadMaterial bind failed '%s'\n",
                     path.c_str());
        return false;
    }

    if (fresh.id != id) {
        destroyMaterialGpuOnly(id);
        _materials[id] = std::move(_materials.at(fresh.id));
        _materials.erase(fresh.id);
    }
    _materialCacheByKey[key] = id;
    std::fprintf(stderr, "[RenderResourceManager] reloadMaterial ok '%s' id=%llu\n",
                 path.c_str(), static_cast<unsigned long long>(id));
    return true;
}

bool RenderResourceManager::reloadTextureFromPath(const std::string& path)
{
    return reloadTextureFromPathImpl(path, nullptr, 0);
}

bool RenderResourceManager::reloadTextureFromPathImpl(const std::string& path,
    std::vector<ayt::resource::ResourceConsumerRefresh>* outcomes, uint64_t contextId)
{
    if (normalizeAssetPathKey(path).empty()) {
        return false;
    }

    using ayt::resource::ResourceRefreshState;
    // A report must not create residency just to describe an unused path.
    if (!_textureCacheByKey.contains(textureSamplingCacheKey(path, false))
        && !_textureCacheByKey.contains(textureSamplingCacheKey(path, true))) {
        if (outcomes) {
            outcomes->push_back({ResourceRefreshState::NotResident, "linear", 0, contextId, {}});
            outcomes->push_back({ResourceRefreshState::NotResident, "sRGB", 0, contextId, {}});
        }
        return false;
    }
    auto& cpu = ayt::resource::ResourceManager::instance();
    auto texture = cpu.load<ayt::resource::ITexture>(path);
    if (cpu.hasLoadFailed(path) || (texture && !texture->isLoaded())) texture.reset();
    bool refreshed = false;
    for (const bool srgb : {false, true}) {
        const std::string key = textureSamplingCacheKey(path, srgb);
        const auto cached = _textureCacheByKey.find(key);
        ayt::resource::ResourceConsumerRefresh* outcome = nullptr;
        if (outcomes) {
            outcomes->push_back({ResourceRefreshState::NotResident, srgb ? "sRGB" : "linear",
                0, contextId, {}});
            outcome = &outcomes->back();
        }
        if (cached == _textureCacheByKey.end()) {
            continue;
        }
        const uint64_t id = cached->second;
        if (outcome) {
            outcome->resourceId = id;
            outcome->state = ResourceRefreshState::Retained;
            outcome->diagnostic = "replacement preparation or device admission failed; previous texture retained";
        }
        // An anonymous upload avoids both a cache hit on the old variant and
        // publication before preparation succeeds. Each sampling variant keeps
        // its previous texture on failure and its public handle on success.
        TextureHandle fresh;
        if (texture) {
            const auto plan = prepareTextureUploadForDevice(*texture, srgb);
            if (!plan.isValid()) {
                if (outcome) outcome->diagnostic = "texture preparation rejected: " + plan.diagnostic;
            } else {
                fresh = createTextureFromPlan(plan, {});
                if (!fresh.isValid() && outcome)
                    outcome->diagnostic = "device texture creation rejected "
                        + std::to_string(plan.width) + "x" + std::to_string(plan.height)
                        + " format=" + std::to_string(static_cast<unsigned>(plan.format))
                        + " mips=" + std::to_string(plan.mipCount) + "; previous texture retained";
            }
        } else {
            const DecodedImage image = decodeImageFile(path);
            if (image.isValid()) {
                fresh = createTextureFromRgba8(image.width, image.height,
                                              image.rgba8.data(), {}, srgb);
                if (!fresh.isValid() && outcome)
                    outcome->diagnostic = "device RGBA8 texture creation rejected; previous texture retained";
            } else if (outcome) {
                outcome->diagnostic = "published texture could not be decoded; previous texture retained";
            }
        }
        if (!fresh.isValid()) {
            std::fprintf(stderr,
                         "[RenderResourceManager] reloadTexture upload failed '%s' (%s)\n",
                         path.c_str(), srgb ? "sRGB" : "linear");
            continue;
        }
        if (fresh.id != id) {
            std::swap(_textures.at(id), _textures.at(fresh.id));
            destroyTextureGpuOnly(fresh.id);
        }
        _textureCacheByKey[key] = id;
        if (outcome) {
            outcome->state = ResourceRefreshState::Updated;
            outcome->diagnostic.clear();
        }
        std::fprintf(stderr,
                     "[RenderResourceManager] reloadTexture ok '%s' id=%llu (%s)\n",
                     path.c_str(), static_cast<unsigned long long>(id),
                     srgb ? "sRGB" : "linear");
        refreshed = true;
    }
    return refreshed;
}

bool RenderResourceManager::onResourceFileChanged(const std::string& path)
{
    const auto outcomes = onResourceFileChangedWithReport(path, 0);
    return std::any_of(outcomes.begin(), outcomes.end(), [](const auto& outcome) {
        return outcome.state == ayt::resource::ResourceRefreshState::Updated;
    });
}

std::vector<ayt::resource::ResourceConsumerRefresh>
RenderResourceManager::onResourceFileChangedWithReport(const std::string& path, uint64_t contextId)
{
    using ayt::resource::ResourceRefreshState;
    std::vector<ayt::resource::ResourceConsumerRefresh> outcomes;
    outcomes.reserve(2);
    if (path.empty()) {
        outcomes.push_back({ResourceRefreshState::NotHandled, {}, 0, contextId, "empty resource path"});
        return outcomes;
    }

    const std::string key = normalizeAssetPathKey(path);
    const auto dot = key.find_last_of('.');
    const std::string ext = (dot == std::string::npos) ? std::string{} : key.substr(dot);

    const auto single = [&](const auto& cache, const char* variant, auto&& reload) {
        const auto cached = cache.find(key);
        if (cached == cache.end()) {
            outcomes.push_back({ResourceRefreshState::NotResident, variant, 0, contextId, {}});
            return;
        }
        const uint64_t id = cached->second;
        outcomes.push_back({ResourceRefreshState::Retained, variant, id, contextId,
            "replacement preparation or device admission failed; previous resource retained"});
        if (reload()) {
            outcomes.back().state = ResourceRefreshState::Updated;
            outcomes.back().diagnostic.clear();
        }
    };
    if (ayt::asset_format::matchesPath(path, ayt::asset_format::Id::Mesh)) {
        single(_meshCacheByKey, "mesh", [&] { return reloadMeshFromPath(path); });
        return outcomes;
    }
    if (ayt::asset_format::matchesPath(path, ayt::asset_format::Id::Material)) {
        single(_materialCacheByKey, "material", [&] { return reloadMaterialFromPath(path); });
        return outcomes;
    }
    if (ayt::asset_format::matchesPath(path, ayt::asset_format::Id::Texture)
        || ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga"
        || ext == ".bmp" || ext == ".hdr") {
        reloadTextureFromPathImpl(path, &outcomes, contextId);
        return outcomes;
    }

    // Unknown extension: try whichever path cache has it.
    if (_meshCacheByKey.contains(key))
        single(_meshCacheByKey, "mesh", [&] { return reloadMeshFromPath(path); });
    else if (_materialCacheByKey.contains(key))
        single(_materialCacheByKey, "material", [&] { return reloadMaterialFromPath(path); });
    else if (_textureCacheByKey.contains(textureSamplingCacheKey(path, false))
        || _textureCacheByKey.contains(textureSamplingCacheKey(path, true)))
        reloadTextureFromPathImpl(path, &outcomes, contextId);
    else outcomes.push_back({ResourceRefreshState::NotHandled, {}, 0, contextId, {}});
    return outcomes;
}

MaterialHandle RenderResourceManager::loadMaterial(const std::string& assetReference)
{
    if (assetReference.empty()) {
        return {};
    }

    const std::string path = ayt::resource::resolveAssetPath({}, assetReference);

    const std::string key = normalizeAssetPathKey(path);
    if (!key.empty()) {
        const auto cached = _materialCacheByKey.find(key);
        if (cached != _materialCacheByKey.end()) {
            MaterialHandle out;
            out.id = cached->second;
            return out;
        }
    }

    // P0: L2 load must go through ResourceManager (cache/deps/pak/hot-reload).
    const std::shared_ptr<ayt::resource::IMaterial> material =
        ayt::resource::ResourceManager::instance().load<ayt::resource::IMaterial>(path);
    if (!material) {
        std::fprintf(stderr, "[RenderResourceManager] loadMaterial failed: ResourceManager '%s'\n",
                     path.c_str());
        return {};
    }

    MaterialHandle handle = bindMaterialFromResource(*this, *material, path);
    if (!handle.isValid()) {
        std::fprintf(stderr, "[RenderResourceManager] loadMaterial failed: bridge '%s'\n",
                     path.c_str());
    }
    if (handle.isValid() && !key.empty()) {
        _materialCacheByKey.emplace(key, handle.id);
    }
    return handle;
}

void RenderResourceManager::destroyMaterial(MaterialHandle& material)
{
    if (!material.isValid()) {
        material = {};
        return;
    }

    removeMaterialCacheEntry(material.id);

    const auto it = _materials.find(material.id);
    if (it != _materials.end()) {
        releaseMaterialShader(it->second);
        _materials.erase(it);
    }
    material = {};
}

void RenderResourceManager::setMaterialColor(MaterialHandle material, const char* propertyName,
                                             float r, float g, float b, float a)
{
    if (!material.isValid() || propertyName == nullptr) {
        return;
    }

    const auto it = _materials.find(material.id);
    if (it == _materials.end()) {
        return;
    }

    GpuMaterial& mat = it->second;
    const shader::BindingId binding = mat.shader.getUniformBinding(propertyName);
    const float value[4] = {r, g, b, a};

    // colorOverride is the canonical BaseColor fallback consumed by GBuffer
    // and the alpha-mask shadow caster. Other Float4 properties (emissive,
    // opacity, etc.) must retain independent slots; treating the last Float4
    // as BaseColor made parameter iteration order change the rendered model.
    if (std::strcmp(propertyName, "baseColor") == 0
        || std::strcmp(propertyName, "color") == 0) {
        mat.colorOverride = ayt::math::FVector4(r, g, b, a);
        mat.hasColorOverride = true;
        mat.colorBinding = binding != shader::InvalidBinding
            ? binding : mat.shader.getUniformBinding("baseColor");
        return;
    }

    // Specialized GBuffer/shadow/motion programs consume this semantic even
    // if an advanced Host's forward program does not declare the property.
    storeUniformSlot(mat, propertyName, binding, value, sizeof(value),
                     std::strcmp(propertyName, "uvTransform") == 0);
}

void RenderResourceManager::setMaterialFloat(MaterialHandle material, const char* uniformName,
                                             float value)
{
    if (!material.isValid() || uniformName == nullptr) {
        return;
    }

    const auto it = _materials.find(material.id);
    if (it == _materials.end()) {
        return;
    }

    GpuMaterial& mat = it->second;
    const shader::BindingId binding = mat.shader.getUniformBinding(uniformName);
    // bgfx represents float/vec2/vec3 uniforms as one 16-byte Vec4 slot.
    // Passing only four bytes makes bgfx read beyond the stored payload and
    // turns imported metallic/roughness values into nondeterministic data.
    const float padded[4] = {value, 0.0f, 0.0f, 0.0f};
    storeUniformSlot(mat, uniformName, binding, padded, sizeof(padded),
                     std::strcmp(uniformName, "normalStrength") == 0 ||
                         std::strcmp(uniformName, "roughnessBias") == 0);
}

void RenderResourceManager::setMaterialPbrSurfaceSettings(MaterialHandle material,
                                                          const PbrSurfaceSettings &settings)
{
    if (!_materials.contains(material.id))
        return;
    const auto value = sanitizePbrSurface(settings);
    setMaterialColor(material, "uvTransform", value.uvScaleX, value.uvScaleY, value.uvOffsetX,
                     value.uvOffsetY);
    setMaterialFloat(material, "normalStrength", value.normalStrength);
    setMaterialFloat(material, "roughnessBias", value.roughnessBias);
}
PbrSurfaceSettings RenderResourceManager::materialPbrSurfaceSettings(MaterialHandle material) const
{
    const auto found = _materials.find(material.id);
    return found == _materials.end() ? PbrSurfaceSettings{} : resolvePbrSurface(found->second);
}

void RenderResourceManager::setMaterialVec2(MaterialHandle material, const char *uniformName, float x,
                                            float y)
{
    if (!material.isValid() || uniformName == nullptr)
    {
        return;
    }

    const auto it = _materials.find(material.id);
    if (it == _materials.end()) {
        return;
    }

    const float values[4] = {x, y, 0.0f, 0.0f};
    GpuMaterial& mat = it->second;
    const shader::BindingId binding = mat.shader.getUniformBinding(uniformName);
    storeUniformSlot(mat, uniformName, binding, values, sizeof(values));
}

void RenderResourceManager::setMaterialVec3(MaterialHandle material, const char* uniformName,
                                            float x, float y, float z)
{
    if (!material.isValid() || uniformName == nullptr) {
        return;
    }

    const auto it = _materials.find(material.id);
    if (it == _materials.end()) {
        return;
    }

    const float values[3] = {x, y, z};
    GpuMaterial& mat = it->second;
    const shader::BindingId binding = mat.shader.getUniformBinding(uniformName);
    const float padded[4] = {values[0], values[1], values[2], 0.0f};
    storeUniformSlot(mat, uniformName, binding, padded, sizeof(padded));
}

void RenderResourceManager::setMaterialMatrix4(MaterialHandle material, const char* uniformName,
                                               const ayt::math::Float4x4& matrix)
{
    if (!material.isValid() || uniformName == nullptr) {
        return;
    }

    const auto it = _materials.find(material.id);
    if (it == _materials.end()) {
        return;
    }

    GpuMaterial& mat = it->second;
    const auto binding = mat.shader.getUniformBinding(uniformName);
    float columnMajor[16];
    toBgfxColumnMajor(matrix, columnMajor);
    // Keep author identity beside the payload, just like scalar/vector values.
    // Both Forward and Transparent upload these slots and hot reload rebinds
    // them by name; a second matrix must not overwrite the first one.
    storeUniformSlot(mat, uniformName, binding, columnMajor, sizeof(columnMajor));
}

void RenderResourceManager::setMaterialTexture(MaterialHandle material,
                                               const char* textureBindingName,
                                               TextureHandle texture)
{
    setMaterialTexture(material, textureBindingName, texture, shader::DefaultTextureSamplerFlags);
}

void RenderResourceManager::setMaterialTexture(MaterialHandle material,
                                               const char* textureBindingName,
                                               TextureHandle texture,
                                               uint32_t samplerFlags)
{
    if (!material.isValid() || textureBindingName == nullptr || !texture.isValid()) {
        return;
    }

    const auto matIt = _materials.find(material.id);
    const auto texIt = _textures.find(texture.id);
    if (matIt == _materials.end() || texIt == _textures.end()) {
        return;
    }

    GpuMaterial& mat = matIt->second;
    const shader::BindingId binding = mat.shader.getTextureBinding(textureBindingName);
    if (binding == shader::InvalidBinding) {
        std::fprintf(stderr,
                     "[RenderResourceManager] setMaterialTexture: no binding '%s'\n",
                     textureBindingName);
        return;
    }

    for (GpuMaterial::TextureSlot& slot : mat.textures) {
        if (slot.name == textureBindingName) {
            slot.binding = binding;
            slot.texture = texture;
            slot.samplerFlags = samplerFlags;
            return;
        }
    }

    GpuMaterial::TextureSlot slot;
    slot.name    = textureBindingName;
    slot.binding = binding;
    slot.texture = texture;
    slot.samplerFlags = samplerFlags;
    mat.textures.push_back(slot);
}

void RenderResourceManager::setMaterialSurfaceProperties(MaterialHandle material,
                                                         int alphaMode,
                                                         float alphaCutoff,
                                                         bool doubleSided)
{
    if (!material.isValid()) {
        return;
    }

    const auto it = _materials.find(material.id);
    if (it == _materials.end()) {
        return;
    }

    GpuMaterial& mat = it->second;
    mat.alphaCutout = alphaMode == 1;
    mat.blendMode = alphaMode == 2 ? BlendMode::Alpha : BlendMode::Opaque;
    mat.alphaCutoff = std::isfinite(alphaCutoff) ? std::clamp(alphaCutoff, 0.0f, 1.0f) : .5f;
    mat.doubleSided = doubleSided;

    // PBR/forward shaders use this value to orient thin-sheet normals toward
    // the viewer when culling is disabled. Store it as a regular per-draw
    // vec4 upload so every material program sees the same surface contract.
    GpuMaterial::UniformSlot* surfaceSlot = nullptr;
    for (GpuMaterial::UniformSlot& slot : mat.uniformSlots) {
        if (slot.name == "doubleSided") {
            surfaceSlot = &slot;
            break;
        }
    }
    if (surfaceSlot == nullptr) {
        mat.uniformSlots.push_back({});
        surfaceSlot = &mat.uniformSlots.back();
        surfaceSlot->name = "doubleSided";
    }
    const float value[4] = {doubleSided ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f};
    std::memcpy(surfaceSlot->data, value, sizeof(value));
    surfaceSlot->size = static_cast<uint16_t>(sizeof(value));
}

void RenderResourceManager::setMaterialPremultipliedAlpha(MaterialHandle material,
                                                          bool premultiplied)
{
    if (!material.isValid()) {
        return;
    }
    const auto it = _materials.find(material.id);
    if (it != _materials.end()) {
        it->second.premultipliedAlpha = premultiplied;
    }
}

bool RenderResourceManager::setMaterialBlendMode(MaterialHandle material,
                                                 BlendMode blendMode)
{
    if (!material.isValid()) {
        return false;
    }
    const auto it = _materials.find(material.id);
    if (it == _materials.end()) {
        return false;
    }
    // §P1 H2 (2026-08-24) — blend mode drives forward/transparent pass
    // routing at submit time. Callers that flip Opaque↔AlphaBlend must
    // re-add the DrawItem to RenderScene so the next frame's pass
    // selection sees the new value (no global re-routing pass exists).
    it->second.blendMode = blendMode;
    return true;
}

bool RenderResourceManager::setMaterialModel(MaterialHandle material,
                                             MaterialModel model)
{
    if (!material.isValid()
        || static_cast<uint8_t>(model)
            >= static_cast<uint8_t>(MaterialModel::Count)) {
        return false;
    }
    const auto it = _materials.find(material.id);
    if (it == _materials.end()) {
        return false;
    }
    it->second.materialModel = model;
    return true;
}

TextureUploadPlan RenderResourceManager::prepareTextureUploadForDevice(
    const ayt::resource::ITexture& texture, bool srgb) const
{
    // Accepted three-byte Vulkan views can still read corrupt lower mips.
    // Stage a four-byte layout with opaque alpha on that backend.
    const bool expandLinearRgb = _adapter.capsRendererType() == bgfx::RendererType::Vulkan;
    return prepareTextureUpload(texture, srgb, expandLinearRgb);
}

TextureHandle RenderResourceManager::createTextureFromPlan(const TextureUploadPlan& plan,
                                                            const std::string& cacheKey)
{
    if (!_adapter.isInitialized() || !plan.isValid()
        || plan.bytes.size() > TextureUploadPlan::byteLimit
        || static_cast<uint32_t>(plan.format)>=static_cast<uint32_t>(bgfx::TextureFormat::Count)
        || plan.format==bgfx::TextureFormat::Unknown || plan.format==bgfx::TextureFormat::UnknownDepth) return {};
    if (!cacheKey.empty()) {
        const auto cached = _textureCacheByKey.find(cacheKey);
        if (cached != _textureCacheByKey.end()) return TextureHandle{cached->second};
    }
    GpuTexture gpu;
    gpu.width = plan.width; gpu.height = plan.height;
    gpu.srgb = (plan.flags & BGFX_TEXTURE_SRGB) != 0;
    gpu.mipCount = plan.mipCount; gpu.sourceMipCount = plan.sourceMipCount;
    gpu.uploadBytes = static_cast<uint32_t>(plan.bytes.size());
    gpu.samplerFlags = plan.flags & BGFX_SAMPLER_BITS_MASK;
    gpu.partialChainFallback = plan.partialChainFallback;
    gpu.samplerFallback = plan.samplerFallback;
    const bool sourceKnown=plan.sourceMipCount&&!plan.sourceFormatName.empty()&&plan.sourcePayloadBytes;
    uint8_t actualLevels=1;
    if(plan.mipCount>1)for(uint32_t extent=std::max(plan.width,plan.height);extent>1;extent/=2)++actualLevels;
    describeTextureCreation(gpu,plan.format,actualLevels,static_cast<uint32_t>(plan.bytes.size()),sourceKnown);
    if(sourceKnown){gpu.sourceFormatName=plan.sourceFormatName;gpu.sourcePayloadBytes=plan.sourcePayloadBytes;}
    gpu.sourceMipCount=plan.sourceMipCount;
    gpu.handle = _adapter.createTexture2DFromData(plan.width, plan.height, plan.format,
        plan.bytes.data(), gpu.uploadBytes, plan.flags, plan.mipCount > 1);
    if (!bgfx::isValid(gpu.handle)) return {};
    const uint64_t id = _nextTextureId++;
    _textures.emplace(id, std::move(gpu));
    if (!cacheKey.empty()) _textureCacheByKey.emplace(cacheKey, id);
    if (!plan.diagnostic.empty())
        std::fprintf(stderr, "[TextureSampling] %s: %s\n", cacheKey.c_str(), plan.diagnostic.c_str());
    return TextureHandle{id};
}

TextureHandle RenderResourceManager::createTextureFromRgba8(uint32_t width, uint32_t height,
                                                            const uint8_t* pixels,
                                                            const std::string& cacheKey)
{
    return createTextureFromRgba8(width, height, pixels, cacheKey, false);
}

TextureHandle RenderResourceManager::createTextureFromRgba8(uint32_t width, uint32_t height,
                                                            const uint8_t* pixels,
                                                            const std::string& cacheKey,
                                                            bool srgb)
{
    TextureHandle out;
    if (!_adapter.isInitialized() || width == 0 || height == 0 || pixels == nullptr
        || width > UINT16_MAX || height > UINT16_MAX || uint64_t(width)*height*4u > TextureUploadPlan::byteLimit) {
        return out;
    }

    if (!cacheKey.empty()) {
        const auto cached = _textureCacheByKey.find(cacheKey);
        if (cached != _textureCacheByKey.end()) {
            out.id = cached->second;
            return out;
        }
    }

    GpuTexture gpuTex;
    gpuTex.width  = static_cast<uint16_t>(width);
    gpuTex.height = static_cast<uint16_t>(height);
    gpuTex.srgb = srgb;
    const uint64_t flags = srgb ? BGFX_TEXTURE_SRGB : BGFX_TEXTURE_NONE;
    gpuTex.handle = _adapter.createTexture2D(gpuTex.width, gpuTex.height, pixels, flags);
    if (!bgfx::isValid(gpuTex.handle)) {
        return out;
    }

    describeTextureCreation(gpuTex,bgfx::TextureFormat::RGBA8,1,
        static_cast<uint32_t>(uint64_t(width)*height*4u),true);

    const uint64_t id = _nextTextureId++;
    _textures.emplace(id, gpuTex);
    if (!cacheKey.empty()) {
        _textureCacheByKey.emplace(cacheKey, id);
    }
    out.id = id;
    return out;
}

TextureHandle RenderResourceManager::createDynamicTextureRgba8(uint32_t width,
                                                               uint32_t height)
{
    TextureHandle out;
    if (!_adapter.isInitialized() || width == 0 || height == 0 || width > UINT16_MAX || height > UINT16_MAX
        || uint64_t(width)*height*4u > TextureUploadPlan::byteLimit) {
        return out;
    }

    GpuTexture gpuTex;
    gpuTex.width  = static_cast<uint16_t>(width);
    gpuTex.height = static_cast<uint16_t>(height);
    gpuTex.dynamic = true;
    gpuTex.handle = _adapter.createDynamicTexture2D(gpuTex.width, gpuTex.height);
    if (!bgfx::isValid(gpuTex.handle)) {
        return out;
    }

    describeTextureCreation(gpuTex,bgfx::TextureFormat::RGBA8,1,0,false);

    const uint64_t id = _nextTextureId++;
    _textures.emplace(id, gpuTex);
    out.id = id;
    return out;
}

TextureHandle RenderResourceManager::registerBorrowedTexture(bgfx::TextureHandle texture,
    uint16_t width, uint16_t height) {
    if (!_adapter.isInitialized() || !bgfx::isValid(texture) || !width || !height) return {};
    GpuTexture entry;
    entry.handle = texture; entry.width = width; entry.height = height; entry.borrowed = true;
    const auto id = _nextTextureId++;
    _textures.emplace(id,std::move(entry));
    return TextureHandle{id};
}

bool RenderResourceManager::updateTextureFromRgba8(TextureHandle texture,
                                                   const uint8_t* pixels)
{
    if (!_adapter.isInitialized() || texture.id == 0 || pixels == nullptr) {
        return false;
    }
    const auto it = _textures.find(texture.id);
    if (it == _textures.end()) {
        return false;
    }
    GpuTexture& gpuTex = it->second;
    if (!gpuTex.dynamic || !bgfx::isValid(gpuTex.handle)
        || gpuTex.width == 0 || gpuTex.height == 0) {
        return false;
    }
    _adapter.updateTexture2D(gpuTex.handle, gpuTex.width, gpuTex.height, pixels);
    return true;
}

TextureHandle RenderResourceManager::createCubeTextureFromRgba8(uint32_t size,
                                                                const uint8_t* rgba8Faces,
                                                                const std::string& cacheKey)
{
    TextureHandle out;
    if (!_adapter.supportsTextureCube(size,bgfx::TextureFormat::RGBA8)
        || rgba8Faces == nullptr || uint64_t(size)*size*4u*6u > TextureUploadPlan::byteLimit) {
        return out;
    }

    if (!cacheKey.empty()) {
        const auto cached = _textureCacheByKey.find(cacheKey);
        if (cached != _textureCacheByKey.end()) {
            out.id = cached->second;
            return out;
        }
    }

    GpuTexture gpuTex;
    gpuTex.width  = static_cast<uint16_t>(size);
    gpuTex.height = static_cast<uint16_t>(size);
    gpuTex.cube = true;
    gpuTex.handle = _adapter.createTextureCube(gpuTex.width, rgba8Faces);
    if (!bgfx::isValid(gpuTex.handle)) {
        return out;
    }

    gpuTex.uploadBytes=static_cast<uint32_t>(uint64_t(size)*size*4u*6u);
    describeTextureCreation(gpuTex,bgfx::TextureFormat::RGBA8,1,gpuTex.uploadBytes,true);
    const bgfx::TextureHandle createdHandle=gpuTex.handle;
    const uint64_t id = _nextTextureId++;
    try {
        // Device admission precedes the retained CPU copy. Move that copy
        // into the table instead of briefly retaining two full six-face arrays.
        gpuTex.cpuRgba8.assign(rgba8Faces,rgba8Faces+gpuTex.uploadBytes);
        _textures.emplace(id,std::move(gpuTex));
        if (!cacheKey.empty()) _textureCacheByKey.emplace(cacheKey,id);
    } catch (...) {
        _textures.erase(id);
        _adapter.destroy(createdHandle);
        throw;
    }
    out.id = id;
    return out;
}

TextureHandle RenderResourceManager::createTextureFromData(uint32_t width, uint32_t height,
                                                           uint32_t bgfxTextureFormat,
                                                           const void* data, uint32_t size,
                                                           const std::string& cacheKey)
{
    return createTextureFromData(width, height, bgfxTextureFormat, data, size,
                                 cacheKey, false);
}

TextureHandle RenderResourceManager::createTextureFromData(uint32_t width, uint32_t height,
                                                           uint32_t bgfxTextureFormat,
                                                           const void* data, uint32_t size,
                                                           const std::string& cacheKey,
                                                           bool srgb)
{
    TextureHandle out;
    if (!_adapter.isInitialized() || width == 0 || height == 0 || data == nullptr || size == 0
        || width > UINT16_MAX || height > UINT16_MAX || size > TextureUploadPlan::byteLimit
        || bgfxTextureFormat >= static_cast<uint32_t>(bgfx::TextureFormat::Count)) {
        return out;
    }

    if (!cacheKey.empty()) {
        const auto cached = _textureCacheByKey.find(cacheKey);
        if (cached != _textureCacheByKey.end()) {
            out.id = cached->second;
            return out;
        }
    }

    GpuTexture gpuTex;
    gpuTex.width  = static_cast<uint16_t>(width);
    gpuTex.height = static_cast<uint16_t>(height);
    gpuTex.srgb = srgb;
    const uint64_t flags = srgb ? BGFX_TEXTURE_SRGB : BGFX_TEXTURE_NONE;
    gpuTex.handle = _adapter.createTexture2DFromData(
        gpuTex.width, gpuTex.height,
        static_cast<bgfx::TextureFormat::Enum>(bgfxTextureFormat),
        data, size, flags);
    if (!bgfx::isValid(gpuTex.handle)) {
        return out;
    }

    describeTextureCreation(gpuTex,static_cast<bgfx::TextureFormat::Enum>(bgfxTextureFormat),1,size,true);

    const uint64_t id = _nextTextureId++;
    _textures.emplace(id, gpuTex);
    if (!cacheKey.empty()) {
        _textureCacheByKey.emplace(cacheKey, id);
    }
    out.id = id;
    return out;
}

TextureHandle RenderResourceManager::createTextureFromFile(const std::string& path,
                                                           const std::string& cacheKey)
{
    return createTextureFromFile(path, cacheKey, false);
}

TextureHandle RenderResourceManager::createTextureFromFile(const std::string& path,
                                                           const std::string& cacheKey,
                                                           bool srgb)
{
    const std::string key = !cacheKey.empty() ? cacheKey : normalizeAssetPathKey(path);
    if (!key.empty()) {
        const auto cached = _textureCacheByKey.find(key);
        if (cached != _textureCacheByKey.end()) {
            TextureHandle out;
            out.id = cached->second;
            return out;
        }
    }

    const DecodedImage image = decodeImageFile(path);
    if (!image.isValid()) {
        return {};
    }

    return createTextureFromRgba8(image.width, image.height, image.rgba8.data(), key, srgb);
}

TextureHandle RenderResourceManager::loadTexture(const std::string& path)
{
    return loadTexture(path, false);
}

TextureHandle RenderResourceManager::loadTexture(const std::string& path, bool srgb)
{
    if (path.empty()) {
        return {};
    }

    const std::string resolvedPath =
        ayt::resource::resolveAssetPath({}, path);
    const std::string key = textureSamplingCacheKey(resolvedPath, srgb);
    if (!key.empty()) {
        const auto cached = _textureCacheByKey.find(key);
        if (cached != _textureCacheByKey.end()) {
            TextureHandle out;
            out.id = cached->second;
            return out;
        }
    }

    // P0: L2 load must go through ResourceManager (cache/deps/pak/hot-reload).
    // Fall back to raw image decode when the path is not a typed .ay* asset.
    const std::shared_ptr<ayt::resource::ITexture> texture =
        ayt::resource::ResourceManager::instance().load<ayt::resource::ITexture>(
            resolvedPath);
    if (!texture) {
        return createTextureFromFile(resolvedPath, key, srgb);
    }

    return uploadTextureFromResource(*this, *texture, key, srgb);
}

void RenderResourceManager::destroyTexture(TextureHandle& texture)
{
    if (!texture.isValid()) {
        texture = {};
        return;
    }

    removeTextureCacheEntry(texture.id);

    const auto it = _textures.find(texture.id);
    if (it != _textures.end()) {
        if (!it->second.borrowed) _adapter.destroy(it->second.handle);
        _textures.erase(it);
    }
    texture = {};
}

// Phase 1 SC-01: path-keyed lookup helpers. Use the same
// `normalizeAssetPathKey` helper as the internal loaders so
// `\` → `/` normalization matches what was cached.
MeshHandle RenderResourceManager::getMeshHandleByPath(const std::string& path) const
{
    if (path.empty()) return {};
    const auto it = _meshCacheByKey.find(normalizeAssetPathKey(
        ayt::resource::resolveAssetPath({}, path)));
    if (it == _meshCacheByKey.end()) return {};
    return MeshHandle{ it->second };
}

MaterialHandle RenderResourceManager::getMaterialHandleByPath(const std::string& path) const
{
    if (path.empty()) return {};
    const auto it = _materialCacheByKey.find(normalizeAssetPathKey(
        ayt::resource::resolveAssetPath({}, path)));
    if (it == _materialCacheByKey.end()) return {};
    return MaterialHandle{ it->second };
}

} // namespace ayt::render::detail
