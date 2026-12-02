#include "detail/RenderAssetBridge.h"
#include "detail/MeshSubmissionInfoBuilder.h"

#include "detail/RenderResourceManager.h"
#include "detail/VertexLayoutBridge.h"
#include "detail/TextureUploadPlan.h"

#include "AYResource/AssetPath.h"
#include "AYResource/MeshMorphContract.h"
#include "AYResource/MaterialTextureContract.h"
#include "AYRenderer/PbrShaderSources.h"
#include "AYRenderer/ShadowShaderSources.h"
#include "AYResource/assetsImpl/Material.h"
#include <AYIO/Env.h>
#include <AYIO/File.h>
#include <AYIO/Path.h>

#include <bgfx/bgfx.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace ayt::render::detail
{

namespace
{

using ayt::resource::MaterialParamType;
using ayt::resource::MeshAttribute;
using ayt::resource::TextureFormat;

bool addMeshFloatAttribute(VertexLayoutDesc& layout,
                           const ayt::resource::IMesh& mesh,
                           MeshAttribute meshAttr,
                           VertexAttribute renderAttr,
                           uint8_t componentCount)
{
    if (!mesh.hasAttribute(meshAttr)) {
        return true;
    }

    VertexElement element{};
    element.attribute       = renderAttr;
    element.componentCount  = componentCount;
    element.componentType   = VertexComponentType::Float;
    element.normalized      = false;
    return layout.add(element);
}

uint32_t materialSamplerFlags(const ayt::resource::IMaterial& material,
                              std::string_view textureBinding)
{
    const std::string name = "__ayTexture." + std::string(textureBinding) + ".sampler";
    if (!material.hasParameter(name.c_str())
        || material.getParameterType(name.c_str()) != MaterialParamType::Float4)
        return shader::DefaultTextureSamplerFlags;

    float sampler[4]{};
    material.getFloat4(name.c_str(), sampler);
    const float u = sampler[0], v = sampler[1], min = sampler[2], mag = sampler[3];
    const auto validWrap = [](float mode) { return mode == 10497 || mode == 33071 || mode == 33648; };
    if (!validWrap(u) || !validWrap(v)) return shader::DefaultTextureSamplerFlags;
    uint32_t flags = 0;
    if (u == 33071) flags |= BGFX_SAMPLER_U_CLAMP;
    if (u == 33648) flags |= BGFX_SAMPLER_U_MIRROR;
    if (v == 33071) flags |= BGFX_SAMPLER_V_CLAMP;
    if (v == 33648) flags |= BGFX_SAMPLER_V_MIRROR;
    if (min == 9728 || min == 9984 || min == 9986) flags |= BGFX_SAMPLER_MIN_POINT;
    if (mag == 9728) flags |= BGFX_SAMPLER_MAG_POINT;
    if (min == 9984 || min == 9985) flags |= BGFX_SAMPLER_MIP_POINT;
    return flags;
}

void applyMaterialParameter(RenderResourceManager& mgr,
                            const ayt::resource::IMaterial& material,
                            const std::string& materialPath,
                            MaterialHandle handle,
                            const char* name,
                            MaterialParamType type)
{
    switch (type) {
    case MaterialParamType::Float4: {
        const ayt::math::FVector4 value = material.getVector4(name);
        mgr.setMaterialColor(handle, name, value.x, value.y, value.z, value.w);
        break;
    }
    case MaterialParamType::Float: {
        mgr.setMaterialFloat(handle, name, material.getFloat(name));
        break;
    }
    case MaterialParamType::Int: {
        // Phoskia reads the first word of the Vec4 slot with floatBitsToInt.
        mgr.setMaterialFloat(handle, name, std::bit_cast<float>(int32_t(material.getInt(name))));
        break;
    }
    case MaterialParamType::Bool: {
        // The corresponding unsigned word is compared to zero in the shader.
        mgr.setMaterialFloat(handle, name, std::bit_cast<float>(uint32_t(material.getBool(name) != 0)));
        break;
    }
    case MaterialParamType::Float2: {
        float values[2];
        material.getFloat2(name, values);
        mgr.setMaterialVec2(handle, name, values[0], values[1]);
        break;
    }
    case MaterialParamType::Float3: {
        const ayt::math::FVector3 value = material.getVector3(name);
        mgr.setMaterialVec3(handle, name, value.x, value.y, value.z);
        break;
    }
    case MaterialParamType::Float4x4: {
        const float* matrix = material.getMatrix(name);
        if (matrix != nullptr) {
            ayt::math::Float4x4 value;
            std::memcpy(value.ptr(), matrix, sizeof(float) * 16);
            mgr.setMaterialMatrix4(handle, name, value);
        }
        break;
    }
    case MaterialParamType::Texture2D:
    case MaterialParamType::Texture3D:
    case MaterialParamType::TextureCube: {
        const char* textureRef = material.getTexture(name);
        if (textureRef == nullptr || textureRef[0] == '\0') {
            break;
        }
        const std::string texturePath =
            ayt::resource::resolveAssetPath(materialPath, textureRef);
        const bool srgb = ayt::resource::materialTextureUsesSrgb(name);
        const TextureHandle texture = mgr.loadTexture(texturePath, srgb);
        if (texture.isValid()) {
            mgr.setMaterialTexture(handle, name, texture, materialSamplerFlags(material, name));
            static uint32_t s_textureContractLogCount = 0;
            if (s_textureContractLogCount++ < 128) {
                std::fprintf(stderr,
                             "[TextureContract] param='%s' colorSpace=%s "
                             "textureId=%llu path='%s'\n",
                             name, srgb ? "sRGB" : "Linear",
                             static_cast<unsigned long long>(texture.id),
                             texturePath.c_str());
            }
        } else {
            std::fprintf(stderr,
                         "[RenderAssetBridge] loadTexture failed (param='%s' path='%s' mat='%s')\n",
                         name, texturePath.c_str(), materialPath.c_str());
        }
        break;
    }
    default:
        break;
    }
}

// Bare shader filenames resolve base-relative by convention, but the
// editor ships .phoskia sources under the asset root (not beside each
// .aymat in materials/). Try the base-relative hit first, then the
// root; returns the first path that exists, else the base-relative one
// (caller logs the miss).
std::string resolveShaderPath(const std::string& materialPath,
                              const std::string& shaderRef)
{
    const std::string baseHit =
        ayt::resource::resolveAssetPath(materialPath, shaderRef);
    if (ayt::io::File::exists(baseHit)) {
        return baseHit;
    }
    if (ayt::io::path::isAbsolute(shaderRef)) return baseHit;
    for (const auto& root : ayt::resource::assetRoots()) {
        if (root.empty()) continue;
        const std::string rootHit = ayt::io::path::join(root, shaderRef);
        if (ayt::io::File::exists(rootHit)) {
            return rootHit;
        }

        // Older cooked materials used "shaders/pbr.phoskia" while the
        // editor's runtime asset root is intentionally flat. Preserve those
        // caches by trying the basename before declaring the shader missing.
        const std::size_t slash = shaderRef.find_last_of("/\\");
        if (slash != std::string::npos && slash + 1u < shaderRef.size()) {
            const std::string flatHit =
                ayt::io::path::join(root, shaderRef.substr(slash + 1u));
            if (ayt::io::File::exists(flatHit)) {
                return flatHit;
            }
        }
    }
    return baseHit;
}

MaterialModel inferMaterialModel(const ayt::resource::IMaterial& material,
                                 const std::string& shaderRef)
{
    if (material.hasParameter("__ayMaterialModel")) {
        const int persisted = material.getInt("__ayMaterialModel");
        if (persisted >= 0
            && persisted < static_cast<int>(MaterialModel::Count)) {
            return static_cast<MaterialModel>(persisted);
        }
    }

    std::string lower = shaderRef;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char ch) {
                       return static_cast<char>(std::tolower(ch));
                   });
    return lower.find("unlit") != std::string::npos
        ? MaterialModel::Unlit
        : MaterialModel::StandardLit;
}

} // namespace

std::string normalizeAssetPathKey(const std::string& path)
{
    std::string key = path;
    for (char& ch : key) {
        if (ch == '\\') {
            ch = '/';
        }
    }
    return key;
}

bool buildBgfxVertexLayoutFromMesh(const ayt::resource::IMesh& mesh,
                                   VertexLayoutDesc& desc,
                                   bgfx::VertexLayout& bgfxLayout)
{
    if (!vertexLayoutFromMesh(mesh, desc)) {
        return false;
    }
    return buildBgfxVertexLayout(desc, bgfxLayout);
}

bool vertexLayoutFromMesh(const ayt::resource::IMesh& mesh, VertexLayoutDesc& out)
{
    out = VertexLayoutDesc{};

    if (!mesh.hasAttribute(MeshAttribute::Position)) {
        return false;
    }

    // Phase 0 fast-path: when SkinWeight is present we must NOT use the posNormalUv
    // preset (it's a 3-element layout with no room for skin channels). Fall through
    // to the per-attribute path which can append skin channels.
    const bool hasSkin = mesh.hasAttribute(MeshAttribute::SkinWeight);

    const bool isPosNormalUv = !hasSkin
        && mesh.hasAttribute(MeshAttribute::Normal)
        && mesh.hasAttribute(MeshAttribute::UV)
        && !mesh.hasAttribute(MeshAttribute::Tangent)
        && !mesh.hasAttribute(MeshAttribute::Color);
    if (isPosNormalUv) {
        out = VertexLayoutDesc::position3Normal3TexCoord2();
        return out.isValid();
    }

    if (!addMeshFloatAttribute(out, mesh, MeshAttribute::Position, VertexAttribute::Position, 3)) {
        return false;
    }
    if (!addMeshFloatAttribute(out, mesh, MeshAttribute::Normal, VertexAttribute::Normal, 3)) {
        return false;
    }
    if (!addMeshFloatAttribute(out, mesh, MeshAttribute::UV, VertexAttribute::TexCoord0, 2)) {
        return false;
    }
    if (!addMeshFloatAttribute(out, mesh, MeshAttribute::Tangent, VertexAttribute::Tangent, 4)) {
        return false;
    }
    if (!addMeshFloatAttribute(out, mesh, MeshAttribute::Color, VertexAttribute::Color0, 4)) {
        return false;
    }

    // Phoskia's BLENDINDICES signature is float4. D3D11 does not numerically
    // convert a UINT input element for that signature, so expand cooked
    // indices to their exact float values before uploading them.
    if (hasSkin) {
        if (!out.add({VertexAttribute::BoneIndices, 4, VertexComponentType::Float, false})
            || !out.add({VertexAttribute::BoneWeights, 4, VertexComponentType::Float, false})) {
            return false;
        }
    }

    return out.isValid();
}

bool meshNeedsVertexRepack(const ayt::resource::IMesh& mesh,
                           const bgfx::VertexLayout& bgfxLayout)
{
    if (bgfxLayout.getStride() != mesh.getVertexStride()) {
        return true;
    }

    struct ChannelMap {
        MeshAttribute      meshAttr;
        bgfx::Attrib::Enum bgfxAttr;
    };

    static const ChannelMap kChannels[] = {
        {MeshAttribute::Position, bgfx::Attrib::Position},
        {MeshAttribute::Normal,   bgfx::Attrib::Normal},
        {MeshAttribute::UV,       bgfx::Attrib::TexCoord0},
        {MeshAttribute::Tangent,  bgfx::Attrib::Tangent},
        {MeshAttribute::Color,    bgfx::Attrib::Color0},
    };

    for (const ChannelMap& channel : kChannels) {
        if (!mesh.hasAttribute(channel.meshAttr)) {
            continue;
        }
        if (!bgfxLayout.has(channel.bgfxAttr)) {
            return true;
        }
        const uint16_t dstOffset = bgfxLayout.getOffset(channel.bgfxAttr);
        const uint8_t srcOffset  = mesh.getAttributeInfo(channel.meshAttr).offset;
        if (dstOffset != srcOffset) {
            return true;
        }
    }

    return false;
}

bool repackMeshVertices(const ayt::resource::IMesh& mesh,
                        const bgfx::VertexLayout& bgfxLayout,
                        std::vector<uint8_t>& out)
{
    const uint32_t srcStride    = mesh.getVertexStride();
    const uint32_t dstStride    = bgfxLayout.getStride();
    const uint32_t vertexCount  = mesh.getVertexCount();
    const uint8_t* srcBase      = mesh.getVertexData();

    if (srcStride == 0 || dstStride == 0 || vertexCount == 0 || srcBase == nullptr) {
        return false;
    }

    out.resize(static_cast<size_t>(dstStride) * vertexCount);
    std::memset(out.data(), 0, out.size());

    struct ChannelMap {
        MeshAttribute         meshAttr;
        bgfx::Attrib::Enum    bgfxAttr;
        uint8_t               floatCount;
    };

    // SkinWeight lives in a separate CPU stream and maps to two float4 inputs.
    static const ChannelMap kChannels[] = {
        {MeshAttribute::Position,   bgfx::Attrib::Position,   3},
        {MeshAttribute::Normal,     bgfx::Attrib::Normal,     3},
        {MeshAttribute::UV,         bgfx::Attrib::TexCoord0,  2},
        {MeshAttribute::Tangent,    bgfx::Attrib::Tangent,    4},
        {MeshAttribute::Color,      bgfx::Attrib::Color0,     4},
        {MeshAttribute::SkinWeight, bgfx::Attrib::Indices,    4},
        {MeshAttribute::SkinWeight, bgfx::Attrib::Weight,     4},
    };

    // Get the IMesh-side skin weight table once; null if mesh has no skin weights.
    const ayt::resource::VertexSkinWeight* skinWeights = mesh.getSkinWeights();

    for (uint32_t vertexIndex = 0; vertexIndex < vertexCount; ++vertexIndex) {
        const uint8_t* srcVertex = srcBase + static_cast<size_t>(vertexIndex) * srcStride;

        for (const ChannelMap& channel : kChannels) {
            if (!mesh.hasAttribute(channel.meshAttr) || !bgfxLayout.has(channel.bgfxAttr)) {
                continue;
            }

            // SkinWeight channel: read from getSkinWeights() (separate buffer) not
            // from the interleaved vertex stream.
            if (channel.meshAttr == MeshAttribute::SkinWeight) {
                if (skinWeights == nullptr) {
                    continue;
                }
                if (channel.bgfxAttr == bgfx::Attrib::Indices) {
                    const uint8_t* src = skinWeights[vertexIndex].boneIndex;
                    float values[4] = {
                        static_cast<float>(src[0]),
                        static_cast<float>(src[1]),
                        static_cast<float>(src[2]),
                        static_cast<float>(src[3])
                    };
                    bgfx::vertexPack(values, false, channel.bgfxAttr, bgfxLayout,
                                     out.data(), vertexIndex);
                } else {
                    // Weight (in this bgfx fork): 4 x f32 direct memcpy.
                    float values[4] = {
                        skinWeights[vertexIndex].boneWeight[0],
                        skinWeights[vertexIndex].boneWeight[1],
                        skinWeights[vertexIndex].boneWeight[2],
                        skinWeights[vertexIndex].boneWeight[3]
                    };
                    bgfx::vertexPack(values, false, channel.bgfxAttr, bgfxLayout,
                                     out.data(), vertexIndex);
                }
                continue;
            }

            const uint8_t srcOffset = mesh.getAttributeInfo(channel.meshAttr).offset;
            float values[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            std::memcpy(values,
                        srcVertex + srcOffset,
                        static_cast<size_t>(channel.floatCount) * sizeof(float));
            bgfx::vertexPack(values,
                             false,
                             channel.bgfxAttr,
                             bgfxLayout,
                             out.data(),
                             vertexIndex);
        }
    }

    return true;
}

MeshHandle uploadMeshFromResource(RenderResourceManager& mgr,
                                  const ayt::resource::IMesh& mesh)
{
    // RD diagnostic: opt-in per-call counter + wall-clock timing
    // when AY_RENDERER_UPLOAD_TIMING is set. Counts how many times
    // uploadMeshFromResource is called per editor frame; if it is
    // called >1x/frame on a stable scene, something is forcing the
    // scene-bridge to re-decode or re-upload every tick.
    //
    // §P1 M5/M7 (2026-08-24) — previous version declared
    // s_uploadLastReport and s_frameMarker but never wrote to them.
    // Now s_frameMarker tracks the per-frame count and s_uploadLastReport
    // records the last value where a per-frame summary was emitted; a
    // stable scene logs "uploads=1/frame" while a runaway re-upload
    // loop logs the actual count to stderr. Threshold (16/frame) is
    // a single material re-cook; anything above this should not be
    // happening on a stable scene.
    static std::atomic<uint64_t> s_uploadCount{0};
    static std::atomic<uint64_t> s_uploadLastReport{0};
    static std::atomic<uint64_t> s_frameMarker{0};
    using namespace std::chrono;
    const bool timingEnabled = ayt::io::env::get("AY_RENDERER_UPLOAD_TIMING").has_value();
    const auto t0 = timingEnabled
                        ? high_resolution_clock::now() : high_resolution_clock::time_point{};
    s_uploadCount.fetch_add(1, std::memory_order_relaxed);
    const uint64_t callIdx = s_uploadCount.load(std::memory_order_relaxed);

    MeshSubmissionInfo submission;
    std::string submissionError;
    if(!buildMeshSubmissionInfo(mesh,submission,&submissionError)) {
        std::fprintf(stderr,"[RenderAssetBridge] mesh submission rejected '%s': %s\n",
            mesh.getPath().c_str(),submissionError.c_str());
        return {};
    }
    auto submissionInfo=std::make_shared<const MeshSubmissionInfo>(std::move(submission));

    VertexLayoutDesc layout;
    bgfx::VertexLayout bgfxLayout;
    if (!buildBgfxVertexLayoutFromMesh(mesh, layout, bgfxLayout)) {
        std::fprintf(stderr,
                     "[RenderAssetBridge] buildBgfxVertexLayoutFromMesh failed (mask=0x%02X stride=%u)\n",
                     mesh.getAttributeMask(), mesh.getVertexStride());
        return {};
    }

    if (mesh.getVertexCount() == 0 || mesh.getIndexCount() == 0
        || mesh.getVertexData() == nullptr || mesh.getIndexData() == nullptr) {
        std::fprintf(stderr, "[RenderAssetBridge] mesh data missing (v=%u i=%u)\n",
                     mesh.getVertexCount(), mesh.getIndexCount());
        return {};
    }

    const uint16_t meshPosOffset = mesh.hasAttribute(MeshAttribute::Position)
        ? mesh.getAttributeInfo(MeshAttribute::Position).offset : 0u;
    const uint16_t meshNrmOffset = mesh.hasAttribute(MeshAttribute::Normal)
        ? mesh.getAttributeInfo(MeshAttribute::Normal).offset : 0u;
    const uint16_t meshUvOffset = mesh.hasAttribute(MeshAttribute::UV)
        ? mesh.getAttributeInfo(MeshAttribute::UV).offset : 0u;
    const uint16_t bgfxPosOffset = bgfxLayout.getOffset(bgfx::Attrib::Position);
    const uint16_t bgfxNrmOffset = bgfxLayout.getOffset(bgfx::Attrib::Normal);
    const uint16_t bgfxUvOffset  = bgfxLayout.getOffset(bgfx::Attrib::TexCoord0);
    const uint16_t bgfxBiOffset  = bgfxLayout.has(bgfx::Attrib::Indices)
        ? bgfxLayout.getOffset(bgfx::Attrib::Indices) : 0u;
    const uint16_t bgfxBwOffset  = bgfxLayout.has(bgfx::Attrib::Weight)
        ? bgfxLayout.getOffset(bgfx::Attrib::Weight) : 0u;

    // Phase 0 RD-02: skin flag is the IMesh contract, not the layout. Pass it down
    // so RenderResourceManager records it on the resulting GpuMesh.
    const bool meshHasSkin = mesh.hasAttribute(MeshAttribute::SkinWeight)
        && mesh.hasSkinWeights()
        && mesh.getSkinWeights() != nullptr;

    std::fprintf(stderr,
                 "[RenderAssetBridge] mesh upload layout meshStride=%u bgfxStride=%u "
                 "pos=%u/%u nrm=%u/%u uv=%u/%u bi=%u bw=%u skin=%d\n",
                 mesh.getVertexStride(), bgfxLayout.getStride(),
                 meshPosOffset, bgfxPosOffset, meshNrmOffset, bgfxNrmOffset,
                 meshUvOffset, bgfxUvOffset, bgfxBiOffset, bgfxBwOffset,
                 meshHasSkin ? 1 : 0);

    // Runtime morph contract (from IMesh extension MORP). Keep the complete
    // sparse payload alive with the GPU mesh; animation and deformation code
    // must not have to reopen or reparse the asset.
    std::shared_ptr<ayt::resource::MeshMorphContract> morphContract =
        std::make_shared<ayt::resource::MeshMorphContract>();
    ayt::resource::MeshMorphContractSummary morphSummary;
    std::string morphErr;
    if (!ayt::resource::readMeshMorphContract(mesh, *morphContract, &morphErr)
        || !ayt::resource::buildMeshMorphContractSummary(*morphContract, morphSummary)) {
        if (!morphErr.empty()) {
            std::fprintf(stderr,
                         "[RenderAssetBridge] MORP parse failed for mesh '%s': %s\n",
                         mesh.getPath().c_str(),
                         morphErr.c_str());
        }
        morphContract.reset();
        morphSummary = {};
    } else if (morphContract->targets.empty()) {
        morphContract.reset();
    }

    RenderResourceManager::MeshMorphContractDesc morphDesc;
    morphDesc.hasMorphTargets = morphSummary.hasMorphTargets;
    morphDesc.targetCount = morphSummary.targetCount;
    morphDesc.deltaCount = morphSummary.totalDeltaCount;
    morphDesc.payloadChannels = morphSummary.payloadChannels;
    morphDesc.contract = std::move(morphContract);

    static std::atomic<uint32_t> s_morphContractLogCount{0};
    if (morphDesc.hasMorphTargets && s_morphContractLogCount.fetch_add(1, std::memory_order_relaxed) < 16u) {
        std::fprintf(stderr,
                     "[RenderAssetBridge] MORP mesh='%s' targets=%u deltas=%u payload=0x%02X vertices=%u\n",
                     mesh.getPath().c_str(),
                     morphDesc.targetCount,
                     morphDesc.deltaCount,
                     static_cast<unsigned int>(morphDesc.payloadChannels),
                     mesh.getVertexCount());
    }

    std::vector<uint8_t> repacked;
    if (!repackMeshVertices(mesh, bgfxLayout, repacked)) {
        std::fprintf(stderr,
                     "[RenderAssetBridge] repack failed (src=%u dst=%u verts=%u)\n",
                     mesh.getVertexStride(), bgfxLayout.getStride(), mesh.getVertexCount());
        return {};
    }

    const void* vertexData = repacked.data();
    const uint32_t vertexStride = bgfxLayout.getStride();

    const MeshHandle handle = mgr.createMeshFromResourceData(vertexData,
                                          mesh.getVertexCount(),
                                          vertexStride,
                                          layout,
                                          mesh.getIndexData(),
                                          mesh.getIndexCount(),
                                          meshHasSkin,
                                          morphDesc,std::move(submissionInfo));

    // Diag closure: print once per ~256 calls so a runaway
    // upload is loud but a stable scene is silent.
    if (timingEnabled) {
        const auto t1 = high_resolution_clock::now();
        const double ms = duration<double, std::milli>(t1 - t0).count();
        std::fprintf(stderr,
                     "[RenderAssetBridge diag] upload #%llu took %.2fms "
                     "(verts=%u indices=%u meshStride=%u)\n",
                     static_cast<unsigned long long>(callIdx),
                     ms,
                     mesh.getVertexCount(), mesh.getIndexCount(),
                     mesh.getVertexStride());

        // §P1 M5/M7 (2026-08-24) — per-frame upload count summary.
        // Threshold (16) is one full material re-cook; values above
        // this on a stable scene indicate the scene-bridge is
        // re-decoding or re-uploading every tick.
        //
        // §P2 M13 (2026-08-24) — original code did ONE CAS attempt; if
        // a concurrent thread won the CAS, the loser saw `expected`
        // updated but never re-evaluated the threshold and silently
        // dropped the diagnostic. Wrap in a CAS loop so the threshold
        // is honored on every delta.
        const uint64_t countThisCall = s_uploadCount.load(std::memory_order_relaxed);
        s_frameMarker.fetch_add(1, std::memory_order_relaxed);
        uint64_t expected = s_uploadLastReport.load(std::memory_order_acquire);
        while (countThisCall - expected >= 16u) {
            if (s_uploadLastReport.compare_exchange_strong(
                    expected,
                    countThisCall,
                    std::memory_order_acq_rel,
                    std::memory_order_acquire)) {
                std::fprintf(stderr,
                             "[RenderAssetBridge diag] uploaded %llu meshes "
                             "since last summary (frame in-flight=%llu)\n",
                             static_cast<unsigned long long>(countThisCall),
                             static_cast<unsigned long long>(s_frameMarker.load(std::memory_order_relaxed)));
                s_frameMarker.store(0, std::memory_order_relaxed);
                break;
            }
            // CAS failed; `expected` was updated by the winner. Re-check
            // the threshold against the new expected; loop until either
            // the threshold is no longer met or this thread wins.
        }
    }
    return handle;
}

MaterialHandle bindMaterialFromResource(RenderResourceManager& mgr,
                                        const ayt::resource::IMaterial& material,
                                        const std::string& materialPath)
{
    const char* shaderRef = material.getShader();
    if (shaderRef == nullptr || shaderRef[0] == '\0') {
        std::fprintf(stderr, "[RenderAssetBridge] material has empty shader path '%s'\n",
                     materialPath.c_str());
        return {};
    }

    const std::string shaderPath =
        resolveShaderPath(materialPath, shaderRef);

    // §P1 M4 (2026-08-24) — proper bool parse. The old check
    // `useScEnv[0] != '0'` returned true for "no"/"off"/"false" because
    // only the first character was inspected, silently flipping hosts
    // to the bgfx .sc path. Accepts 1/true/yes/on as truthy,
    // 0/false/no/off as falsy; anything else falls back to default
    // (false). Same parser handles the legacy AY_SHADOW_USE_PHOSKIA=0
    // sentinel so the two envs share one definition.
    auto parseEnvBool = [](const std::string& v) -> std::optional<bool> {
        if (v.empty()) return std::nullopt;
        std::string lower;
        lower.reserve(v.size());
        for (char c : v) lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        if (lower == "1" || lower == "true" || lower == "yes" || lower == "on") return true;
        if (lower == "0" || lower == "false" || lower == "no" || lower == "off") return false;
        return std::nullopt;
    };

    // Default: Phoskia file path. Force hand .sc with AY_SHADOW_USE_SC=1
    // (PowerShell: $env:AY_SHADOW_USE_SC="1").
    MaterialHandle handle{};
    const std::string useScEnv = ayt::io::env::get("AY_SHADOW_USE_SC").value_or("");
    const std::optional<bool> forceScOpt = parseEnvBool(useScEnv);
    const bool forceSc = forceScOpt.value_or(false);
    // Legacy: AY_SHADOW_USE_PHOSKIA=0 also forces .sc (compat with old docs).
    //
    // §P2 M12 (2026-08-24) — rename for polarity clarity. The original
    // `forcePhoskiaOffOpt` was an optional<true=Phoskia enabled> that we
    // inverted into `forcePhoskiaOff` (true=disable Phoskia). The polarity
    // was confusing because both env vars negate themselves via inversion.
    // Read it as positive intent: `phoskiaEnabledOpt` is true when the host
    // explicitly enables Phoskia; we invert into `forcePhoskiaOff` only at
    // the preferSc decision site. Also gated on a test.
    const std::string usePhoskiaEnv = ayt::io::env::get("AY_SHADOW_USE_PHOSKIA").value_or("");
    const std::optional<bool> phoskiaEnabledOpt = parseEnvBool(usePhoskiaEnv);
    const bool phoskiaEnabled = phoskiaEnabledOpt.value_or(true);
    const bool forcePhoskiaOff = !phoskiaEnabled;
    const bool preferSc =
        (std::strstr(shaderRef, "simple_lit_shadow") != nullptr)
        && (forceSc || forcePhoskiaOff);
    {
        static std::atomic<uint32_t> s_logCount{0};
        const uint32_t seen = s_logCount.fetch_add(1, std::memory_order_relaxed);
        if (seen < 8 && std::strstr(shaderRef, "simple_lit_shadow") != nullptr) {
            // §P1 M6 (2026-08-24) — bound the diagnostic log so a
            // development loop of material reloads stays useful without
            // flooding stderr.
            std::fprintf(stderr,
                         "[RenderAssetBridge] simple_lit_shadow path=%s "
                         "(AY_SHADOW_USE_SC=%s AY_SHADOW_USE_PHOSKIA=%s)\n",
                         preferSc ? "bgfx .sc" : "Phoskia file",
                         useScEnv.empty() ? "(unset)" : useScEnv.c_str(),
                         usePhoskiaEnv.empty() ? "(unset)" : usePhoskiaEnv.c_str());
        }
    }
    if (preferSc) {
        handle = mgr.createMaterialFromBgfxSc(
            ayt::render::kSimpleLitShadowVertexSc,
            ayt::render::kSimpleLitShadowFragmentSc,
            ayt::render::kSimpleLitShadowVaryingSc,
            ayt::render::kSimpleLitShadowScCacheKey);
        if (handle.isValid()) {
            std::fprintf(stderr,
                         "[RenderAssetBridge] simple_lit_shadow via bgfx .sc "
                         "(cacheKey=%s matId=%llu path=%s)\n",
                         ayt::render::kSimpleLitShadowScCacheKey,
                         static_cast<unsigned long long>(handle.id),
                         materialPath.c_str());
        }
    }
    const std::string_view reference(shaderRef);
    const bool builtInPbrReference = reference == "pbr.phoskia"
        || reference == "shaders/pbr.phoskia" || reference == "shaders\\pbr.phoskia";
    if (!handle.isValid() && builtInPbrReference && !ayt::io::File::exists(shaderPath)) {
        // The shader pool shares the compiled program, while each material
        // needs its own texture and uniform bindings.
        handle = mgr.createMaterialFromPhoskia(kPbrPhoskiaSource);
    }
    if (!handle.isValid()) {
        handle = mgr.createMaterialFromFile(shaderPath);
        if (handle.isValid() && !preferSc) {
            std::fprintf(stderr,
                         "[RenderAssetBridge] simple_lit_shadow via Phoskia "
                         "file='%s' matId=%llu\n",
                         shaderPath.c_str(),
                         static_cast<unsigned long long>(handle.id));
        }
    }
    // Cached FBX aymats often reference missing shaders/pbr.phoskia.
    // Fall back to the editor-shipped lit shader so albedo textures still bind.
    if (!handle.isValid()) {
        const std::string fallback =
            resolveShaderPath(materialPath, "simple_lit_shadow.phoskia");
        handle = mgr.createMaterialFromFile(fallback);
        if (handle.isValid()) {
            std::fprintf(stderr,
                         "[RenderAssetBridge] shader '%s' missing; "
                         "fallback '%s' matId=%llu\n",
                         shaderPath.c_str(), fallback.c_str(),
                         static_cast<unsigned long long>(handle.id));
        }
    }
    if (!handle.isValid()) {
        std::fprintf(stderr,
                     "[RenderAssetBridge] createMaterial failed (mat='%s' shader='%s')\n",
                     materialPath.c_str(), shaderPath.c_str());
        return {};
    }

    if (const auto* concrete = dynamic_cast<const ayt::resource::Material*>(&material)) {
        concrete->forEachParameter([&](const char* name, MaterialParamType type) {
            // Import metadata controls render routing/state; it is not a
            // shader uniform and must not be treated as one.
            if (std::strncmp(name, "__ay", 4) == 0) {
                return;
            }
            applyMaterialParameter(mgr, material, materialPath, handle, name, type);
        });
    }

    mgr.setMaterialSurfaceProperties(
        handle, static_cast<int>(material.getAlphaMode()),
        material.getAlphaCutoff(), material.isDoubleSided());
    const MaterialModel materialModel = inferMaterialModel(material, shaderRef);
    (void)mgr.setMaterialModel(handle, materialModel);
    if (materialModel == MaterialModel::StandardLit
        || materialModel == MaterialModel::ToonLit
        || materialModel == MaterialModel::SoftDiffuseLit) {
        // Missing resource factors must be explicit instance values. bgfx
        // uniform storage outlives a draw, so relying on shader properties
        // lets a later preview's values bleed into sparse/legacy materials.
        // Match the established GBuffer and authoring-document defaults.
        const auto missingFloat = [&](const char* name, float value) {
            if (!material.hasParameter(name)) mgr.setMaterialFloat(handle, name, value);
        };
        missingFloat("metallic", 0.0f);
        missingFloat("roughness", 0.5f);
        missingFloat("ao", 1.0f);
        missingFloat("opacity", 1.0f);
        missingFloat("opacitySource", 0.0f);
        missingFloat("normalYSign", 1.0f);
        missingFloat("premultipliedAlpha", 0.0f);
        if (!material.hasParameter("emissive")) mgr.setMaterialVec3(handle, "emissive", 0, 0, 0);
    }
    // Source blend composition is independent from alpha pass routing. The
    // importer serializes this reserved parameter so Assimp and a future FBX
    // SDK adapter feed the same renderer contract.
    if (material.getAlphaMode() == ayt::resource::MaterialAlphaMode::Blend
        && material.hasParameter("__ayBlendFunction")
        && material.getInt("__ayBlendFunction") == 1) {
        (void)mgr.setMaterialBlendMode(handle, BlendMode::Additive);
    }
    mgr.setMaterialPremultipliedAlpha(
        handle, material.hasParameter("premultipliedAlpha")
            && material.getFloat("premultipliedAlpha") >= 0.5f);

    static uint32_t s_surfaceContractLogCount = 0;
    if (s_surfaceContractLogCount++ < 96) {
        const float normalY = material.hasParameter("normalYSign")
            ? material.getFloat("normalYSign") : 1.0f;
        const bool premultiplied = material.hasParameter("premultipliedAlpha")
            && material.getFloat("premultipliedAlpha") >= 0.5f;
        const float opacitySource = material.hasParameter("opacitySource")
            ? material.getFloat("opacitySource") : 0.0f;
        std::fprintf(stderr,
                     "[MaterialContract] id=%llu name='%s' alphaMode=%d "
                     "cutoff=%.3f doubleSided=%d alpha=%s opacitySource=%.0f "
                     "normalY=%+g model=%u mat='%s'\n",
                     static_cast<unsigned long long>(handle.id),
                     material.getName() != nullptr ? material.getName() : "",
                     static_cast<int>(material.getAlphaMode()),
                     material.getAlphaCutoff(), material.isDoubleSided() ? 1 : 0,
                     premultiplied ? "premultiplied" : "straight",
                     opacitySource,
                     normalY < 0.0f ? -1.0 : 1.0,
                     static_cast<unsigned>(materialModel), materialPath.c_str());
    }

    if (!material.hasParameter("baseColor")) {
        // §P2 M11 (2026-08-24) — rate-limited diagnostic. Was silent;
        // a host that ships without a baseColor parameter would get
        // white default with no log, masking content-asset bugs.
        static std::atomic<uint32_t> s_baseColorMissingLog{0};
        const uint32_t seen = s_baseColorMissingLog.fetch_add(1, std::memory_order_relaxed);
        if (seen < 4) {
            std::fprintf(stderr,
                         "[RenderAssetBridge] material '%s' has no baseColor "
                         "parameter; defaulting to opaque white\n",
                         materialPath.c_str());
        }
        mgr.setMaterialColor(handle, "baseColor", 1.0f, 1.0f, 1.0f, 1.0f);
    }

    return handle;
}

TextureHandle uploadTextureFromResource(RenderResourceManager& mgr,
                                          const ayt::resource::ITexture& texture,
                                          const std::string& cacheKey)
{
    return uploadTextureFromResource(mgr, texture, cacheKey, false);
}

TextureHandle uploadTextureFromResource(RenderResourceManager& mgr,
                                          const ayt::resource::ITexture& texture,
                                          const std::string& cacheKey,
                                          bool srgb)
{
    const auto plan = mgr.prepareTextureUploadForDevice(texture, srgb);
    return mgr.createTextureFromPlan(plan, cacheKey);
}

} // namespace ayt::render::detail
