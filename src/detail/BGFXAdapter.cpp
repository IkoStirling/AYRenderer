#include "detail/BGFXAdapter.h"
#include "detail/GBufferLayout.h"
#include "detail/RasterConvention.h"
#include "detail/BgfxMatrix.h"

#include "AYMath/MathTypes.h"
#include <AYRenderer/detail/GpuRgba32fReadback.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <array>

namespace ayt::render::detail
{

namespace {

struct PendingRgba32fReadback {
    std::shared_ptr<GpuRgba32fReadback> result;
    bgfx::TextureHandle packed;
    bgfx::TextureHandle staging;
    uint16_t view;
    bool blitted = false;
    uint32_t ready = UINT32_MAX;
};

auto& pendingRgba32fReadbacks()
{
    static auto* queue = new std::vector<PendingRgba32fReadback>();
    return *queue;
}

auto& retainedRgba32fReadbacks()
{
    static auto* results = new std::vector<std::weak_ptr<GpuRgba32fReadback>>();
    return *results;
}

void releaseRgba32fTexture(bgfx::TextureHandle& texture)
{
    if (bgfx::isValid(texture)) bgfx::destroy(texture);
    texture = BGFX_INVALID_HANDLE;
}

void advanceRgba32fReadbacks(uint32_t frame)
{
    std::erase_if(pendingRgba32fReadbacks(), [frame](auto& work) {
        if (work.ready != UINT32_MAX) {
            if (static_cast<int32_t>(frame - work.ready) <= 0) return false;
        } else if (work.result.use_count() > 1) {
            if (!work.blitted) {
                bgfx::blit(work.view, work.staging, 0, 0, work.packed);
                releaseRgba32fTexture(work.packed);
                work.blitted = true;
                return false;
            }
            work.ready = bgfx::readTexture(work.staging, work.result->pixels.data());
            if (work.ready != UINT32_MAX) return false;
            decltype(work.result->pixels)().swap(work.result->pixels);
        }
        releaseRgba32fTexture(work.packed);
        releaseRgba32fTexture(work.staging);
        work.result->pending = false;
        return true;
    });
}

void releaseRgba32fReadbacksBeforeDeviceShutdown()
{
    for (auto& work : pendingRgba32fReadbacks()) {
        releaseRgba32fTexture(work.packed);
        releaseRgba32fTexture(work.staging);
    }
}

void clearRgba32fReadbacksAfterDeviceShutdown()
{
    for (auto& work : pendingRgba32fReadbacks()) {
        decltype(work.result->pixels)().swap(work.result->pixels);
        work.result->pending = false;
    }
    pendingRgba32fReadbacks().clear();
}

} // namespace

std::shared_ptr<GpuRgba32fReadback> queueGpuRgba32fReadback(
    uint16_t sourceHandle, uint16_t width, uint16_t height, uint16_t view)
{
    bgfx::TextureHandle input{sourceHandle};
    const size_t pixels = size_t(width) * height;
    const auto* caps = bgfx::getCaps();
    const uint64_t flags = BGFX_CAPS_TEXTURE_READ_BACK | BGFX_CAPS_TEXTURE_BLIT;
    const auto discard = [&] { releaseRgba32fTexture(input); };
    if (!bgfx::isValid(input) || !pixels || !caps || (caps->supported & flags) != flags
        || view >= caps->limits.maxViews) {
        discard();
        return {};
    }
    constexpr size_t maxRetainedPixels = (32u * 1024u * 1024u) / sizeof(std::array<float, 4>);
    size_t totalPixels = pixels;
    auto& retained = retainedRgba32fReadbacks();
    std::erase_if(retained, [&](const auto& result) {
        const auto existing = result.lock();
        if (!existing) return true;
        totalPixels += existing->pixels.capacity();
        return false;
    });
    if (totalPixels > maxRetainedPixels) {
        discard();
        return {};
    }
    auto staging = bgfx::TextureHandle{bgfx::kInvalidHandle};
    try {
        auto result = std::make_shared<GpuRgba32fReadback>();
        result->pixels.resize(pixels);
        staging = bgfx::createTexture2D(width, height, false, 1, bgfx::TextureFormat::RGBA32F,
                                       BGFX_TEXTURE_READ_BACK | BGFX_TEXTURE_BLIT_DST);
        if (bgfx::isValid(staging)) {
            retained.push_back(result);
            pendingRgba32fReadbacks().push_back({result, input, staging, view});
            return result;
        }
    } catch (...) {
        releaseRgba32fTexture(staging);
        discard();
        throw;
    }
    discard();
    return {};
}

bool BGFXAdapter::supportsDirectPresentation() const noexcept
{
    if (!_initialized || _msaa > 4) return false;
    const auto backend = bgfx::getRendererType();
    return backend == bgfx::RendererType::Direct3D11
        || backend == bgfx::RendererType::Direct3D12;
}
uint32_t BGFXAdapter::availableInstances(uint32_t requested, uint16_t stride) const
{
    if (!_initialized || isNoopBackend() || !stride || stride % 16) return 0;
    const auto* caps = bgfx::getCaps();
    if (!caps || !(caps->supported & BGFX_CAPS_INSTANCING)) return 0;
    return bgfx::getAvailInstanceDataBuffer(requested, stride);
}

bool BGFXAdapter::bindInstances(const void* data, uint32_t count, uint16_t stride)
{
    if (!data || !count || availableInstances(count, stride) < count) return false;
    bgfx::InstanceDataBuffer buffer{};
    bgfx::allocInstanceDataBuffer(&buffer, count, stride);
    if (!buffer.data || buffer.num < count) return false;
    std::memcpy(buffer.data, data, size_t(count) * stride);
    bgfx::setInstanceDataBuffer(&buffer);
    return true;
}

// Process-wide bgfx lifetime. Unit tests construct many Renderer
// instances back-to-back; calling bgfx::shutdown() between them on the
// Noop backend leaves stale handle tables and UAF on the next
// submit (Test_LightingCamera → subsequent suite SIGSEGV).
//
// Contract:
//   - First initialize() → bgfx::init, refcount = 1
//   - Nested initialize() → refcount++, no second init
//   - shutdown() → refcount--; if >0 keep bgfx
//   - Last shutdown on Noop → sticky keep-alive (no bgfx::shutdown)
//   - Last shutdown on real GPU → bgfx::shutdown (editor/demo teardown)
//   - atexit drains sticky Noop so the process exits cleanly
namespace bgfx_life {

std::mutex& mutex()
{
    static std::mutex* m = new std::mutex();
    return *m;
}

int& refCount()
{
    static int* count = new int(0);
    return *count;
}

bool& noopSticky()
{
    static bool* sticky = new bool(false);
    return *sticky;
}

bgfx::RendererType::Enum& liveType()
{
    static auto* t = new bgfx::RendererType::Enum(bgfx::RendererType::Count);
    return *t;
}

bool& ateExitRegistered()
{
    static bool* r = new bool(false);
    return *r;
}

void shutdownProcessUnlocked()
{
    if (refCount() > 0 || noopSticky()
        || liveType() != bgfx::RendererType::Count) {
        releaseRgba32fReadbacksBeforeDeviceShutdown();
        bgfx::frame();
        bgfx::shutdown();
        clearRgba32fReadbacksAfterDeviceShutdown();
    }
    refCount() = 0;
    noopSticky() = false;
    liveType() = bgfx::RendererType::Count;
}

void atexitHandler()
{
    std::lock_guard<std::mutex> lock(mutex());
    shutdownProcessUnlocked();
}

void registerAteExitOnce()
{
    if (ateExitRegistered()) {
        return;
    }
    ateExitRegistered() = true;
    std::atexit(&atexitHandler);
}

} // namespace bgfx_life

bgfx::RendererType::Enum BGFXAdapter::mapBackend(Backend backend)
{
    switch (backend) {
    case Backend::Direct3D11:  return bgfx::RendererType::Direct3D11;
    case Backend::Direct3D12:  return bgfx::RendererType::Direct3D12;
    case Backend::Vulkan:      return bgfx::RendererType::Vulkan;
    case Backend::OpenGL:      return bgfx::RendererType::OpenGL;
    case Backend::Metal:       return bgfx::RendererType::Metal;
    case Backend::Noop:        return bgfx::RendererType::Noop;
    case Backend::Auto:
    default:                   return bgfx::RendererType::Count;
    }
}

uint32_t bgfxResetFlags(bool vsync, uint32_t msaa) noexcept
{
    // Enables device maximum only for samplers explicitly requesting anisotropy.
    // bgfx does not expose independent per-texture numeric anisotropy levels.
    uint32_t reset = (vsync ? BGFX_RESET_VSYNC : BGFX_RESET_NONE) | BGFX_RESET_MAXANISOTROPY;
    switch (msaa) {
    case 2:  reset |= BGFX_RESET_MSAA_X2;  break;
    case 4:  reset |= BGFX_RESET_MSAA_X4;  break;
    case 8:  reset |= BGFX_RESET_MSAA_X8;  break;
    case 16: reset |= BGFX_RESET_MSAA_X16; break;
    default: break;
    }
    return reset;
}

bool BGFXAdapter::isProcessBgfxAlive() noexcept
{
    std::lock_guard<std::mutex> lock(bgfx_life::mutex());
    return bgfx_life::refCount() > 0 || bgfx_life::noopSticky();
}

bool BGFXAdapter::initialize(const BGFXInitParams& params)
{
    if (_initialized) {
        return true;
    }

    std::lock_guard<std::mutex> lock(bgfx_life::mutex());

    const bgfx::RendererType::Enum requested = mapBackend(params.backend);
    const bool bgfxAlreadyUp =
        (bgfx_life::refCount() > 0) || bgfx_life::noopSticky();
    _msaa = params.msaa;
    _backbufferW = params.width;
    _backbufferH = params.height;
    _vsync = params.vsync;

    if (bgfxAlreadyUp) {
        // Reject hard backend switches while a context is sticky/live
        // (e.g. Noop tests then a real GPU request in the same process).
        if (requested != bgfx::RendererType::Count
            && bgfx_life::liveType() != bgfx::RendererType::Count
            && requested != bgfx_life::liveType()) {
            return false;
        }

        bgfx::reset(params.width, params.height, bgfxResetFlags(params.vsync, _msaa));

        ++bgfx_life::refCount();
        bgfx_life::noopSticky() = false;
        _initialized = true;
        return true;
    }

    bgfx::Init init;
    init.type     = requested;
    init.vendorId = BGFX_PCI_ID_NONE;

    init.platformData.nwh = params.nativeWindowHandle;
#if BX_PLATFORM_LINUX
    init.platformData.ndt = nullptr;
#endif

    init.resolution.width  = params.width;
    init.resolution.height = params.height;
    init.resolution.reset  = bgfxResetFlags(params.vsync, _msaa);
    init.callback          = nullptr;

    if (!bgfx::init(init)) {
        return false;
    }

    const bgfx::Caps* caps = bgfx::getCaps();
    bgfx_life::liveType() =
        (caps != nullptr) ? caps->rendererType : requested;
    bgfx_life::refCount() = 1;
    bgfx_life::noopSticky() = false;
    bgfx_life::registerAteExitOnce();

    _initialized = true;
    return true;
}

void BGFXAdapter::shutdown()
{
    if (!_initialized) {
        return;
    }

    std::lock_guard<std::mutex> lock(bgfx_life::mutex());

    if (bgfx::isValid(_litShadowFallback)) {
        bgfx::destroy(_litShadowFallback);
        _litShadowFallback = BGFX_INVALID_HANDLE;
    }
    if (bgfx::isValid(_flatNormalFallback)) {
        bgfx::destroy(_flatNormalFallback);
        _flatNormalFallback = BGFX_INVALID_HANDLE;
    }

    // Drain pending submits before dropping our claim (or tearing down).
    bgfx::frame();
    _initialized = false;

    if (bgfx_life::refCount() > 0) {
        --bgfx_life::refCount();
    }

    if (bgfx_life::refCount() > 0) {
        return;
    }

    // Last adapter: keep Noop alive for the rest of the process so the
    // next Renderer::initialize does not re-enter bgfx::init (unsafe on
    // Noop). Real GPU backends still shut down so editor/demo exit is
    // clean for the driver.
    if (bgfx_life::liveType() == bgfx::RendererType::Noop) {
        bgfx_life::noopSticky() = true;
        return;
    }

    releaseRgba32fReadbacksBeforeDeviceShutdown();
    bgfx::shutdown();
    clearRgba32fReadbacksAfterDeviceShutdown();
    bgfx_life::liveType() = bgfx::RendererType::Count;
    bgfx_life::noopSticky() = false;
}

void BGFXAdapter::beginFrame()
{
    bgfx::touch(0);
}

void BGFXAdapter::endFrame()
{
    _gpuFrameNum = bgfx::frame();
    advanceRgba32fReadbacks(_gpuFrameNum);
}

uint32_t BGFXAdapter::gpuFrameCounter() const noexcept
{
    return _gpuFrameNum;
}

bool BGFXAdapter::isNoopBackend() const noexcept
{
    // R5+ — true when the underlying bgfx backend is Noop. Useful for
    // Pass implementations that want to skip GPU work on the headless
    // test path without breaking their lifecycle hooks (the Noop
    // backend still returns valid handles from create* so handle
    // validity alone is not a reliable "skip me" signal). Pre-initialized
    // adapter reports false (caller should also gate on isInitialized).
    if (!_initialized) {
        return false;
    }
    const bgfx::Caps* caps = bgfx::getCaps();
    return caps != nullptr && caps->rendererType == bgfx::RendererType::Noop;
}

bool BGFXAdapter::requestScreenshot(const std::string& filePath)
{
    if (!_initialized || filePath.empty()) {
        return false;
    }
    bgfx::requestScreenShot(BGFX_INVALID_HANDLE, filePath.c_str());
    return true;
}

void BGFXAdapter::setViewRect(uint8_t viewId, uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
    bgfx::setViewRect(viewId, x, y, w, h);
}

void BGFXAdapter::setViewMode(uint8_t viewId, bgfx::ViewMode::Enum mode)
{
    // §P2 M1+M2 (2026-08-24) — pass files used to call this directly.
    // Noop-gate mirrors setViewRect's caller convention (caller already
    // returned early on uninit via isInitialized() check; the bgfx::
    // function itself is a safe no-op on an uninitialized adapter since
    // bgfx::setViewMode does not dereference internal state).
    bgfx::setViewMode(viewId, mode);
}

void BGFXAdapter::setViewOrder(bgfx::ViewId firstViewId,
                               uint16_t count,
                               const bgfx::ViewId* order)
{
    if (!_initialized || order == nullptr || count == 0) {
        return;
    }
    bgfx::setViewOrder(firstViewId, count, order);
}

void BGFXAdapter::setViewScissor(uint8_t viewId, uint16_t x, uint16_t y,
                                 uint16_t w, uint16_t h)
{
    // §P5.5 C (2026-07-23) — fragment-cull rect for the per-light
    // shadow atlas scissor loop. Noop-safe: when bgfx is not alive
    // (or this adapter is uninitialized), bgfx::setViewScissor is
    // a no-op anyway, so we don't gate here. Caller is expected
    // to skip the scissor entirely on Noop (cutsheet §1 Noop gate).
    bgfx::setViewScissor(viewId, x, y, w, h);
}

void BGFXAdapter::setViewClear(uint8_t viewId, const ClearDesc& clear)
{
    uint16_t flags = BGFX_CLEAR_COLOR;
    if (clear.clearDepth) {
        flags |= BGFX_CLEAR_DEPTH;
    }
    const uint32_t rgba = static_cast<uint32_t>(clear.r * 255.0f) << 24
                        | static_cast<uint32_t>(clear.g * 255.0f) << 16
                        | static_cast<uint32_t>(clear.b * 255.0f) << 8
                        | static_cast<uint32_t>(clear.a * 255.0f);
    bgfx::setViewClear(viewId, flags, rgba, 1.0f, 0);
}

void BGFXAdapter::setViewClearNone(uint8_t viewId)
{
    bgfx::setViewClear(viewId, BGFX_CLEAR_NONE, 0, 1.0f, 0);
}

void BGFXAdapter::setViewTransform(uint8_t viewId,
                                   const ayt::math::Float4x4& view,
                                   const ayt::math::Float4x4& proj)
{
    float viewCol[16];
    float projCol[16];
    toBgfxColumnMajor(view, viewCol);
    toBgfxColumnMajor(proj, projCol);
    bgfx::setViewTransform(viewId, viewCol, projCol);
}

void BGFXAdapter::setViewTransformColumnMajor(uint8_t viewId,
                                              const float viewColMajor[16],
                                              const float projColMajor[16])
{
    bgfx::setViewTransform(viewId, viewColMajor, projColMajor);
}

void BGFXAdapter::resetResolution(uint32_t width, uint32_t height, bool vsync)
{
    if (!_initialized) {
        return;
    }
    _backbufferW = width;
    _backbufferH = height;
    _vsync = vsync;
    bgfx::reset(width, height, bgfxResetFlags(vsync, _msaa));
}

void BGFXAdapter::setMsaaSampleCount(uint32_t samples)
{
    uint32_t msaa = 0;
    switch (samples) {
    case 2: case 4: case 8: case 16: msaa = samples; break;
    default: msaa = 0; break;
    }
    if (!_initialized) {
        _msaa = msaa;
        return;
    }
    if (_msaa == msaa) {
        return;
    }
    _msaa = msaa;
    if (_backbufferW == 0 || _backbufferH == 0) {
        return;
    }
    bgfx::reset(_backbufferW, _backbufferH, bgfxResetFlags(_vsync, _msaa));
    std::fprintf(stderr, "[BGFXAdapter] MSAA samples=%u\n", static_cast<unsigned>(_msaa));
}

void BGFXAdapter::setTransform(const ayt::math::Float4x4& world)
{
    float colMajor[16];
    toBgfxColumnMajor(world, colMajor);
    bgfx::setTransform(colMajor);
}

void BGFXAdapter::setVertexBuffer(bgfx::VertexBufferHandle vb, uint32_t start, uint32_t count)
{
    bgfx::setVertexBuffer(0, vb, start, count);
}

void BGFXAdapter::setVertexBuffer(bgfx::DynamicVertexBufferHandle vb,
                                  uint32_t start, uint32_t count)
{
    bgfx::setVertexBuffer(0, vb, start, count);
}

void BGFXAdapter::setIndexBuffer(bgfx::IndexBufferHandle ib, uint32_t start, uint32_t count)
{
    bgfx::setIndexBuffer(ib, start, count);
}

bgfx::VertexBufferHandle BGFXAdapter::createVertexBuffer(const void* data, uint32_t size,
                                                         const bgfx::VertexLayout& layout,
                                                         uint16_t flags)
{
    const bgfx::Memory* mem = bgfx::copy(data, size);
    return bgfx::createVertexBuffer(mem, layout, flags);
}

bgfx::DynamicVertexBufferHandle BGFXAdapter::createDynamicVertexBuffer(
    const void* data, uint32_t size, const bgfx::VertexLayout& layout)
{
    if (!_initialized || !data || !size) return BGFX_INVALID_HANDLE;
    return bgfx::createDynamicVertexBuffer(bgfx::copy(data,size),layout);
}

bool BGFXAdapter::updateDynamicVertexBuffer(
    bgfx::DynamicVertexBufferHandle buffer, const void* data, uint32_t size)
{
    if (!_initialized || !bgfx::isValid(buffer) || !data || !size) return false;
    bgfx::update(buffer,0,bgfx::copy(data,size));
    return true;
}

bgfx::IndexBufferHandle BGFXAdapter::createIndexBuffer(const void* data, uint32_t size,
                                                       uint16_t flags)
{
    const bgfx::Memory* mem = bgfx::copy(data, size);
    return bgfx::createIndexBuffer(mem, flags);
}

namespace {
bool textureExtentValid(uint16_t width,uint16_t height)
{
    if (!width || !height) return false;
    const auto* caps=bgfx::getCaps();
    return caps && width<=caps->limits.maxTextureSize && height<=caps->limits.maxTextureSize;
}
bool textureRequestValid(uint16_t width,uint16_t height,bgfx::TextureFormat::Enum format,
                         uint64_t flags,bool cube=false)
{
    if (static_cast<uint32_t>(format) >= static_cast<uint32_t>(bgfx::TextureFormat::Count)
        || format == bgfx::TextureFormat::Unknown || format == bgfx::TextureFormat::UnknownDepth
        || !textureExtentValid(width,height)) return false;
    return bgfx::isTextureValid(0,cube,1,format,flags);
}
} // namespace

bgfx::TextureHandle BGFXAdapter::createTexture2D(uint16_t width, uint16_t height,
                                                  const void* rgba8Data,
                                                  uint64_t flags)
{
    if (!_initialized || rgba8Data == nullptr
        || !textureRequestValid(width,height,bgfx::TextureFormat::RGBA8,flags)
        || uint64_t(width)*height*4u > UINT32_MAX) {
        return BGFX_INVALID_HANDLE;
    }
    const bgfx::Memory* mem = bgfx::copy(rgba8Data,
                                         static_cast<uint32_t>(width) * height * 4u);
    return bgfx::createTexture2D(width, height, false, 1,
                                 bgfx::TextureFormat::RGBA8,
                                 static_cast<uint64_t>(flags),
                                 mem);
}

bgfx::TextureHandle BGFXAdapter::createDynamicTexture2D(uint16_t width, uint16_t height,
                                                         uint64_t flags)
{
    if (!_initialized || !textureRequestValid(width,height,bgfx::TextureFormat::RGBA8,flags)) {
        return BGFX_INVALID_HANDLE;
    }
    // mem=nullptr → mutable texture; mirror BgfxFontAtlas atlas create.
    return bgfx::createTexture2D(width, height, false, 1,
                                 bgfx::TextureFormat::RGBA8,
                                 static_cast<uint64_t>(flags),
                                 nullptr);
}

bool BGFXAdapter::supportsRenderTargetTexture2D(uint32_t width, uint32_t height,
    bgfx::TextureFormat::Enum format, uint64_t samplerFlags) const noexcept
{
    return _initialized && width <= UINT16_MAX && height <= UINT16_MAX
        && textureRequestValid(static_cast<uint16_t>(width), static_cast<uint16_t>(height),
            format, BGFX_TEXTURE_RT | samplerFlags);
}

bgfx::TextureHandle BGFXAdapter::createRenderTargetTexture2D(
    uint16_t width, uint16_t height,
    bgfx::TextureFormat::Enum format,
    uint64_t samplerFlags)
{
    if (!supportsRenderTargetTexture2D(width, height, format, samplerFlags)) {
        return BGFX_INVALID_HANDLE;
    }
    return bgfx::createTexture2D(
        width, height, /*hasMips=*/false, /*numLayers=*/1, format,
        BGFX_TEXTURE_RT | samplerFlags, nullptr);
}

void BGFXAdapter::updateTexture2D(bgfx::TextureHandle handle,
                                  uint16_t width, uint16_t height,
                                  const void* rgba8Data)
{
    if (!_initialized || !bgfx::isValid(handle) || width == 0 || height == 0
        || rgba8Data == nullptr) {
        return;
    }
    if (isNoopBackend()) {
        // Noop still accepts the call so host paths stay exercised;
        // bgfx Noop implements updateTexture2D as a no-op.
    }
    const uint32_t bytes = static_cast<uint32_t>(width) * height * 4u;
    const bgfx::Memory* mem = bgfx::copy(rgba8Data, bytes);
    bgfx::updateTexture2D(handle, 0, 0, 0, 0, width, height, mem);
}

bool BGFXAdapter::supportsTextureCube(uint32_t size,bgfx::TextureFormat::Enum format,uint64_t flags) const noexcept
{
    return _initialized && !isNoopBackend() && size<=UINT16_MAX
        && textureRequestValid(static_cast<uint16_t>(size),static_cast<uint16_t>(size),format,flags,true);
}

bgfx::TextureHandle BGFXAdapter::createTextureCube(uint16_t size,
                                                    const void* rgba8Faces,
                                                    uint64_t flags)
{
    if (rgba8Faces == nullptr || !supportsTextureCube(size,bgfx::TextureFormat::RGBA8,flags)
        || uint64_t(size)*size*4u*6u > UINT32_MAX) {
        return BGFX_INVALID_HANDLE;
    }
    // 6 faces × size × size × RGBA8
    const uint32_t bytes = static_cast<uint32_t>(uint64_t(size)*size*4u*6u);
    const bgfx::Memory* mem = bgfx::copy(rgba8Faces, bytes);
    return bgfx::createTextureCube(size, false, 1,
                                   bgfx::TextureFormat::RGBA8,
                                   static_cast<uint64_t>(flags),
                                   mem);
}

bgfx::TextureHandle BGFXAdapter::createMutableTextureCube(
    uint16_t size, bool hasMips, bgfx::TextureFormat::Enum format,
    uint64_t flags)
{
    if (!supportsTextureCube(size,format,flags)) {
        return BGFX_INVALID_HANDLE;
    }
    return bgfx::createTextureCube(size, hasMips, 1, format, flags, nullptr);
}

void BGFXAdapter::updateTextureCube(bgfx::TextureHandle handle,
                                    uint8_t face, uint8_t mip,
                                    uint16_t size, const void* data,
                                    uint32_t byteCount)
{
    if (!_initialized || !bgfx::isValid(handle) || face >= 6u || size == 0
        || data == nullptr || byteCount == 0u) {
        return;
    }
    const bgfx::Memory* memory = bgfx::copy(data, byteCount);
    bgfx::updateTextureCube(handle, 0, face, mip, 0, 0, size, size, memory);
}

bgfx::TextureHandle BGFXAdapter::createTexture2DFromData(uint16_t width, uint16_t height,
                                                          bgfx::TextureFormat::Enum format,
                                                          const void* data, uint32_t size,
                                                          uint64_t flags, bool hasMips)
{
    if (!_initialized || data == nullptr || size == 0 || !textureRequestValid(width,height,format,flags)) {
        return BGFX_INVALID_HANDLE;
    }
    bgfx::TextureInfo info{};
    bgfx::calcTextureSize(info, width, height, 1, false, hasMips, 1, format);
    if (info.storageSize != size) return BGFX_INVALID_HANDLE;
    const bgfx::Memory* mem = bgfx::copy(data, size);
    return bgfx::createTexture2D(width, height, hasMips, 1, format,
                                 static_cast<uint64_t>(flags), mem);
}

void BGFXAdapter::destroy(bgfx::VertexBufferHandle h)
{
    if (_initialized && bgfx::isValid(h)) {
        bgfx::destroy(h);
    }
}

void BGFXAdapter::destroy(bgfx::DynamicVertexBufferHandle h)
{
    if (_initialized && bgfx::isValid(h)) bgfx::destroy(h);
}

void BGFXAdapter::destroy(bgfx::IndexBufferHandle h)
{
    if (_initialized && bgfx::isValid(h)) {
        bgfx::destroy(h);
    }
}

void BGFXAdapter::destroy(bgfx::TextureHandle h)
{
    if (_initialized && bgfx::isValid(h)) {
        bgfx::destroy(h);
    }
}

bgfx::FrameBufferHandle BGFXAdapter::createFrameBuffer(uint16_t width, uint16_t height,
                                                      bgfx::TextureFormat::Enum colorFormat,
                                                      bool withDepth)
{
    return createFrameBuffer(width, height, colorFormat, withDepth,
                             /*pointSampled=*/false);
}

bgfx::FrameBufferHandle BGFXAdapter::createFrameBuffer(uint16_t width, uint16_t height,
                                                      bgfx::TextureFormat::Enum colorFormat,
                                                      bool withDepth,
                                                      bool pointSampled)
{
    // R5+ (Phase PostProcess, 2026-07-20) — single-FBO create path.
    // Bypasses creation when the adapter isn't initialized so the
    // headless Noop-backend test path stays alive (returns invalid
    // handle → PostProcessPass::execute skips the frame's post step
    // gracefully instead of crashing on bgfx::createFrameBuffer with
    // no init).
    if (!_initialized || !textureExtentValid(width,height)) {
        return BGFX_INVALID_HANDLE;
    }
    const uint64_t textureFlags = BGFX_TEXTURE_RT
                                | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP
                                | (pointSampled
                                    ? BGFX_SAMPLER_MIN_POINT | BGFX_SAMPLER_MAG_POINT
                                    : 0u);
    if (!textureRequestValid(width,height,colorFormat,textureFlags)) {
        return BGFX_INVALID_HANDLE;
    }
    if (withDepth) {
        return createColorDepthFrameBuffer(width,height,colorFormat,pointSampled);
    }
    bgfx::TextureHandle color = bgfx::createTexture2D(
        width, height, /*hasMips=*/false, /*numLayers=*/1,
        colorFormat, textureFlags, /*mem=*/nullptr);
    if (!bgfx::isValid(color)) {
        return BGFX_INVALID_HANDLE;
    }
    // Depth requests already took the two-attachment path above. This
    // single-color path transfers ownership only after FBO creation succeeds.
    bgfx::FrameBufferHandle fb = bgfx::createFrameBuffer(
        /*num=*/1, &color, /*destroyTextures=*/true);
    // color is owned by the framebuffer now — bgfx manages the
    // attachment's lifetime once it's attached, so we do NOT destroy
    // `color` separately (would double-free).
    if (bgfx::isValid(fb)) {
        return fb;
    }
    // Ownership transfers only when createFrameBuffer succeeds. On failure
    // the texture is still ours; leaving it alive makes every lazy retry leak
    // another render target.
    bgfx::destroy(color);
    return bgfx::FrameBufferHandle{BGFX_INVALID_HANDLE};
}

bgfx::FrameBufferHandle BGFXAdapter::createColorDepthFrameBuffer(
    uint16_t width,
    uint16_t height,
    bgfx::TextureFormat::Enum preferredColorFormat,
    bool pointSampled)
{
    if (!_initialized || !textureExtentValid(width,height)) {
        return BGFX_INVALID_HANDLE;
    }

    uint64_t colorFlags = BGFX_TEXTURE_RT
                        | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP;
    if (pointSampled) {
        colorFlags |= BGFX_SAMPLER_MIN_POINT | BGFX_SAMPLER_MAG_POINT;
    }
    const uint64_t depthFlags = BGFX_TEXTURE_RT
                              | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP
                              | BGFX_SAMPLER_MIN_POINT | BGFX_SAMPLER_MAG_POINT;

    // Shadow callers keep the RGBA8 default. Scene/PostProcess callers can
    // request RGBA16F so highlights survive until final tone mapping.
    // R32F remains the last fallback because plain sampling has historically
    // returned zero on some D3D shadow paths.
    bgfx::TextureFormat::Enum colorFormats[] = {
        preferredColorFormat,
        bgfx::TextureFormat::RGBA8,
        bgfx::TextureFormat::RGBA16F,
        bgfx::TextureFormat::RGBA32F,
        bgfx::TextureFormat::R32F,
    };
    bgfx::TextureFormat::Enum depthFormats[] = {
        bgfx::TextureFormat::D24S8,
        bgfx::TextureFormat::D32F,
    };

    for (size_t colorIndex = 0;
         colorIndex < sizeof(colorFormats) / sizeof(colorFormats[0]);
         ++colorIndex) {
        const bgfx::TextureFormat::Enum colorFmt = colorFormats[colorIndex];
        bool duplicate = false;
        for (size_t previous = 0; previous < colorIndex; ++previous) {
            duplicate = duplicate || colorFormats[previous] == colorFmt;
        }
        if (duplicate) {
            continue;
        }
        // A preferred format is a fallback candidate, never permission to
        // pass an invalid enum or a second depth attachment to bgfx.
        if (static_cast<uint32_t>(colorFmt) >= static_cast<uint32_t>(bgfx::TextureFormat::UnknownDepth)
            || !textureRequestValid(width,height,colorFmt,colorFlags)) {
            continue;
        }
        bgfx::TextureHandle color = bgfx::createTexture2D(
            width, height, false, 1, colorFmt, colorFlags, nullptr);
        if (!bgfx::isValid(color)) {
            continue;
        }
        for (bgfx::TextureFormat::Enum depthFmt : depthFormats) {
            if (!textureRequestValid(width,height,depthFmt,depthFlags)) {
                continue;
            }
            bgfx::TextureHandle depth = bgfx::createTexture2D(
                width, height, false, 1, depthFmt, depthFlags, nullptr);
            if (!bgfx::isValid(depth)) {
                continue;
            }
            const bgfx::TextureHandle attachments[2] = {color, depth};
            bgfx::FrameBufferHandle fb = bgfx::createFrameBuffer(
                2, attachments, /*destroyTextures=*/true);
            if (bgfx::isValid(fb)) {
                return fb;
            }
            bgfx::destroy(depth);
        }
        bgfx::destroy(color);
    }
    return BGFX_INVALID_HANDLE;
}

bgfx::FrameBufferHandle BGFXAdapter::createGbufferFrameBuffer(uint16_t width, uint16_t height)
{
    // §P5 B4a (2026-07-22) — 4-attach GBuffer MRT.
    // Mirror `createColorDepthFrameBuffer` shape (uninit guard +
    // format probe + cleanup-on-failure). depth 末位 is bgfx 约定
    // (verified at the 2-attach `createColorDepthFrameBuffer` site
    // above; same convention extends to num=4).
    //
    // B4a ships ONLY the MRT allocation path — actual draw dispatch
    // (iterate RenderScene, bind shader, submit) lands in B4c.
    // Tests (Test_B4_GBufferMRT) exercise this helper + the
    // GBufferPass::ensure plumbing, NOT any GPU draw.
    if (!_initialized || isNoopBackend() || !textureExtentValid(width,height)) {
        return BGFX_INVALID_HANDLE;
    }

    constexpr uint8_t kNumColor = GBufferLayout::kColorAttachmentCount;
    // Deferred material contract:
    // RT0 albedo+metallic RGBA8 / RT1 normal+roughness RGBA8 /
    // RT2 worldPos+(AO+material-model) RGBA16F /
    // RT3 emissive+coverage RGBA8.
    // RGBA8 on RT2 quantized worldPos (~0.16m) → mosaic shadow UVs.
    const bgfx::TextureFormat::Enum colorFmts[kNumColor] = {
        bgfx::TextureFormat::RGBA8,
        bgfx::TextureFormat::RGBA8,
        bgfx::TextureFormat::RGBA16F,
        bgfx::TextureFormat::RGBA8,
    };
    const uint64_t colorFlags = BGFX_TEXTURE_RT
                              | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP
                              | BGFX_SAMPLER_MIN_POINT | BGFX_SAMPLER_MAG_POINT;
    const uint64_t depthFlags = colorFlags;  // D24S8 same flags

    bgfx::TextureHandle colors[kNumColor] = {
        bgfx::TextureHandle{BGFX_INVALID_HANDLE},
        bgfx::TextureHandle{BGFX_INVALID_HANDLE},
        bgfx::TextureHandle{BGFX_INVALID_HANDLE},
        bgfx::TextureHandle{BGFX_INVALID_HANDLE},
    };
    bool ok = true;
    for (uint8_t i = 0; i < kNumColor; ++i) {
        if (!textureRequestValid(width,height,colorFmts[i],colorFlags)) {
            ok = false;
            break;
        }
        colors[i] = bgfx::createTexture2D(width, height, false, 1,
                                          colorFmts[i], colorFlags, nullptr);
        if (!bgfx::isValid(colors[i])) {
            ok = false;
            break;
        }
    }

    bgfx::TextureHandle depth = bgfx::TextureHandle{BGFX_INVALID_HANDLE};
    if (ok) {
        if (!textureRequestValid(width,height,bgfx::TextureFormat::D24S8,depthFlags)) {
            ok = false;
        } else {
            depth = bgfx::createTexture2D(width, height, false, 1,
                                          bgfx::TextureFormat::D24S8, depthFlags, nullptr);
            if (!bgfx::isValid(depth)) {
                ok = false;
            }
        }
    }

    if (!ok) {
        // Cleanup partial creation (strictly better than the existing
        // `createColorDepthFrameBuffer` which only destroys color on
        // failure — see BGFXAdapter.cpp:506). Mirror
        // ShadowMapResources::destroy cleanup discipline.
        for (uint8_t i = 0; i < kNumColor; ++i) {
            if (bgfx::isValid(colors[i])) {
                bgfx::destroy(colors[i]);
            }
        }
        if (bgfx::isValid(depth)) {
            bgfx::destroy(depth);
        }
        return bgfx::FrameBufferHandle{BGFX_INVALID_HANDLE};
    }

    // 5-attach order: [albedo, normal, worldPos, material, depth]
    const bgfx::TextureHandle attachments[5] = {
        colors[0], colors[1], colors[2], colors[3], depth
    };
    bgfx::FrameBufferHandle fb = bgfx::createFrameBuffer(
        /*num=*/5, attachments, /*destroyTextures=*/true);

    if (!bgfx::isValid(fb)) {
        // Ownership transfers only when createFrameBuffer returns a valid
        // handle (same rule as createDepthOnlyFrameBuffer below). On failure
        // all five textures are still ours.
        for (uint8_t i = 0; i < kNumColor; ++i) {
            bgfx::destroy(colors[i]);
        }
        bgfx::destroy(depth);
        return bgfx::FrameBufferHandle{BGFX_INVALID_HANDLE};
    }

    return fb;
}

bgfx::FrameBufferHandle BGFXAdapter::createBorrowedFrameBuffer(
    std::span<const bgfx::TextureHandle> attachments)
{
    if (!_initialized || isNoopBackend() || attachments.empty() || attachments.size() > UINT8_MAX)
        return BGFX_INVALID_HANDLE;
    const auto* caps = bgfx::getCaps();
    if (!caps || attachments.size() > caps->limits.maxFBAttachments) return BGFX_INVALID_HANDLE;
    // The uint8 API bounds stack scratch. Never allocate or take attachment
    // ownership on behalf of a caller merely to validate a descriptor.
    std::array<bgfx::Attachment, UINT8_MAX> descriptions{};
    for (size_t index = 0; index < attachments.size(); ++index) {
        if (!bgfx::isValid(attachments[index])) return BGFX_INVALID_HANDLE;
        for (size_t previous = 0; previous < index; ++previous)
            if (attachments[previous].idx == attachments[index].idx) return BGFX_INVALID_HANDLE;
        descriptions[index].init(attachments[index], bgfx::Access::Write, 0, 1, 0, BGFX_RESOLVE_NONE);
    }
    const auto count = static_cast<uint8_t>(attachments.size());
    if (!bgfx::isFrameBufferValid(count, descriptions.data())) return BGFX_INVALID_HANDLE;
    return bgfx::createFrameBuffer(count, descriptions.data(), false);
}

void BGFXAdapter::setViewFrameBuffer(uint8_t viewId, bgfx::FrameBufferHandle fb)
{
    if (!_initialized) {
        return;
    }
    bgfx::setViewFrameBuffer(viewId, fb);
}

bgfx::FrameBufferHandle BGFXAdapter::createDepthOnlyFrameBuffer(uint16_t width, uint16_t height)
{
    // R5+ (Phase Shadow) — single depth RT for the shadow map.
    // Prefer the TextureHandle* createFrameBuffer overload (same path
    // as createFrameBuffer color RT and bgfx examples/16-shadowmaps):
    // it Attachment::init's with resolve=NONE for depth. The previous
    // hand-rolled Attachment{handle, access} left mip/layer/numLayers
    // uninitialized → bgfx isFrameBufferValid ErrorAssert / debugBreak
    // on first ShadowPass::execute under a Debug build.
    if (!_initialized || !textureExtentValid(width,height)) {
        return BGFX_INVALID_HANDLE;
    }

    const uint64_t textureFlags = BGFX_TEXTURE_RT
                                | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP
                                | BGFX_SAMPLER_MIN_POINT | BGFX_SAMPLER_MAG_POINT;

    // Try D24S8 first (matches F2 sampling of .r); fall back to D32F
    // when the backend reports the format unsupported as an RT.
    bgfx::TextureFormat::Enum formats[] = {
        bgfx::TextureFormat::D24S8,
        bgfx::TextureFormat::D32F,
    };

    for (bgfx::TextureFormat::Enum fmt : formats) {
        if (!textureRequestValid(width,height,fmt,textureFlags)) {
            continue;
        }
        bgfx::TextureHandle depth = bgfx::createTexture2D(
            width, height, /*hasMips=*/false, /*numLayers=*/1,
            fmt, textureFlags, /*mem=*/nullptr);
        if (!bgfx::isValid(depth)) {
            continue;
        }
        bgfx::FrameBufferHandle fb = bgfx::createFrameBuffer(
            /*num=*/1, &depth, /*destroyTextures=*/true);
        if (bgfx::isValid(fb)) {
            return fb;
        }
        // FBO create failed — TextureHandle* overload with
        // destroyTextures=true still owns `depth` only when the FBO
        // handle is valid. On failure the texture is ours to free.
        bgfx::destroy(depth);
    }
    return bgfx::FrameBufferHandle{BGFX_INVALID_HANDLE};
}

void BGFXAdapter::destroy(bgfx::FrameBufferHandle h)
{
    // Whether attachments are also destroyed is fixed when the framebuffer
    // is created. Borrowed framebuffers use destroyTextures=false, while
    // owned render-target framebuffers release their attachments here.
    // Invalid handles and post-shutdown calls remain no-ops.
    if (_initialized && bgfx::isValid(h)) {
        bgfx::destroy(h);
    }
}

// R5+ (Pass-side backfill, 2026-07-20) — 9 thin wrappers around bgfx
// so RenderPass implementations never directly call bgfx::*. Each is
// one line today and one line tomorrow if bgfx changes its API.
// The wrappers also let us add per-Pass guardrails in future (logging,
// perf counters, leak detection) without touching every Pass.

bool BGFXAdapter::bindParticleBatch(const ParticleDrawData& batch)
{
    if (!_initialized || batch.vertices.empty() || batch.indices.empty()
        || batch.vertices.size() > 65532 || batch.indices.size() > 98298) return false;
    for (uint16_t index : batch.indices) if (index >= batch.vertices.size()) return false;
    bgfx::VertexLayout layout;
    layout.begin().add(bgfx::Attrib::Position,3,bgfx::AttribType::Float)
        .add(bgfx::Attrib::TexCoord0,2,bgfx::AttribType::Float)
        .add(bgfx::Attrib::Color0,4,bgfx::AttribType::Float).end();
    const auto nv=static_cast<uint32_t>(batch.vertices.size());
    const auto ni=static_cast<uint32_t>(batch.indices.size());
    if (layout.getStride()!=sizeof(ParticleVertex)
        || bgfx::getAvailTransientVertexBuffer(nv,layout)<nv
        || bgfx::getAvailTransientIndexBuffer(ni)<ni) return false;
    bgfx::TransientVertexBuffer vb; bgfx::TransientIndexBuffer ib;
    bgfx::allocTransientVertexBuffer(&vb,nv,layout);
    bgfx::allocTransientIndexBuffer(&ib,ni);
    std::memcpy(vb.data,batch.vertices.data(),nv*sizeof(ParticleVertex));
    std::memcpy(ib.data,batch.indices.data(),ni*sizeof(uint16_t));
    bgfx::setVertexBuffer(0,&vb); bgfx::setIndexBuffer(&ib);
    return true;
}
void BGFXAdapter::setState(uint64_t state)
{
    bgfx::setState(state);
}

void BGFXAdapter::setDrawScissor(uint16_t x,uint16_t y,uint16_t w,uint16_t h)
{
    if (_initialized && !isNoopBackend()) bgfx::setScissor(x,y,w,h);
}
void BGFXAdapter::resetDrawScissor()
{
    if (_initialized && !isNoopBackend()) bgfx::setScissor(UINT16_MAX);
}

void BGFXAdapter::setTransformIdentity()
{
    bgfx::setTransform(nullptr);
}

// P6.5 (§6 Pass-side backfill, 2026-07-22) — preset state
// combinations. Each preset is a pure passthrough to bgfx::setState
// with the same bit combination the pre-P6.5 Pass code spelled
// inline (verified line-by-line against the inline state expressions
// at ForwardOpaquePass.cpp:184-186 / TransparentPass.cpp:26-30 /
// PostProcessPass.cpp:219-220 / ShadowPass casterDrawState).
void BGFXAdapter::setStateOpaque()
{
    bgfx::setState(BGFX_STATE_WRITE_RGB
                 | BGFX_STATE_WRITE_A
                 | BGFX_STATE_WRITE_Z
                 | BGFX_STATE_DEPTH_TEST_LESS
                 | kCullBackFaces);
}

void BGFXAdapter::setStateAlphaBlend(bool lineList)
{
    setStateAlphaBlend(lineList, false);
}

void BGFXAdapter::setStateAlphaBlend(bool lineList, bool doubleSided)
{
    uint64_t state = BGFX_STATE_WRITE_RGB
                   | BGFX_STATE_WRITE_A
                   | BGFX_STATE_BLEND_ALPHA
                   | BGFX_STATE_DEPTH_TEST_LESS;
    if (!doubleSided) state |= kCullBackFaces;
    if (lineList) state |= BGFX_STATE_PT_LINES;
    bgfx::setState(state);
}

void BGFXAdapter::setStateDepthTestAlways()
{
    bgfx::setState(BGFX_STATE_WRITE_RGB
                 | BGFX_STATE_WRITE_A
                 | BGFX_STATE_DEPTH_TEST_ALWAYS);
}

void BGFXAdapter::setStateDepthOnlyWrite()
{
    // Shadow caster depth write — same bits as
    // ShadowMapResources::casterDrawState() (PR-F1' shipped).
    bgfx::setState(BGFX_STATE_WRITE_Z
                 | BGFX_STATE_DEPTH_TEST_LESS);
}

void BGFXAdapter::setStateOpaqueLEQUAL(bool doubleSided, bool reverseWinding,
                                       bool lineList)
{
    // §P3 M11 (2026-08-24) — same bits as the inline LEQUAL block
    // GBufferPass used to assemble. Coincident-overlay tie-breaking
    // (face/eye/mouth, garment/trim) needs LEQUAL so the later
    // source submesh deterministically replaces an equal-depth
    // earlier surface; LESS makes the base surface win forever.
    uint64_t state = BGFX_STATE_WRITE_RGB
                   | BGFX_STATE_WRITE_A
                   | BGFX_STATE_WRITE_Z
                   | BGFX_STATE_DEPTH_TEST_LEQUAL;
    if (!doubleSided) {
        state |= reverseWinding ? kCullFrontFaces : kCullBackFaces;
    }
    if (lineList) state |= BGFX_STATE_PT_LINES;
    bgfx::setState(state);
}

void BGFXAdapter::setStateColorLEQUAL(bool doubleSided, bool reverseWinding)
{
    uint64_t state = BGFX_STATE_WRITE_RGB
                   | BGFX_STATE_WRITE_A
                   | BGFX_STATE_DEPTH_TEST_LEQUAL;
    if (!doubleSided) {
        state |= reverseWinding ? kCullFrontFaces : kCullBackFaces;
    }
    bgfx::setState(state);
}

void BGFXAdapter::setStateOverlayDepthWrite()
{
    bgfx::setState(BGFX_STATE_WRITE_RGB
                 | BGFX_STATE_WRITE_A
                 | BGFX_STATE_WRITE_Z
                 | BGFX_STATE_DEPTH_TEST_LESS);
}

void BGFXAdapter::setStateOutlineHull()
{
    // Cull front faces — mirror the normal kCullBackFaces state.
    // Inverted hull: only expanded back faces contribute.
    //
    // With the standard near=0/far=1 depth convention, expanded back faces
    // are farther than the selected surface in its interior (fail LESS) but
    // nearer than background around the silhouette (pass LESS).
    bgfx::setState(BGFX_STATE_WRITE_RGB
                 | BGFX_STATE_WRITE_A
                 | BGFX_STATE_DEPTH_TEST_LESS
                 | kCullFrontFaces);
}

bgfx::FrameBufferHandle BGFXAdapter::createBorrowedColorDepthFrameBuffer(
    bgfx::TextureHandle color,
    bgfx::TextureHandle depth)
{
    if (!_initialized || !bgfx::isValid(color) || !bgfx::isValid(depth)) {
        return BGFX_INVALID_HANDLE;
    }
    // Attachment::init marks depth formats correctly. The raw
    // TextureHandle* overload can mis-classify a shared D24S8 as a
    // color slot on some backends, which drops depth testing and
    // makes inverted-hull selection look like a solid orange shell.
    bgfx::Attachment attachment[2];
    attachment[0].init(color);
    attachment[1].init(depth);
    return bgfx::createFrameBuffer(2, attachment, /*destroyTextures=*/false);
}

bgfx::FrameBufferHandle BGFXAdapter::createBorrowedColorFrameBuffer(
    bgfx::TextureHandle color)
{
    if (!_initialized || !bgfx::isValid(color)) {
        return BGFX_INVALID_HANDLE;
    }
    bgfx::Attachment attachment;
    attachment.init(color);
    return bgfx::createFrameBuffer(1, &attachment, /*destroyTextures=*/false);
}

bgfx::FrameBufferHandle BGFXAdapter::createBackbufferWithBorrowedDepthFrameBuffer(
    bgfx::TextureHandle depth)
{
    if (!_initialized || !bgfx::isValid(depth)) {
        return BGFX_INVALID_HANDLE;
    }
    bgfx::Attachment attachment;
    attachment.init(depth);
    return bgfx::createFrameBuffer(1, &attachment, /*destroyTextures=*/false);
}

bgfx::VertexLayout BGFXAdapter::vertexLayoutPosUv()
{
    // PostProcessPass fullscreen triangle — Position 2 floats +
    // TexCoord0 2 floats (matches the FullscreenVertex POD stride
    // and the Phoskia VS UV rebuild from pos.xy). Returning a fresh
    // layout each call is intentional: bgfx::VertexLayout is a
    // tiny POD (~32 bytes) and PostProcessPass caches it locally
    // via ensureFullscreenQuad(); no leak risk.
    bgfx::VertexLayout layout;
    layout.begin()
        .add(bgfx::Attrib::Position,  2, bgfx::AttribType::Float)
        .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
        .end();
    return layout;
}

bgfx::VertexLayout BGFXAdapter::vertexLayoutPosColor()
{
    bgfx::VertexLayout layout;
    layout.begin()
        .add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float)
        .add(bgfx::Attrib::Color0, 4, bgfx::AttribType::Uint8, true)
        .end();
    return layout;
}

bgfx::VertexLayout BGFXAdapter::vertexLayoutPosScreenOffsetColor()
{
    bgfx::VertexLayout layout;
    layout.begin()
        .add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float)
        .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
        .add(bgfx::Attrib::Color0, 4, bgfx::AttribType::Uint8, true)
        .end();
    return layout;
}

void BGFXAdapter::touch(uint8_t viewId)
{
    if (!_initialized) {
        return;
    }
    bgfx::touch(viewId);
}

bool BGFXAdapter::capsHomogeneousDepth() const noexcept
{
    if (!_initialized) {
        return false;
    }
    const bgfx::Caps* caps = bgfx::getCaps();
    return caps != nullptr && caps->homogeneousDepth;
}

bool BGFXAdapter::capsOriginBottomLeft() const noexcept
{
    if (!_initialized) {
        return false;
    }
    const bgfx::Caps* caps = bgfx::getCaps();
    return caps != nullptr && caps->originBottomLeft;
}

bool BGFXAdapter::capsTextureBlit() const noexcept
{
    if (!_initialized) {
        return false;
    }
    const bgfx::Caps* caps = bgfx::getCaps();
    return caps != nullptr && (caps->supported & BGFX_CAPS_TEXTURE_BLIT) != 0;
}

bool BGFXAdapter::capsTextureReadBack() const noexcept
{
    // §P1 M3 (2026-08-24) — inline the caps check. The previous body
    // forwarded to supportsTextureReadBack(), which did a fresh
    // bgfx::getCaps() (each call walks bgfx internal state). On a
    // per-pass submit this doubled the cost for no benefit.
    if (!_initialized) {
        return false;
    }
    const bgfx::Caps* caps = bgfx::getCaps();
    return caps != nullptr && (caps->supported & BGFX_CAPS_TEXTURE_READ_BACK) != 0;
}

// §P4 H1 (2026-08-24) — return the cached bgfx::RendererType
// recorded at init time. Shadows consumed this via bgfx::getCaps()
// directly until H1 closed the cutsheet red line. The Count
// sentinel from `bgfx_life::liveType()` is returned for an
// uninitialized adapter (matches the prior "999u" fallback).
uint32_t BGFXAdapter::capsRendererType() const noexcept
{
    return static_cast<uint32_t>(bgfx_life::liveType());
}

void BGFXAdapter::setViewClearRaw(uint8_t viewId, uint16_t flags,
                                  uint32_t rgba, float depth, uint8_t stencil)
{
    bgfx::setViewClear(viewId, flags, rgba, depth, stencil);
}

void BGFXAdapter::setPaletteColor(uint8_t index, float r, float g, float b, float a)
{
    if (!_initialized) {
        return;
    }
    bgfx::setPaletteColor(index, r, g, b, a);
}

void BGFXAdapter::setViewClearPalette(uint8_t viewId, uint16_t flags,
                                      uint8_t paletteIndex, float depth,
                                      uint8_t stencil)
{
    if (!_initialized) {
        return;
    }
    // Palette overload sets BGFX_CLEAR_COLOR_USE_PALETTE internally when
    // attachment indices are not UINT8_MAX (see bgfx_p.h Clear ctor).
    bgfx::setViewClear(viewId, flags, depth, stencil,
                       paletteIndex, paletteIndex, paletteIndex, paletteIndex,
                       paletteIndex, paletteIndex, paletteIndex, paletteIndex);
}

void BGFXAdapter::setViewClearDepthOnly(uint8_t viewId, float depth)
{
    // R5+ — convenience for depth-only FBOs (ShadowPass). Clears the
    // depth attachment; color RGBA / stencil left at defaults (bgfx
    // ignores them when the FBO has no color/stencil attachments).
    bgfx::setViewClear(viewId,
                       BGFX_CLEAR_DEPTH,
                       /*rgba=*/0x00000000,
                       /*depth=*/depth,
                       /*stencil=*/0);
}

void BGFXAdapter::submit(uint8_t viewId,
                          bgfx::ProgramHandle program,
                          uint32_t depth, uint8_t flags)
{
    // bgfx::submit returns void on this version (caller observes
    // the draw-call count via the bgfx stats callback, not via the
    // submit return). Passes that want draw counts must read the
    // adapter-side counter (BGFXAdapter::lastDrawCalls) when bgfx
    // exposes that — for now this is a pure proxy.
    bgfx::submit(viewId, program, depth, flags);
}

bool BGFXAdapter::isValid(bgfx::VertexBufferHandle h) { return bgfx::isValid(h); }
bool BGFXAdapter::isValid(bgfx::DynamicVertexBufferHandle h) { return bgfx::isValid(h); }
bool BGFXAdapter::isValid(bgfx::IndexBufferHandle  h) { return bgfx::isValid(h); }
bool BGFXAdapter::isValid(bgfx::TextureHandle     h) { return bgfx::isValid(h); }
bool BGFXAdapter::isValid(bgfx::FrameBufferHandle h) { return bgfx::isValid(h); }

bgfx::TextureHandle BGFXAdapter::getFboAttachment(bgfx::FrameBufferHandle fb,
                                                   uint8_t attachment)
{
    // R5+ (Pass-side backfill) — borrowed accessor, matching the
    // bgfx contract that the returned TextureHandle is owned by the
    // FBO and does NOT need destroy(). Reject an invalid FBO before bgfx;
    // uninitialized adapters also return an invalid handle (callers are
    // trained to check before sampling, so the headless test path
    // degrades to "skip the sampler bind").
    if (!_initialized || !bgfx::isValid(fb)) {
        return BGFX_INVALID_HANDLE;
    }
    return bgfx::getTexture(fb, attachment);
}

bool BGFXAdapter::blitTexture(uint8_t viewId,
                              bgfx::TextureHandle dst,
                              bgfx::TextureHandle src,
                              uint16_t width,
                              uint16_t height)
{
    if (!_initialized || !bgfx::isValid(dst) || !bgfx::isValid(src)) {
        return false;
    }
    const bgfx::Caps* caps = bgfx::getCaps();
    if (caps == nullptr || (caps->supported & BGFX_CAPS_TEXTURE_BLIT) == 0) {
        return false;
    }
    bgfx::blit(viewId, dst, 0, 0, src, 0, 0, width, height);
    return true;
}

bool BGFXAdapter::blitTextureRegion(uint8_t viewId,
                                      bgfx::TextureHandle dst,
                                      uint16_t dstX,
                                      uint16_t dstY,
                                      bgfx::TextureHandle src,
                                      uint16_t srcX,
                                      uint16_t srcY,
                                      uint16_t width,
                                      uint16_t height)
{
    if (!_initialized || !bgfx::isValid(dst) || !bgfx::isValid(src)) {
        return false;
    }
    const bgfx::Caps* caps = bgfx::getCaps();
    if (caps == nullptr || (caps->supported & BGFX_CAPS_TEXTURE_BLIT) == 0) {
        return false;
    }
    bgfx::blit(viewId, dst, dstX, dstY, src, srcX, srcY, width, height);
    return true;
}

bgfx::TextureHandle BGFXAdapter::createBlitDstTexture2D(uint16_t width, uint16_t height)
{
    if (!_initialized || !textureExtentValid(width,height)) {
        return BGFX_INVALID_HANDLE;
    }
    const uint64_t flags = BGFX_TEXTURE_BLIT_DST
                         | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP
                         | BGFX_SAMPLER_MIN_POINT | BGFX_SAMPLER_MAG_POINT;
    if (!textureRequestValid(width,height,bgfx::TextureFormat::RGBA8,flags)) {
        return BGFX_INVALID_HANDLE;
    }
    return bgfx::createTexture2D(width, height, false, 1,
                                 bgfx::TextureFormat::RGBA8, flags, nullptr);
}

bgfx::TextureHandle BGFXAdapter::createReadbackTexture2D(uint16_t width, uint16_t height)
{
    if (!_initialized || !textureExtentValid(width,height) || !supportsTextureReadBack())
        return BGFX_INVALID_HANDLE;
    const uint64_t flags = BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK;
    if (!textureRequestValid(width,height,bgfx::TextureFormat::RGBA8,flags))
        return BGFX_INVALID_HANDLE;
    return bgfx::createTexture2D(width,height,false,1,bgfx::TextureFormat::RGBA8,flags,nullptr);
}

bool BGFXAdapter::supportsTextureReadBack() const noexcept
{
    if (!_initialized) {
        return false;
    }
    const bgfx::Caps* caps = bgfx::getCaps();
    return caps != nullptr && (caps->supported & BGFX_CAPS_TEXTURE_READ_BACK) != 0;
}

bool BGFXAdapter::requestTextureReadback(bgfx::TextureHandle tex,
                                         void* rgba8Out,
                                         uint32_t& outReadyFrame) const
{
    if (!_initialized || rgba8Out == nullptr || !supportsTextureReadBack()
        || !bgfx::isValid(tex)) {
        return false;
    }
    outReadyFrame = bgfx::readTexture(tex, rgba8Out, 0);
    return true;
}

bgfx::TextureHandle BGFXAdapter::getWhiteFallbackTexture()
{
    if (!_initialized) {
        return BGFX_INVALID_HANDLE;
    }
    std::lock_guard<std::mutex> lock(_fallbackInitMutex);
    if (bgfx::isValid(_litShadowFallback)) {
        return _litShadowFallback;
    }
    // R=1 so step(refDepth - bias, occluder) → 1 (fully lit) for any
    // reasonable refDepth in [0,1].
    const uint8_t pixel[4] = {255, 255, 255, 255};
    const bgfx::Memory* mem = bgfx::copy(pixel, sizeof(pixel));
    _litShadowFallback = bgfx::createTexture2D(
        1, 1, false, 1, bgfx::TextureFormat::RGBA8,
        BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP
            | BGFX_SAMPLER_MIN_POINT | BGFX_SAMPLER_MAG_POINT,
        mem);
    return _litShadowFallback;
}

bgfx::TextureHandle BGFXAdapter::getLitShadowFallbackTexture()
{
    return getWhiteFallbackTexture();
}

bgfx::TextureHandle BGFXAdapter::getFlatNormalFallbackTexture()
{
    if (!_initialized) {
        return BGFX_INVALID_HANDLE;
    }
    std::lock_guard<std::mutex> lock(_fallbackInitMutex);
    if (bgfx::isValid(_flatNormalFallback)) {
        return _flatNormalFallback;
    }
    const uint8_t pixel[4] = {128, 128, 255, 255};
    const bgfx::Memory* mem = bgfx::copy(pixel, sizeof(pixel));
    _flatNormalFallback = bgfx::createTexture2D(
        1, 1, false, 1, bgfx::TextureFormat::RGBA8,
        BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP
            | BGFX_SAMPLER_MIN_POINT | BGFX_SAMPLER_MAG_POINT,
        mem);
    return _flatNormalFallback;
}

} // namespace ayt::render::detail
