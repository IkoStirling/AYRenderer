#pragma once

#include "detail/OwnedProgram.h"
#include "detail/ProgramAcquireFailure.h"

#include "AYRenderer/RenderScene.h"
#include "AYShader/ShaderResourcePool.h"

#include "detail/BGFXAdapter.h"
#include "detail/GpuResources.h"

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace ayt::render::detail
{
struct InstancingStats;

// Phase 4 — shadow depth draw loop (program acquire + cast-only iteration).
class ShadowCaster {
public:
    void destroy(BGFXAdapter& adapter);
    void ensureProgram(ayt::shader::ShaderResourcePool& pool);
    bool isProgramReady() const noexcept;
    bool isMaskProgramReady() const noexcept;

    uint32_t drawCasters(BGFXAdapter& adapter,
                         uint8_t viewId,
                         uint64_t casterState,
                         const RenderScene& scene,
                         const std::unordered_map<uint64_t, GpuMesh>& meshes,
                         const std::unordered_map<uint64_t, GpuTexture>& textures,
                         const std::unordered_map<uint64_t, GpuMaterial>& materials);
    uint32_t drawCasters(BGFXAdapter& adapter,
                         uint8_t viewId,
                         uint64_t casterState,
                         const std::vector<const DrawItem*>& items,
                         const std::unordered_map<uint64_t, GpuMesh>& meshes,
                         const std::unordered_map<uint64_t, GpuTexture>& textures,
                         const std::unordered_map<uint64_t, GpuMaterial>& materials,
                         ayt::shader::ShaderResourcePool* instancePool = nullptr,
                         InstancingStats* stats = nullptr);

private:
    OwnedProgram _program;
    OwnedProgram _instancedProgram;
    ProgramAcquireFailure _instancedAcquireFailed;
    ayt::shader::BindingId      _skeletonBinding = ayt::shader::InvalidBinding;
    ayt::shader::BindingId      _castSkinnedBinding = ayt::shader::InvalidBinding;
    ayt::shader::BindingId      _solidBinding = ayt::shader::InvalidBinding;
    OwnedProgram _maskProgram;
    ayt::shader::BindingId      _maskSkeletonBinding = ayt::shader::InvalidBinding;
    ayt::shader::BindingId      _maskCastSkinnedBinding = ayt::shader::InvalidBinding;
    ayt::shader::BindingId      _maskCutoffBinding = ayt::shader::InvalidBinding;
    ayt::shader::BindingId      _maskBaseColorBinding = ayt::shader::InvalidBinding;
    ayt::shader::BindingId      _maskOpacityBinding = ayt::shader::InvalidBinding;
    ayt::shader::BindingId      _maskOpacitySourceBinding = ayt::shader::InvalidBinding;
    ProgramAcquireFailure _acquireFailed;
    ProgramAcquireFailure _maskAcquireFailed;
};

} // namespace ayt::render::detail
