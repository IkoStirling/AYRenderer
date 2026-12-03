#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace ayt::render::detail {

/// Render-owner-thread transfer. Empty pixels with pending=false means it was lost.
struct GpuRgba32fReadback {
    bool pending = true;
    std::vector<std::array<float, 4>> pixels;
};

/// Takes ownership of the compute output texture, including on failure.
/// The source was written in the current GPU submission. Retains destinations
/// until the device signals completion, even when the caller drops the result.
std::shared_ptr<GpuRgba32fReadback> queueGpuRgba32fReadback(
    uint16_t sourceHandle, uint16_t width, uint16_t height, uint16_t view);

} // namespace ayt::render::detail
