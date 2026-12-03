#include "detail/ScreenshotSidecar.h"

#include "detail/RgbaPngFile.h"
#include "detail/TextureImageLoader.h"

#include <cstdio>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#endif

namespace ayt::render::detail
{

namespace {

std::string stripExtensionCopy(const std::string& filePath)
{
    const size_t slash = filePath.find_last_of("/\\");
    const size_t dot   = filePath.find_last_of('.');
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) {
        return filePath.substr(0, dot);
    }
    return filePath;
}

std::filesystem::path nativePathFromUtf8(const std::string& path)
{
    try {
        return std::filesystem::u8path(path);
    } catch (const std::filesystem::filesystem_error&) {
        return {};
    }
}

std::string callbackCaptureBase(const std::string& outputBase, const std::string& suffix)
{
#if defined(_WIN32)
    const auto isAscii = [](const auto& value) {
        for (const auto codeUnit : value) {
            if (static_cast<unsigned int>(codeUnit) > 0x7Fu) return false;
        }
        return true;
    };
    const auto fitsCallback = [&](const std::filesystem::path& base) {
        if (base.empty() || !isAscii(base.native())) return false;
        std::error_code error;
        const auto absolute = std::filesystem::absolute(base, error);
        // bx's narrow file writer appends ".tga" and needs room for the terminator.
        return !error && absolute.native().size() + 4 < MAX_PATH;
    };
    const auto direct = nativePathFromUtf8(outputBase + suffix);
    if (fitsCallback(direct)) return outputBase + suffix;

    const auto asciiNativeDirectory = [&](const std::filesystem::path& path) {
        if (path.empty() || isAscii(path.native())) return path;
        const DWORD size = GetShortPathNameW(path.c_str(), nullptr, 0);
        if (size == 0) return std::filesystem::path{};
        std::wstring shortPath(size, L'\0');
        const DWORD written = GetShortPathNameW(path.c_str(), shortPath.data(), size);
        if (written == 0 || written >= size) return std::filesystem::path{};
        shortPath.resize(written);
        return isAscii(shortPath) ? std::filesystem::path(shortPath) : std::filesystem::path{};
    };
    const auto stagedBase = [&](const std::filesystem::path& directory) {
        if (directory.empty()) return std::string{};
        const auto asciiDirectory = asciiNativeDirectory(directory);
        if (asciiDirectory.empty()) return std::string{};
        const auto base = asciiDirectory / suffix;
        return fitsCallback(base) ? base.string() : std::string{};
    };
    const auto output = nativePathFromUtf8(outputBase);
    std::error_code error;
    if (auto base = stagedBase(output.parent_path()); !base.empty()) return base;
    if (auto base = stagedBase(std::filesystem::temp_directory_path(error)); !base.empty()) return base;
    return stagedBase(std::filesystem::current_path(error));
#else
    return outputBase + suffix;
#endif
}

} // namespace

std::string screenshotBasePath(const std::string& filePath)
{
    return stripExtensionCopy(filePath);
}

std::string screenshotTgaPath(const std::string& basePath)
{
    return basePath + ".tga";
}

std::string screenshotPngPath(const std::string& basePath)
{
    return basePath + ".png";
}

bool finalizeScreenshotSidecar(const std::string& captureBase,const std::string& outputBase)
{
    if(captureBase.empty() || outputBase.empty())return false;

    const std::string tgaPath = screenshotTgaPath(captureBase);
    const std::string pngPath = screenshotPngPath(outputBase);

    // bgfx's default callback writes an uncompressed 32-bit TGA. Require the
    // complete pixel payload before decoding; its file can exist while still writing.
    const auto nativeTgaPath = nativePathFromUtf8(tgaPath);
    if (nativeTgaPath.empty()) return false;
    std::ifstream input(nativeTgaPath,std::ios::binary|std::ios::ate);
    if(!input)return false;
    const auto bytes=input.tellg();input.seekg(0);
    uint8_t header[18]{};input.read(reinterpret_cast<char*>(header),18);
    if(!input || header[2]!=2 || header[1]!=0 || (header[16]!=24 && header[16]!=32))return false;
    const uint32_t width=header[12]|(uint32_t(header[13])<<8),height=header[14]|(uint32_t(header[15])<<8);
    const uint64_t expected=18u+header[0]+uint64_t(width)*height*(header[16]/8);
    if(!width || !height || bytes<0 || uint64_t(bytes)<expected)return false;
    input.close();

    const DecodedImage image = decodeImageFile(tgaPath);
    if (image.rgba8.empty()) {
        return false;
    }

    if (publishRgba8Png(pngPath, image.width, image.height, image.rgba8.data(), true)) {
        std::fprintf(stderr, "[Renderer] screenshot saved: %s (%ux%u)\n",
                     pngPath.c_str(), image.width, image.height);
        if(captureBase!=outputBase) {
            std::error_code error;
            std::filesystem::copy_file(nativeTgaPath,nativePathFromUtf8(screenshotTgaPath(outputBase)),std::filesystem::copy_options::overwrite_existing,error);
            if(error)std::fprintf(stderr,"[Renderer] screenshot TGA sidecar copy failed: %s\n",error.message().c_str());
            std::filesystem::remove(nativeTgaPath,error);
        }
        return true;
    }
    return false;
}

std::string ScreenshotCaptureQueue::enqueue(const std::string& outputBase) {
    if(full() || outputBase.empty())return {};
    static std::atomic<uint64_t> serial{uint64_t(std::chrono::steady_clock::now().time_since_epoch().count())};
    const auto suffix = ".aycapture-" + std::to_string(serial.fetch_add(1, std::memory_order_relaxed));
    auto capture = callbackCaptureBase(outputBase, suffix);
    if (capture.empty()) {
        std::fprintf(stderr, "[Renderer] screenshot has no usable callback staging path: %s\n", outputBase.c_str());
        return {};
    }
    _pending.push_back({capture,outputBase,_frame});return capture;
}
void ScreenshotCaptureQueue::advance(bool finalAttempt) {
    ++_frame;
    while(!_pending.empty()) {
        const auto& request=_pending.front();
        if(finalizeScreenshotSidecar(request.capture,request.output)) {_pending.pop_front();continue;}
        if(!finalAttempt && _frame-request.submitted<120)return;
        std::fprintf(stderr,"[Renderer] screenshot callback incomplete or PNG unwritable: %s\n",request.output.c_str());
        std::error_code error;std::filesystem::remove(nativePathFromUtf8(screenshotTgaPath(request.capture)),error);
        _pending.pop_front();
    }
}

} // namespace ayt::render::detail
