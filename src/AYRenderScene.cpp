#include "AYRenderer/RenderScene.h"

#include <optional>

namespace ayt::render {

struct RenderScene::OwnedDrawData {
    std::vector<ayt::math::Float4x4> bones;
    std::shared_ptr<const std::vector<ayt::math::Float4x4>> skinOwner;
    std::vector<uint32_t> remap;
    std::optional<DrawPayload2D> payload;
    std::optional<ParticleDrawData> particles;
    std::unique_ptr<const SceneLights> lights;
};

bool RenderScene::setSceneLights(const SceneLights& lights)
{
    if (lights.count>kMaxSceneLights) return false;
    auto backing=std::make_shared<OwnedDrawData>();backing->lights=std::make_unique<const SceneLights>(lights);
    if (sceneLights()) _ownedDrawData.front()=std::move(backing);
    else _ownedDrawData.insert(_ownedDrawData.begin(),std::move(backing));
    return true;
}

const SceneLights* RenderScene::sceneLights() const noexcept
{
    return !_ownedDrawData.empty() && _ownedDrawData.front()->lights
        ? _ownedDrawData.front()->lights.get() : nullptr;
}

void RenderScene::clearSceneLights() noexcept
{
    if (sceneLights()) _ownedDrawData.erase(_ownedDrawData.begin());
}

void RenderScene::add(const DrawItem& source)
{
    add(source, {});
}

void RenderScene::add(
    const DrawItem& source,
    const std::shared_ptr<const std::vector<ayt::math::Float4x4>>& skinOwner)
{
    const uint32_t boneCount = source.skeletonJointCount != 0u
        ? source.skeletonJointCount : source.jointCount;
    const bool shareBones = skinOwner && boneCount != 0u
        && boneCount <= skinOwner->size() && source.boneMatrices == skinOwner->data();
    if ((!shareBones && _ownership == DrawDataOwnership::Borrowed)
        || (source.boneMatrices == nullptr && source.boneRemap == nullptr
            && source.payload == nullptr && source.particleBatch == nullptr)) {
        _items.push_back(source);
        return;
    }

    auto data = std::make_shared<OwnedDrawData>();
    DrawItem item = source;
    // Motion history consumes the full skeleton, not just the draw palette.
    if (shareBones) {
        data->skinOwner = skinOwner;
    } else if (source.boneMatrices != nullptr && boneCount != 0u) {
        data->bones.assign(source.boneMatrices, source.boneMatrices + boneCount);
        item.boneMatrices = data->bones.data();
    } else {
        item.boneMatrices = nullptr;
    }
    if (source.boneRemap != nullptr && source.jointCount != 0u) {
        data->remap.assign(source.boneRemap, source.boneRemap + source.jointCount);
        item.boneRemap = data->remap.data();
    } else {
        item.boneRemap = nullptr;
    }
    if (source.payload != nullptr) {
        data->payload = *source.payload;
        item.payload = &*data->payload;
    }
    if (source.particleBatch != nullptr) {
        // Copies CPU vertices/indices; GPU stream ownership is deliberately
        // not invented here. hasBorrowedGpuStreams() exposes that boundary.
        data->particles = *source.particleBatch;
        item.particleBatch = &*data->particles;
    }

    // Keep backing alive before publishing pointers. Roll back on allocation
    // failure so add() never leaves a half-published draw in the scene.
    _ownedDrawData.push_back(std::move(data));
    try {
        _items.push_back(item);
    } catch (...) {
        _ownedDrawData.pop_back();
        throw;
    }
}

bool RenderScene::hasBorrowedGpuStreams() const noexcept
{
    for (const auto& item : _items) {
        if (item.particleBatch != nullptr
            && (item.particleBatch->gpuStream != nullptr
                || item.particleBatch->submitGpu != nullptr)) return true;
    }
    return false;
}

} // namespace ayt::render
