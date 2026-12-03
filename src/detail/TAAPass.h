#pragma once

#include "detail/OwnedProgram.h"

#include "detail/FullscreenPassGeometry.h"
#include "detail/PassExecContext.h"
#include "detail/RenderPass.h"
#include "detail/RenderResourceBlackboard.h"

#include "AYMath/MathTypes.h"
#include "AYShader/ShaderResource.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace ayt::render::detail
{

class MotionVectorPass;

struct TaaJitter final {
    float x = 0.0f;
    float y = 0.0f;
};

// Deterministic eight-sample Halton(2,3) sequence centered on the pixel.
TaaJitter taaHaltonJitter(uint32_t sampleIndex) noexcept;
float taaJitterRampScale(uint32_t stableFrameCount) noexcept;
ayt::math::Float4x4 taaApplyProjectionJitter(
    const ayt::math::Float4x4& projection,
    TaaJitter jitterPixels,
    uint16_t width,
    uint16_t height) noexcept;

// Deferred temporal AA. MotionVectorPass supplies rigid and skinned velocity;
// Output and history use the fixed (unjittered) grid. Missing temporal surface
// data fails closed to reconstructed current color, never camera-only motion
// for an object whose previous transform is unknown.
class TAAPass final : public RenderPass {
public:
    static constexpr uint8_t kTaaViewId = 5;
    static constexpr uint8_t kDebugViewId = 245;
    static constexpr uint32_t kJitterSampleCount = 8;
    static constexpr uint32_t kJitterRampFrameCount = 4;
    // Editor viewports are often substantially smaller than the host window.
    // Keep the Halton footprint inside roughly one quarter pixel per axis;
    // larger offsets were visible whenever history had to be rejected.
    static constexpr float kJitterSpread = 0.50f;
    static constexpr float kStaticHistoryWeight = 0.92f;
    static constexpr float kMovingHistoryWeight = 0.65f;
    static constexpr float kNeighborhoodExpansion = 0.025f;
    // D24 raster quantization plus ordinary float32 depth arithmetic floor.
    // This is not a bound for arbitrary large-world matrix cancellation.
    static constexpr float kHistoryDepthTolerance = 4.0f / 16777215.0f;
    // Two binary16 samples, allowing a full ULP per store (including truncation).
    // Convert a raw-value 2^-10 error bound to a stored-value relative bound.
    static constexpr float kHistoryDepthRelativeTolerance = 2.0f / 1023.0f;

    std::string_view name() const override { return "TAA"; }
    uint32_t execute(PassExecContext& ctx) override;
    void setDebugView(uint8_t mode) noexcept { _debugView = mode <= 5 ? mode : 0; }

    // Called before scene submission after Renderer gates the enabled chain.
    // Checks this pass's shader/geometry/history allocation. Upstream execution
    // failures are handled by finishFrame; preparation cannot predict them.
    bool prepareFrame(BGFXAdapter& adapter,
                      ayt::shader::ShaderResourcePool& pool,
                      const ayt::math::Float4x4& view,
                      const ayt::math::Float4x4& projection,
                      const ayt::math::FVector3& cameraPosition,
                      uint16_t width,
                      uint16_t height);

    const ayt::math::Float4x4& jitteredProjection() const noexcept {
        return _jitteredProjection;
    }
    bgfx::FrameBufferHandle writeHistoryFbo() const noexcept;
    bgfx::FrameBufferHandle readHistoryFbo() const noexcept {
        return _history[_readHistoryIndex];
    }
    bool historyValid() const noexcept { return _historyValid; }
    bool preparedThisFrame() const noexcept { return _preparedThisFrame; }
    bool producedThisFrame() const noexcept { return _producedThisFrame; }
    uint32_t historyGeneration() const noexcept { return _historyGeneration; }
    ResourceInvalidationReason historyInvalidationReason() const noexcept {
        return _historyInvalidationReason;
    }
    uint32_t jitterSampleIndex() const noexcept { return _jitterSampleIndex; }
    TaaJitter currentJitter() const noexcept { return _currentJitter; }

    void invalidateHistory(
        ResourceInvalidationReason reason =
            ResourceInvalidationReason::Manual) noexcept;
    void finishFrame(MotionVectorPass* motion,
                     RenderResourceBlackboard* blackboard = nullptr) noexcept;
    void destroyResources(BGFXAdapter& adapter) override;

private:
    bool ensureHistory(BGFXAdapter& adapter, uint16_t width, uint16_t height);
    void destroyHistory(BGFXAdapter& adapter);
    void ensureProgram(ayt::shader::ShaderResourcePool& pool);
    bool isReady() const noexcept;
    bool detectCameraCut(const ayt::math::Float4x4& view,
                         const ayt::math::Float4x4& projection,
                         const ayt::math::FVector3& cameraPosition) const noexcept;

    FullscreenPassGeometry _geometry;
    OwnedProgram _program;
    ayt::shader::BindingId _tCurrentColor = ayt::shader::InvalidBinding;
    ayt::shader::BindingId _tHistoryColor = ayt::shader::InvalidBinding;
    ayt::shader::BindingId _tWorldPosition = ayt::shader::InvalidBinding;
    ayt::shader::BindingId _tGeometryData = ayt::shader::InvalidBinding;
    ayt::shader::BindingId _tMotionVectors = ayt::shader::InvalidBinding;
    ayt::shader::BindingId _tSceneDepth = ayt::shader::InvalidBinding;
    ayt::shader::BindingId _uTaaMetrics = ayt::shader::InvalidBinding;
    ayt::shader::BindingId _uTaaParams = ayt::shader::InvalidBinding;
    ayt::shader::BindingId _uTaaJitter = ayt::shader::InvalidBinding;
    ayt::shader::BindingId _uTaaDepthParams = ayt::shader::InvalidBinding;
    ayt::shader::BindingId _uCurrentViewProjection = ayt::shader::InvalidBinding;

    std::array<bgfx::FrameBufferHandle, 2> _history = {
        bgfx::FrameBufferHandle{BGFX_INVALID_HANDLE},
        bgfx::FrameBufferHandle{BGFX_INVALID_HANDLE},
    };
    uint16_t _historyWidth = 0;
    uint16_t _historyHeight = 0;
    uint8_t _readHistoryIndex = 0;
    uint8_t _writeHistoryIndex = 1;
    uint32_t _jitterSampleIndex = 0;
    uint32_t _stableFrameCount = 0;
    uint32_t _historyGeneration = 0;
    bool _historyValid = false;
    bool _preparedThisFrame = false;
    bool _producedThisFrame = false;
    bool _hasPreviousCamera = false;
    bool _backgroundHistoryValid = false;
    ResourceInvalidationReason _historyInvalidationReason =
        ResourceInvalidationReason::Manual;
    TaaJitter _currentJitter{};

    ayt::math::Float4x4 _jitteredProjection =
        ayt::math::Float4x4::identity();
    ayt::math::Float4x4 _currentViewProjection =
        ayt::math::Float4x4::identity();
    ayt::math::Float4x4 _currentBaseView =
        ayt::math::Float4x4::identity();
    ayt::math::Float4x4 _currentBaseProjection =
        ayt::math::Float4x4::identity();
    ayt::math::FVector3 _currentCameraPosition{};
    ayt::math::Float4x4 _previousBaseView =
        ayt::math::Float4x4::identity();
    ayt::math::Float4x4 _previousBaseProjection =
        ayt::math::Float4x4::identity();
    ayt::math::FVector3 _previousCameraPosition{};

    uint16_t _programRetryFrames = 0;
    bool _firstDispatchLogged = false;
    uint8_t _debugView = 0;
};

extern const char* const kTaaCacheKeyCStr;
const char* taaPhoskiaSourceForTests() noexcept;

} // namespace ayt::render::detail
