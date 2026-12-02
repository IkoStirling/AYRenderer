#include "AYRenderer/RendererSubSystem.h"

#include "AYRenderer/F1DiagFlags.h"
#include "AYRenderer/UIRenderBackend.h"

#include <AYGameLoop/SubSystemRegistry.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cmath>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include <stdexcept>



namespace ayt::render

{



namespace {



void*    g_bootstrapWindow = nullptr;

uint32_t g_bootstrapWidth  = 1280;

uint32_t g_bootstrapHeight = 720;

uint16_t g_bootstrapViewportX = 0;

uint16_t g_bootstrapViewportY = 0;

uint16_t g_bootstrapViewportW = 1280;

uint16_t g_bootstrapViewportH = 720;

std::string g_bootstrapShaderDumpDir;

std::string g_bootstrapShaderCacheDir;

Backend g_bootstrapBackend = Backend::Auto;

WindowProvider g_windowProvider;

struct OwnedSceneBuilder {
    std::uint64_t registrationId = 0;
    const void* owner = nullptr;
    SceneBuildCallback callback;
};

std::mutex g_sceneBuilderMutex;
std::uint64_t g_nextSceneBuilderRegistrationId = 1;
std::unordered_map<RendererSubSystem*, std::vector<OwnedSceneBuilder>>
    g_sceneBuilders;

struct MatrixCameraOverride {
    ayt::math::Float4x4 view = ayt::math::Float4x4::identity();
    ayt::math::Float4x4 projection = ayt::math::Float4x4::identity();
    ayt::math::FVector3 position{};
};

struct OverlayCameraOverride {
    ayt::math::Float4x4 view = ayt::math::Float4x4::identity();
    ayt::math::Float4x4 projection = ayt::math::Float4x4::identity();
    uint32_t layerMask = 0xFFFFFFFFu;
};

std::mutex g_cameraOverrideMutex;
std::unordered_map<RendererSubSystem*, MatrixCameraOverride>
    g_matrixCameraOverrides;
std::unordered_map<RendererSubSystem*, OverlayCameraOverride>
    g_overlayCameraOverrides;
std::unordered_map<RendererSubSystem*, SceneVisibilityFilter>
    g_sceneVisibilityFilters;

struct OwnedCameraProvider {
    uint64_t registrationId;
    const void* owner;
    SceneCameraProvider callback;
};
struct SceneCameraProviders {
    std::vector<OwnedCameraProvider> providers;
    struct History { uint64_t activeIdentity = 0, cutGeneration = 0; };
    std::unordered_map<int32_t, History> histories;
};
std::unordered_map<RendererSubSystem*, SceneCameraProviders> g_sceneCameras;
uint64_t g_nextCameraProviderId = 1;

bool viewportFitsBackbuffer(const CameraViewportDesc& view,
                            uint32_t width, uint32_t height)
{
    return view.output.id || (uint32_t(view.x) + view.width <= width
                          && uint32_t(view.y) + view.height <= height);
}

bool validSceneCamera(const SceneCamera3D& camera)
{
    if (!camera.identity || !std::isfinite(camera.position.x)
        || !std::isfinite(camera.position.y) || !std::isfinite(camera.position.z)) return false;
    for (int i = 0; i < 16; ++i)
        if (!std::isfinite(camera.view.ptr()[i]) || !std::isfinite(camera.projection.ptr()[i]))
            return false;
    return true;
}

bool sceneBuilderIsRegistered(RendererSubSystem* renderer,
                              std::uint64_t registrationId)
{
    std::lock_guard<std::mutex> lock(g_sceneBuilderMutex);
    const auto rendererIt = g_sceneBuilders.find(renderer);
    if (rendererIt == g_sceneBuilders.end()) return false;
    return std::any_of(rendererIt->second.begin(), rendererIt->second.end(),
                       [registrationId](const OwnedSceneBuilder& entry) {
                           return entry.registrationId == registrationId;
                       });
}

void dispatchSceneBuilders(RendererSubSystem* renderer, RenderScene& scene)
{
    // Snapshot under the lock and invoke outside it. Revalidate each stable
    // registration id immediately before invocation: an earlier callback may
    // trigger a scene transition and unregister a World whose later callbacks
    // are already present in this snapshot.
    std::vector<OwnedSceneBuilder> callbacks;
    {
        std::lock_guard<std::mutex> lock(g_sceneBuilderMutex);
        const auto it = g_sceneBuilders.find(renderer);
        if (it == g_sceneBuilders.end()) return;
        callbacks.reserve(it->second.size());
        for (const OwnedSceneBuilder& entry : it->second) {
            if (entry.callback) callbacks.push_back(entry);
        }
    }
    for (const OwnedSceneBuilder& entry : callbacks) {
        if (!sceneBuilderIsRegistered(renderer, entry.registrationId)) {
            continue;
        }
        entry.callback(scene);
    }
}

void clearAllSceneBuilders(RendererSubSystem* renderer)
{
    std::lock_guard<std::mutex> lock(g_sceneBuilderMutex);
    g_sceneBuilders.erase(renderer);
}

void clearAllCameraOverrides(RendererSubSystem* renderer)
{
    std::lock_guard<std::mutex> lock(g_cameraOverrideMutex);
    g_matrixCameraOverrides.erase(renderer);
    g_overlayCameraOverrides.erase(renderer);
    g_sceneVisibilityFilters.erase(renderer);
    g_sceneCameras.erase(renderer);
}



} // namespace



void RendererSubSystem::setBootstrapWindow(void* nativeWindowHandle, uint32_t width,

                                           uint32_t height)

{

    g_bootstrapWindow = nativeWindowHandle;

    g_bootstrapWidth  = width;

    g_bootstrapHeight = height;

}



void RendererSubSystem::setWindowProvider(WindowProvider provider)

{

    g_windowProvider = std::move(provider);

}



void RendererSubSystem::setBootstrapViewport(uint16_t x, uint16_t y, uint16_t width,

                                             uint16_t height)

{

    g_bootstrapViewportX = x;

    g_bootstrapViewportY = y;

    g_bootstrapViewportW = width;

    g_bootstrapViewportH = height;

}



void RendererSubSystem::setBootstrapBackend(Backend backend)

{

    g_bootstrapBackend = backend;

}



void RendererSubSystem::setBootstrapShaderDumpDirectory(const std::string& dir)

{

    g_bootstrapShaderDumpDir = dir;

}



void RendererSubSystem::setBootstrapShaderCacheDirectory(const std::string& dir)

{

    g_bootstrapShaderCacheDir = dir;

}



const ayt::game::SubSystemDescriptor& RendererSubSystem::getDescriptor() const

{

    static ayt::game::SubSystemDescriptor desc = {

        .name         = "Renderer",

        .dependencies = {"Entity", "Device"},

        .basePriority = 100,

        .timeType     = ayt::game::SubSystemDescriptor::TimeType::Scaled,
        .phases       = ayt::game::phaseBit(ayt::game::FramePhase::Presentation),
        .clock        = ayt::game::ClockDomain::Unscaled,
        .initializeAfter = {},
        .runsAfter    = {},
        .phasePriority = 100,
        .reads        = {},
        .writes       = {"Presentation.RenderPacket"},

    };

    return desc;

}



bool RendererSubSystem::initialize()

{

    // Prefer a window provider (e.g. AYDevice's DeviceSubSystem) when set;
    // otherwise fall back to the static bootstrap window (editor / demos).

    void*    providedHandle = nullptr;

    uint32_t providedWidth  = 0;

    uint32_t providedHeight = 0;

    if (g_windowProvider && g_windowProvider(providedHandle, providedWidth, providedHeight)

        && providedHandle != nullptr) {

        _windowHandle = providedHandle;

        _width        = providedWidth;

        _height       = providedHeight;

        // Default the viewport to the full provided window (client builds have
        // no separate viewport panel like the editor does).

        _viewportX    = 0;

        _viewportY    = 0;

        _viewportW    = static_cast<uint16_t>(providedWidth);

        _viewportH    = static_cast<uint16_t>(providedHeight);

    } else {

        _windowHandle = g_bootstrapWindow;

        _width        = g_bootstrapWidth;

        _height       = g_bootstrapHeight;

        _viewportX    = g_bootstrapViewportX;

        _viewportY    = g_bootstrapViewportY;

        _viewportW    = g_bootstrapViewportW;

        _viewportH    = g_bootstrapViewportH;

    }



    if (_windowHandle == nullptr) {

        std::fprintf(stderr, "[RendererSubSystem] bootstrap window not set\n");

        return false;

    }



    if (_viewportW < 32 || _viewportH < 32) {

        std::fprintf(stderr, "[RendererSubSystem] viewport too small (%ux%u)\n",

                     static_cast<unsigned>(_viewportW),

                     static_cast<unsigned>(_viewportH));

        return false;

    }



    InitDesc desc;

    desc.windowHandle       = _windowHandle;

    desc.width              = _width;

    desc.height             = _height;

    desc.vsync              = true;

    desc.backend            = g_bootstrapBackend;

    desc.enableDebugOverlay  = false;



    if (!_renderer.initialize(desc)) {

        std::fprintf(stderr, "[RendererSubSystem] renderer initialize failed\n");

        return false;

    }



    _renderer.setViewportRect(_viewportX, _viewportY, _viewportW, _viewportH);



    if (!g_bootstrapShaderCacheDir.empty()) {

        _renderer.setShaderCacheDirectory(g_bootstrapShaderCacheDir);

        std::fprintf(stderr, "[RendererSubSystem] shader cache dir: %s\n",

                     g_bootstrapShaderCacheDir.c_str());

    }



    if (!g_bootstrapShaderDumpDir.empty()) {

        _renderer.setShaderIntermediateDumpDirectory(g_bootstrapShaderDumpDir);

        std::fprintf(stderr, "[RendererSubSystem] shader dump dir: %s\n",

                     g_bootstrapShaderDumpDir.c_str());

    }



    _renderer.setDirectionalLight(ayt::math::FVector3(0.35f, -0.85f, -0.4f),

                                  ayt::math::FVector3(1.35f, 1.28f, 1.15f));



    auto& loop = ayt::game::GameLoop::instance();

    loop.setRenderThreadEnabled(false);

    loop.setRenderCallback([this]() { renderFrame(); });

    // INT-04 (2026-07-20): subscribe WindowResizeEvent on the EventBus. The
    // handler runs on the main thread (Phase 4 contract: emit/pump are
    // main-thread-only). DeviceSubSystem (INT-03) posts resize deltas; the
    // pump() call in GameLoop::tickOnceFrame() flushes them into this
    // listener before our update() runs.
    _events.subscribe<ayt::event::WindowResizeEvent>(
        [this](const ayt::event::WindowResizeEvent& e) {
            this->onWindowResize(e);
        });



    _ready = true;

    // Scene builders may run during update(), before the first render callback.
    // Seed the real camera now so perspective visibility never sees identity.
    syncMainCamera();

    std::fprintf(stderr, "[RendererSubSystem] initialized client %ux%u viewport (%u,%u %ux%u)\n",

                 _width, _height,

                 static_cast<unsigned>(_viewportX), static_cast<unsigned>(_viewportY),

                 static_cast<unsigned>(_viewportW), static_cast<unsigned>(_viewportH));

    return true;

}



void RendererSubSystem::update(float /*deltaTime*/)

{
    if (_mainPresentation) return;
    if (!_cameraViewports.empty()) {
        buildCameraViewPackets();
        _scenePacketValid.store(true,std::memory_order_release);
        return;
    }
    // Billboard extraction needs the camera for this presentation frame.
    syncMainCamera();
    // Presentation copies pointer-backed CPU data at add() on the main
    // thread. GPU streams still require the existing synchronous lifetime.
    // No concurrent backend/UI ownership is implied by the packet-valid flag.
    _scene.clear();
    if (_sceneBuilder) {
        _sceneBuilder(_scene);
    }
    applySceneCameraOverrides(_scene);
    auto& loop = ayt::game::GameLoop::instance();
    _scenePacketFrame = loop.getFrameCount();
    _scenePacketInterpolationAlpha = loop.getInterpolationFactor();
    _scenePacketValid.store(true, std::memory_order_release);
}



void RendererSubSystem::fixedUpdate(float /*fixedDeltaTime*/)

{

}



void RendererSubSystem::shutdown()

{
    clearMainPresentationForOwner(_mainPresentationOwner);
    _viewPackets.clear();
    _cameraViewports.clear();

    clearAllSceneBuilders(this);
    clearAllCameraOverrides(this);

    if (_ready) {

        auto& loop = ayt::game::GameLoop::instance();

        loop.setRenderCallback({});

        _sceneBuilder = nullptr;

        _scenePacketValid.store(false, std::memory_order_release);

        _renderer.shutdown();

        _ready = false;

    }

    // INT-04: release the WindowResize subscription BEFORE the renderer
    // teardown finishes. Phase 4 lesson: explicit disconnect(), never dtor
    // touches the bus.
    _events.disconnect();

    std::fprintf(stderr, "[RendererSubSystem] shutdown\n");

}



void RendererSubSystem::setClientSize(uint32_t width, uint32_t height)

{

    if (_width != width || _height != height) {
        _scenePacketValid.store(false, std::memory_order_release);
    }
    _width  = width;

    _height = height;

    if (_ready) {

        _renderer.resize(width, height);

    }

}



void RendererSubSystem::setViewportRect(uint16_t x, uint16_t y, uint16_t width, uint16_t height)

{

    _viewportX = x;

    _viewportY = y;

    _viewportW = width;

    _viewportH = height;

    if (_ready) {

        _renderer.setViewportRect(x, y, width, height);

        syncMainCamera();

    }

}



void RendererSubSystem::setMainPresentationForOwner(const void* owner, MainPresentationCallback callback)
{
    if (_insideMainPresentation || !owner || !callback) return;
    if (_mainPresentationOwner != owner) {
        clearMainPresentationForOwner(_mainPresentationOwner);
        _presentationViewportX=_viewportX;_presentationViewportY=_viewportY;
        _presentationViewportW=_viewportW;_presentationViewportH=_viewportH;
        _mainPresentationOwner = owner;
    }
    _mainPresentation = std::move(callback);
    _scenePacketValid.store(false, std::memory_order_release);
}
void RendererSubSystem::clearMainPresentationForOwner(const void* owner)
{
    if (_insideMainPresentation || !owner || owner != _mainPresentationOwner) return;
    _mainPresentation = {};
    _mainPresentationOwner = nullptr;
    _scene.clear();
    _scenePacketValid.store(false, std::memory_order_release);
    _renderer.endMainPresentation();
    setViewportRect(_presentationViewportX,_presentationViewportY,_presentationViewportW,_presentationViewportH);
}

void RendererSubSystem::setSceneBuilder(SceneBuildCallback callback)
{
    if (!callback) return;
    _scenePacketValid.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(g_sceneBuilderMutex);
        g_sceneBuilders[this].push_back(
            {g_nextSceneBuilderRegistrationId++, nullptr, std::move(callback)});
    }
    _sceneBuilder = [this](RenderScene& scene) {
        dispatchSceneBuilders(this, scene);
    };
}

void RendererSubSystem::addSceneBuilderForOwner(
    const void* owner, SceneBuildCallback callback)
{
    if (owner == nullptr || !callback) return;
    _scenePacketValid.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(g_sceneBuilderMutex);
        g_sceneBuilders[this].push_back(
            {g_nextSceneBuilderRegistrationId++, owner, std::move(callback)});
    }
    _sceneBuilder = [this](RenderScene& scene) {
        dispatchSceneBuilders(this, scene);
    };
}

void RendererSubSystem::clearSceneBuildersForOwner(const void* owner)
{
    if (owner == nullptr) return;
    _scenePacketValid.store(false, std::memory_order_release);
    bool removedCamera = false;
    {
        std::lock_guard<std::mutex> lock(g_cameraOverrideMutex);
        auto found = g_sceneCameras.find(this);
        if (found != g_sceneCameras.end())
            removedCamera = std::erase_if(found->second.providers,
                [owner](const OwnedCameraProvider& entry) { return entry.owner == owner; }) != 0;
    }
    if (removedCamera) _renderer.notifyCameraCut();
    std::lock_guard<std::mutex> lock(g_sceneBuilderMutex);
    auto it = g_sceneBuilders.find(this);
    if (it == g_sceneBuilders.end()) return;
    std::erase_if(it->second, [owner](const OwnedSceneBuilder& entry) {
        return entry.owner == owner;
    });
    if (it->second.empty()) {
        g_sceneBuilders.erase(it);
    }
}

void RendererSubSystem::setSceneCameraProviderForOwner(
    const void* owner, SceneCameraProvider provider)
{
    if (!owner || !provider) return;
    _scenePacketValid.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(g_cameraOverrideMutex);
        auto& entries = g_sceneCameras[this].providers;
        std::erase_if(entries, [owner](const OwnedCameraProvider& e) { return e.owner == owner; });
        entries.push_back({g_nextCameraProviderId++, owner, std::move(provider)});
    }
    _renderer.notifyCameraCut();
}



Renderer& RendererSubSystem::renderer()

{

    return _renderer;

}



RenderScene& RendererSubSystem::renderScene()

{

    return _scene;

}



RendererSubSystem* RendererSubSystem::findRegistered()

{

    auto* system = ayt::game::SubSystemRegistry::instance().findSubSystem("Renderer");

    return dynamic_cast<RendererSubSystem*>(system);

}



void RendererSubSystem::setCameraLookAt(const ayt::math::FVector3& eye,
                                        const ayt::math::FVector3& at,
                                        const ayt::math::FVector3& up,
                                        float fovYDegrees)
{
    {
        std::lock_guard<std::mutex> lock(g_cameraOverrideMutex);
        g_matrixCameraOverrides.erase(this);
    }
    _camEye = eye;
    _camAt = at;
    _camUp = up;
    _camFovYDegrees = fovYDegrees;
    _cameraOverride = true;
    syncMainCamera();
}

void RendererSubSystem::setCameraMatrices(
    const ayt::math::Float4x4& view,
    const ayt::math::Float4x4& projection,
    const ayt::math::FVector3& position)
{
    {
        std::lock_guard<std::mutex> lock(g_cameraOverrideMutex);
        g_matrixCameraOverrides[this] = {view, projection, position};
    }
    _cameraOverride = true;
    syncMainCamera();
}

void RendererSubSystem::clearCameraOverride()
{
    {
        std::lock_guard<std::mutex> lock(g_cameraOverrideMutex);
        g_matrixCameraOverrides.erase(this);
    }
    _cameraOverride = false;
    syncMainCamera();
}

void RendererSubSystem::setOverlayCamera2DOverride(
    const ayt::math::Float4x4& view,
    const ayt::math::Float4x4& projection,
    uint32_t layerMask)
{
    std::lock_guard<std::mutex> lock(g_cameraOverrideMutex);
    g_overlayCameraOverrides[this] = {view, projection, layerMask};
    _scenePacketValid.store(false, std::memory_order_release);
}

void RendererSubSystem::clearOverlayCamera2DOverride()
{
    std::lock_guard<std::mutex> lock(g_cameraOverrideMutex);
    g_overlayCameraOverrides.erase(this);
    _scenePacketValid.store(false, std::memory_order_release);
}

bool RendererSubSystem::hasOverlayCamera2DOverride() const noexcept
{
    std::lock_guard<std::mutex> lock(g_cameraOverrideMutex);
    return g_overlayCameraOverrides.contains(
        const_cast<RendererSubSystem*>(this));
}

bool RendererSubSystem::overlayCamera2DOverride(OverlayCamera2D& output) const noexcept
{
    std::lock_guard<std::mutex> lock(g_cameraOverrideMutex);
    const auto found = g_overlayCameraOverrides.find(const_cast<RendererSubSystem*>(this));
    if (found == g_overlayCameraOverrides.end()) return false;
    output = {found->second.view, found->second.projection, found->second.layerMask, true};
    return true;
}

void RendererSubSystem::setSceneVisibilityFilter(
    const SceneVisibilityFilter& filter)
{
    std::lock_guard<std::mutex> lock(g_cameraOverrideMutex);
    g_sceneVisibilityFilters[this] = filter;
}

void RendererSubSystem::clearSceneVisibilityFilter()
{
    std::lock_guard<std::mutex> lock(g_cameraOverrideMutex);
    g_sceneVisibilityFilters.erase(this);
}

bool RendererSubSystem::hasSceneVisibilityFilter() const noexcept
{
    std::lock_guard<std::mutex> lock(g_cameraOverrideMutex);
    return g_sceneVisibilityFilters.contains(
        const_cast<RendererSubSystem*>(this));
}

void RendererSubSystem::syncMainCamera()
{
    if (!_renderer.isInitialized()) {
        return;
    }
    const uint16_t safeWidth = std::max<uint16_t>(_viewportW, 1u);
    const uint16_t safeHeight = std::max<uint16_t>(_viewportH, 1u);
    const float aspect = static_cast<float>(safeWidth)
                       / static_cast<float>(safeHeight);

    MatrixCameraOverride matrixOverride;
    SceneCamera3D sceneCamera;
    bool hasSceneCamera = false;
    const bool hostOverride = _cameraOverride && _activeViewportId == 0;
    if (!hostOverride) {
        std::vector<OwnedCameraProvider> providers;
        {
            std::lock_guard<std::mutex> lock(g_cameraOverrideMutex);
            providers = g_sceneCameras[this].providers;
        }
        for (const auto& provider : providers) {
            // A preceding provider may detach another World; do not invoke
            // a copied callback after its owner has been unregistered.
            bool registered = false;
            {
                std::lock_guard<std::mutex> lock(g_cameraOverrideMutex);
                const auto& live = g_sceneCameras[this].providers;
                registered = std::any_of(live.begin(), live.end(), [&](const auto& entry) {
                    return entry.registrationId == provider.registrationId;
                });
            }
            if (!registered) continue;
            SceneCamera3D candidate;
            if (provider.callback(candidate) && validSceneCamera(candidate)) {
                std::lock_guard<std::mutex> lock(g_cameraOverrideMutex);
                const auto& live = g_sceneCameras[this].providers;
                if (std::none_of(live.begin(), live.end(), [&](const auto& entry) {
                    return entry.registrationId == provider.registrationId;
                })) continue;
                sceneCamera = candidate;
                hasSceneCamera = true;
                break;
            }
        }
    }
    const uint64_t identity = hostOverride ? UINT64_MAX
        : (hasSceneCamera ? sceneCamera.identity : 0);
    const uint64_t generation = hasSceneCamera ? sceneCamera.cutGeneration : 0;
    bool cut = false;
    {
        std::lock_guard<std::mutex> lock(g_cameraOverrideMutex);
        auto& state = g_sceneCameras[this].histories[_activeViewportId];
        cut = state.activeIdentity != identity || state.cutGeneration != generation;
        state.activeIdentity = identity;
        state.cutGeneration = generation;
    }
    if (cut && _activeViewportId == 0) _renderer.notifyCameraCut();
    bool hasMatrixOverride = false;
    if (hostOverride) {
        std::lock_guard<std::mutex> lock(g_cameraOverrideMutex);
        if (const auto found = g_matrixCameraOverrides.find(this);
            found != g_matrixCameraOverrides.end()) {
            matrixOverride = found->second;
            hasMatrixOverride = true;
        }
    }
    if (hasMatrixOverride) {
        _renderer.setMainCamera(
            matrixOverride.view, matrixOverride.projection,
            matrixOverride.position);
    } else if (hostOverride) {
        _renderer.setMainCameraLookAtPerspective(
            _camEye, _camAt, _camUp,
            _camFovYDegrees, aspect, 0.1f, 100.0f);
    } else if (hasSceneCamera) {
        _renderer.setMainCamera(sceneCamera.view, sceneCamera.projection, sceneCamera.position);
    } else {
        // Default elevated 3/4 view (Editor freecam replaces via setCameraLookAt).
        _renderer.setMainCameraLookAtPerspective(
            ayt::math::FVector3(kDefaultEditorCameraEyeX,
                                kDefaultEditorCameraEyeY,
                                kDefaultEditorCameraEyeZ),
            ayt::math::FVector3(0.0f, 0.0f, 0.0f),
            ayt::math::FVector3(0.0f, 1.0f, 0.0f),
            50.0f, aspect, 0.1f, 100.0f);
    }
    _renderer.mainCameraMatrices(_currentCamera.view,_currentCamera.projection);
    _currentCamera.position = _renderer.mainCameraPosition();
    _currentCamera.identity = identity;
    _currentCamera.cutGeneration = generation;
    _currentCamera.layerMask = hasSceneCamera && !hostOverride ? sceneCamera.layerMask : 0xFFFFFFFFu;
    _currentCamera.spaceRegionId = hasSceneCamera && !hostOverride
        ? sceneCamera.spaceRegionId : 0;
}

bool RendererSubSystem::setCameraViewports(std::vector<CameraViewportDesc> viewports) {
    if (_extractingViews || viewports.size() > kMaximumCameraViews) return false;
    for (size_t i = 0; i < viewports.size(); ++i) {
        const auto& view = viewports[i];
        if (view.id < 0 || !view.width || !view.height) return false;
        if (!viewportFitsBackbuffer(view, _width, _height)) return false;
        if (view.output.id && (view.x || view.y || !_renderer.cameraOutputMatches(view.output,view.width,view.height))) return false;
        for (size_t previous = 0; previous < i; ++previous)
            if (viewports[previous].id == view.id || (view.output.id && viewports[previous].output.id == view.output.id)) return false;
    }
    _cameraViewports = std::move(viewports);
    _viewPackets.clear(); _scenePacketValid.store(false,std::memory_order_release);
    _renderer.notifyCameraCut();
    return true;
}

void RendererSubSystem::buildCameraViewPackets() {
    _extractingViews = true;
    const auto x = _viewportX, y = _viewportY, width = _viewportW, height = _viewportH;
    auto restore = [&] {
        _activeViewportId = 0; _viewportX = x; _viewportY = y; _viewportW = width; _viewportH = height;
        try { syncMainCamera(); } catch (...) { _extractingViews=false; throw; }
        _extractingViews = false;
    };
    std::vector<CameraViewPacket> packets;
    packets.reserve(_cameraViewports.size());
    try {
        for (const auto& viewport : _cameraViewports) {
            if (!viewportFitsBackbuffer(viewport, _width, _height)) continue;
            _activeViewportId = viewport.id;
            _viewportX = viewport.x; _viewportY = viewport.y; _viewportW = viewport.width; _viewportH = viewport.height;
            syncMainCamera();
            if (viewport.spaceRegionId) _currentCamera.spaceRegionId = viewport.spaceRegionId;
            CameraViewPacket packet;
            packet.viewport = viewport; packet.camera = _currentCamera;
            if (_sceneBuilder) _sceneBuilder(packet.scene);
            if (viewport.id == 0) applySceneCameraOverrides(packet.scene);
            packets.push_back(std::move(packet));
        }
    } catch (...) { restore(); throw; }
    restore();
    _viewPackets = std::move(packets);
}

void RendererSubSystem::applySceneCameraOverrides(RenderScene& scene)
{
    OverlayCameraOverride overlay;
    bool foundOverride = false;
    {
        std::lock_guard<std::mutex> lock(g_cameraOverrideMutex);
        if (const auto found = g_overlayCameraOverrides.find(this);
            found != g_overlayCameraOverrides.end()) {
            overlay = found->second;
            foundOverride = true;
        }
    }
    if (foundOverride) {
        scene.setOverlayCamera2D(
            overlay.view, overlay.projection, overlay.layerMask);
    }
}

void RendererSubSystem::renderScenePass()
{
    if (_mainPresentation) {
        _renderer.beginMainPresentation();
        _scene.clear();
        _insideMainPresentation=true;
        try {
            _mainPresentation(_renderer, _scene);
            _renderer.render(_scene);
        } catch (...) {
            _insideMainPresentation=false;
            clearMainPresentationForOwner(_mainPresentationOwner);
            throw;
        }
        _insideMainPresentation=false;
        _scenePacketValid.store(false, std::memory_order_release);
        return;
    }
    if (!_cameraViewports.empty()) {
        if (!_scenePacketValid.load(std::memory_order_acquire)) buildCameraViewPackets();
        std::vector<CameraRenderView> views;
        views.reserve(_viewPackets.size());
        for (const auto& packet : _viewPackets) {
            CameraRenderView view;
            view.id = uint32_t(packet.viewport.id); view.scene = &packet.scene;
            view.view = packet.camera.view; view.projection = packet.camera.projection; view.position = packet.camera.position;
            view.layerMask = packet.camera.layerMask;
            view.spaceRegionId = packet.viewport.spaceRegionId
                ? packet.viewport.spaceRegionId : packet.camera.spaceRegionId;
            view.x = packet.viewport.x; view.y = packet.viewport.y;
            view.width = packet.viewport.width; view.height = packet.viewport.height; view.output = packet.viewport.output;
            views.push_back(view);
        }
        const bool submitted = views.empty() || _renderer.renderViews(views);
        _scenePacketValid.store(false,std::memory_order_release);
        if (!submitted) throw std::runtime_error("Camera viewport batch has an invalid output or unsupported Forward draw domain");
        return;
    }
    syncMainCamera();

    // Non-GameLoop editor callers still get a packet on demand. In the staged
    // path update() has already populated it before submission.
    if (!_scenePacketValid.load(std::memory_order_acquire)) {
        _scene.clear();
        if (_sceneBuilder) _sceneBuilder(_scene);
        _scenePacketInterpolationAlpha =
            ayt::game::GameLoop::instance().getInterpolationFactor();
        _scenePacketFrame = ayt::game::GameLoop::instance().getFrameCount();
        _scenePacketValid.store(true, std::memory_order_release);
    }

    applySceneCameraOverrides(_scene);

    SceneVisibilityFilter visibility;
    bool hasVisibilityFilter = false;
    {
        std::lock_guard<std::mutex> lock(g_cameraOverrideMutex);
        if (const auto found = g_sceneVisibilityFilters.find(this);
            found != g_sceneVisibilityFilters.end()) {
            visibility = found->second;
            hasVisibilityFilter = true;
        }
    }
    RenderScene cameraScene;
    copyCameraVisibleScene(_scene,cameraScene,_currentCamera.layerMask,false,
                           _currentCamera.spaceRegionId);
    if (hasVisibilityFilter && !visibility.allVisible()) {
        RenderScene presentationScene(RenderScene::DrawDataOwnership::OwnedCpu);
        copyVisibleSceneForPresentation(
            cameraScene, presentationScene, visibility);
        _renderer.render(presentationScene);
    } else {
        _renderer.render(cameraScene);
    }
    // The packet has been consumed. This also preserves legacy/editor callers
    // that invoke renderFrame() without a preceding GameLoop Presentation tick.
    _scenePacketValid.store(false, std::memory_order_release);
}

// INT-04: WindowResize handler. Called on the main thread by EventBus pump
// (Phase 4 contract). Forwards to Renderer::resize which wraps bgfx::reset.
void RendererSubSystem::onWindowResize(const ayt::event::WindowResizeEvent& e)
{
    if (!_renderer.isInitialized()) {
        // Device may post a WindowResizeEvent before the renderer initializes
        // (init order: Device -> Renderer in GameLoop descriptor). Drop the
        // event silently — Renderer's stored _width/_height will be picked up
        // from the window provider at initialize() time, so the first frame
        // is already at the right size.
        return;
    }
    if (e.width <= 0 || e.height <= 0) return;
    setClientSize(static_cast<uint32_t>(e.width), static_cast<uint32_t>(e.height));
    std::fprintf(stderr, "[RendererSubSystem] WindowResize -> %ux%u\n",
                 static_cast<unsigned>(e.width), static_cast<unsigned>(e.height));
}

void RendererSubSystem::renderFrame()

{

    if (!_ready || _viewportW < 32 || _viewportH < 32) {

        return;

    }

    ClearDesc clear;

    clear.r = 0.08f;

    clear.g = 0.09f;

    clear.b = 0.12f;

    clear.a = 1.0f;



    _renderer.beginFrame(clear);

    renderScenePass();

    _renderer.endFrame();

    _renderer.pollResourceHotReload();
    _renderer.pollShaderHotReload();

}




void RendererSubSystem::renderCompositeFrame(bool renderScene3D, UIRenderBackend* uiBackend,
                                             CompositeUiPass uiPass)
{
    if (!_ready || _width < 32 || _height < 32 || !uiPass) {
        return;
    }

    ClearDesc clear;
    clear.r = 0.10f;
    clear.g = 0.10f;
    clear.b = 0.11f;
    clear.a = 1.0f;

    // Full-window clear on view 0; 3D uses view 1; UI uses view 2 (CLEAR_NONE).
    // Shrinking view 0 to the 3D hole left chrome (splitter) pixels uncleared.
    _renderer.beginCompositeFrame(clear, static_cast<uint16_t>(_width),
                                  static_cast<uint16_t>(_height));

    // AI-1 (2026-07-20): dispatch order — populate UI BEFORE 3D
    // renderScenePass so the widget walk accumulates batches that
    // UIPass::execute (dispatched inside renderScenePass) will flush
    // via backend->flushBatches(). Pre-AI-1 the order was reversed
    // (3D first, then UI lambda) and the UI flush lived entirely in
    // the host lambda, bypassing the RenderPass dispatch.
    if (uiBackend != nullptr) {
        uiBackend->setFramebufferSize(static_cast<uint16_t>(_width), static_cast<uint16_t>(_height));
        uiPass(renderScene3D, CompositeUiPhase::Populate);
    }

    if (renderScene3D && _viewportW >= 32 && _viewportH >= 32) {
        // Post-process (ripple) must track GameLoop elapsed time so
        // Pause freezes the effect. Wall-clock in Renderer::render
        // keeps advancing while the Editor still composites frames.
        _renderer.setSimulationTimeSeconds(
            static_cast<float>(ayt::game::GameLoop::instance().getGameElapsedTime()));
        _renderer.setViewportRect(_viewportX, _viewportY, _viewportW, _viewportH);
        renderScenePass();  // dispatches [ForwardOpaque, Transparent, UIPass];
                            // UIPass::execute now flushes pending text
    }

    // Restore full-window NDC before overlay flush — UIPass used to
    // poison this to the Game View size (menus mapped into the panel).
    if (uiBackend != nullptr) {
        uiBackend->setFramebufferSize(static_cast<uint16_t>(_width),
                                      static_cast<uint16_t>(_height));
    }

    // Flush half — close the IRenderBackend lifecycle (endCanvas +
    // endFrame; endFrame flushes pendingRects via flushColoredRects).
    // This call is REQUIRED in AI-1: without it the backend stays in
    // an open-frame state and the next beginFrame is undefined.
    uiPass(renderScene3D, CompositeUiPhase::Flush);

    _renderer.setDebugOverlaySuppressed(true);
    _renderer.endFrame();
    _renderer.setDebugOverlaySuppressed(false);
    _renderer.pollResourceHotReload();
    _renderer.pollShaderHotReload();
}



void RendererSubSystem::registerSubSystem()
{
    static bool registered = false;
    if (registered) {
        return;
    }
    registered = true;
    if (findRegistered() != nullptr) {
        return;
    }
    ::ayt::game::IGameLoop::instance().registerSubSystem(new RendererSubSystem());
}

std::size_t RendererSubSystem::diagSizeofRenderScene()
{
    return sizeof(RenderScene);
}

std::size_t RendererSubSystem::diagSizeofRendererSubSystem()
{
    return sizeof(RendererSubSystem);
}

std::size_t RendererSubSystem::diagSizeofFrameContext()
{
    // Implemented in AYRenderer.cpp so this TU never includes FrameContext
    // (avoids bgfx / MemorySystem header collisions when diag flags are on).
    return ayt::render::detailDiagSizeofFrameContext();
}

// §5.5 cleanup (2026-07-22) — diagFlagLight() / diagFlagFrameShadow()
// removed. The diagnostic compile flags they returned are now permanently
// 0 (see include/AYRenderer/F1DiagFlags.h). Keeping the functions around as
// "always-0" stubs would add surface for no gain — callers (notably
// Test_F1_LayoutDiag) now assert directly against the AY_F1_DIAG_*
// header macros at compile time. diagFlagDefaultShadow() was already
// retired in E4.

} // namespace ayt::render
