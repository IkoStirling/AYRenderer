#pragma once

#include <AYIO/File.h>
#include <bimg/bimg.h>
#include <bx/allocator.h>
#include <bx/readerwriter.h>

#include <cstdint>
#include <new>
#include <string>

namespace ayt::render::detail {

inline bool publishRgba8Png(const std::string& path, std::uint32_t width,
                           std::uint32_t height, const std::uint8_t* rgba8,
                           bool replaceExisting) {
    if (rgba8 == nullptr || width == 0 || height == 0) return false;
    try {
        bx::DefaultAllocator allocator;
        bx::MemoryBlock bytes(&allocator);
        bx::MemoryWriter writer(&bytes);
        bx::Error error;
        const auto written = bimg::imageWritePng(&writer, width, height, width * 4u,
            rgba8, bimg::TextureFormat::RGBA8, false, &error);
        if (written <= 0 || !error.isOk()) return false;
        const auto length = static_cast<std::size_t>(written);
        return replaceExisting
            ? ayt::io::File::atomicWriteUtf8(path, bytes.more(), length)
            : ayt::io::File::atomicCreateUtf8(path, bytes.more(), length);
    } catch (const std::bad_alloc&) {
        return false;
    }
}

} // namespace ayt::render::detail
