// Test_CaptureScreenshot.cpp — R4-c captureScreenshot API guards

#include "AYRenderer.h"
#include "AYTest.h"
#include "detail/ScreenshotSidecar.h"
#include "detail/TextureImageLoader.h"
#include "AYRenderer/ColorStylizationLook.h"
#include <AYIO/File.h>
#include "AYTestFixtures.h"
#include "AYIO/File.h"
#include "detail/ScreenshotSidecar.h"
#include "detail/TextureImageLoader.h"

#include <sys/stat.h>

#include <iostream>
#include <string>
#include <filesystem>
#include <fstream>
#include <chrono>
#include <array>
#include <algorithm>

#ifndef AY_SHADER_SHADERC_HINT
#  define AY_SHADER_SHADERC_HINT ""
#endif

namespace {

const char* kUnlitMaterial = R"(
material Unlit {
    property baseColor = vec4(1.0, 1.0, 1.0, 1.0);

    vertex {
        in  position : position;
        out position : position;
        return vec4(position, 1.0);
    }
    fragment {
        in  position : position;
        return baseColor;
    }
}
)";

bool fileExists(const std::string& path)
{
    if (path.empty()) {
        return false;
    }
    struct stat st;
    return ::stat(path.c_str(), &st) == 0;
}

bool shadercAvailable()
{
    return fileExists(AY_SHADER_SHADERC_HINT);
}

} // namespace

TEST_SUITE(RendererCaptureScreenshotTests)

TEST_CASE(delayed_screenshot_callback_never_reuses_stale_or_partial_output)
{
    using namespace ayt::render::detail;
    const auto directory=std::filesystem::temp_directory_path()/
        ("ay-capture-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(directory);
    struct Cleanup {std::filesystem::path path;~Cleanup(){std::error_code e;std::filesystem::remove_all(path,e);}} cleanup{directory};
    auto writeTga=[](const std::string& base,uint8_t red,bool complete) {
        const uint8_t bytes[]={0,0,2,0,0,0,0,0,0,0,0,0,2,0,1,0,32,32,0,0,red,255,0,0,red,255};
        std::ofstream file(screenshotTgaPath(base),std::ios::binary);file.write(reinterpret_cast<const char*>(bytes),complete?26:22);
    };
    const auto output=(directory/"same-output").string();
    writeTga(output,17,true);CHECK(finalizeScreenshotSidecar(output,output));
    ScreenshotCaptureQueue queue;
    const auto first=queue.enqueue(output),second=queue.enqueue(output);
    CHECK(!first.empty() && first!=second);CHECK(queue.size()==2);
    writeTga(second,211,true);queue.advance();CHECK(queue.size()==2);
    auto image=decodeImageFile(screenshotPngPath(output));CHECK(image.rgba8.size()==8);if(image.rgba8.size()==8)CHECK(image.rgba8[0]==17);
    writeTga(first,53,false);queue.advance();CHECK(queue.size()==2);
    writeTga(first,53,true);queue.advance();CHECK(queue.size()==0);
    image=decodeImageFile(screenshotPngPath(output));CHECK(image.rgba8.size()==8);if(image.rgba8.size()==8)CHECK(image.rgba8[0]==211);
    CHECK(!std::filesystem::exists(screenshotTgaPath(first)));CHECK(!std::filesystem::exists(screenshotTgaPath(second)));
    CHECK(std::filesystem::exists(screenshotTgaPath(output)));
}

#if defined(_WIN32)
TEST_CASE(long_ascii_screenshot_stages_narrow_callback_before_publishing_to_original_path)
{
    namespace fs = std::filesystem;
    using namespace ayt::render::detail;
    ayt::test::ScratchDirectory scratch("screenshot-long-ascii");
    const auto directory = fs::absolute(scratch.path()).string();
    if (directory.size() >= 245) SKIP_TEST("Requires room for a 245-character ASCII output base");
    if (!std::all_of(directory.begin(), directory.end(),
                     [](unsigned char character) { return character <= 0x7f; })) SKIP_TEST("Requires an ASCII scratch directory");
    const auto output = (scratch.path() / std::string(245 - directory.size() - 1, 'a')).string();
    CHECK(fs::absolute(fs::path(output)).string().size() == 245);
    ScreenshotCaptureQueue queue;
    const auto capture = queue.enqueue(output);
    CHECK(!capture.empty());
    if (capture.empty()) return;

    const uint8_t pixel[22] = {0,0,2,0,0,0,0,0,0,0,0,0,1,0,1,0,32,40,10,20,30,255};
    {
        std::ofstream stream(screenshotTgaPath(capture), std::ios::binary);
        CHECK(stream.is_open());
        if (!stream) return;
        stream.write(reinterpret_cast<const char*>(pixel), sizeof(pixel));
        CHECK(stream.good());
    }
    queue.advance();
    CHECK(queue.size() == 0);
    CHECK(fs::exists(screenshotTgaPath(output)));
    CHECK(!fs::exists(screenshotTgaPath(capture)));
    const auto image = decodeImageFile(screenshotPngPath(output));
    CHECK(image.rgba8.size() == 4);
    if (image.rgba8.size() == 4) CHECK(image.rgba8[0] == 30);
}
#endif

TEST_CASE(screenshot_callback_queue_is_bounded_and_shutdown_clears_unfinished_requests)
{
    using namespace ayt::render::detail;
    ScreenshotCaptureQueue queue;
    CHECK(queue.enqueue("").empty());
    for(size_t i=0;i<ScreenshotCaptureQueue::kCapacity;++i)CHECK(!queue.enqueue("missing-capture-directory/frame").empty());
    CHECK(queue.full());CHECK(queue.enqueue("overflow").empty());
    queue.advance(true);CHECK(queue.size()==0);CHECK(!queue.full());
}

TEST_CASE(asynchronous_sidecar_waits_for_callback_file_then_publishes_png)
{
    ayt::test::ScratchDirectory scratch("screenshot-sidecar");
    const auto base=(scratch.path()/"capture").string();
    CHECK(!ayt::render::detail::finalizeScreenshotSidecar(base,base));
    const uint8_t tga[22]={0,0,2,0,0,0,0,0,0,0,0,0,1,0,1,0,32,40,10,20,30,255};
    CHECK(ayt::io::File::atomicWrite(base+".tga",tga,sizeof(tga)));
    CHECK(ayt::render::detail::finalizeScreenshotSidecar(base,base));
    const auto image=ayt::render::detail::decodeImageFile(base+".png");
    CHECK(image.width==1);CHECK(image.height==1);CHECK(image.rgba8.size()==4);
    if(image.rgba8.size()==4){CHECK(image.rgba8[0]==30);CHECK(image.rgba8[1]==20);CHECK(image.rgba8[2]==10);}
}

TEST_CASE(sidecar_keeps_capture_when_png_cannot_be_published)
{
    namespace fs = std::filesystem;
    using namespace ayt::render::detail;
    ayt::test::ScratchDirectory scratch("screenshot-output-failure");
    const auto directory = scratch.path() / fs::u8path("中文目录");
    CHECK(fs::create_directory(directory));
    const auto utf8 = (directory / fs::u8path("截图")).u8string();
    const std::string base(utf8.begin(), utf8.end());
    ScreenshotCaptureQueue queue;
    const auto capture = queue.enqueue(base);
    CHECK(!capture.empty());
#if defined(_WIN32)
    CHECK(std::all_of(capture.begin(), capture.end(), [](unsigned char c) { return c <= 0x7f; }));
#endif
    const auto tga = screenshotTgaPath(capture);
    const auto png = screenshotPngPath(base);
    const uint8_t pixel[22] = {0,0,2,0,0,0,0,0,0,0,0,0,1,0,1,0,32,40,10,20,30,255};
    CHECK(ayt::io::File::atomicWriteUtf8(tga, pixel, sizeof(pixel)));
    CHECK(fs::create_directory(fs::u8path(png)));
    queue.advance();
    CHECK(queue.size() == 1);
    CHECK(fs::exists(fs::u8path(tga)));

    CHECK(fs::remove(fs::u8path(png)));
    queue.advance();
    CHECK(queue.size() == 0);
    CHECK(decodeImageFile(png).rgba8 == (std::vector<uint8_t>{30, 20, 10, 255}));
    CHECK(!fs::exists(fs::u8path(tga)));
}

TEST_CASE(capture_screenshot_rejects_invalid_requests)
{
    ayt::render::Renderer renderer;

    CHECK(!renderer.captureScreenshot(""));
    CHECK(!renderer.captureScreenshot("shot.png"));

    ayt::render::InitDesc desc;
    desc.backend = ayt::render::Backend::Noop;
    desc.width   = 640;
    desc.height  = 480;
    CHECK(renderer.initialize(desc));
    CHECK(!renderer.captureScreenshot("shot.png"));

    renderer.shutdown();
}

TEST_CASE(utf8_raster_decode_and_look_publication_use_native_paths)
{
    namespace fs=std::filesystem;
    const auto root=fs::temp_directory_path()/("ay-look-utf8-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup{fs::path path;~Cleanup(){std::error_code e;fs::remove_all(path,e);}} cleanup{root};
    const auto asUtf8=[](const fs::path& p){const auto s=p.u8string();return std::string(s.begin(),s.end());};
    const auto imagePath=root/fs::u8path("参考图-🌙.tga");
    const uint8_t bytes[]={0,0,2,0,0,0,0,0,0,0,0,0,1,0,1,0,32,32,0,0,255,255};
    CHECK(ayt::io::File::atomicWriteUtf8(asUtf8(imagePath),bytes,sizeof(bytes)));
    const auto image=ayt::render::detail::decodeImageFile(asUtf8(imagePath));
    CHECK(image.width==1 && image.height==1);CHECK(image.rgba8.size()==4);
    if(image.rgba8.size()==4)CHECK(image.rgba8[0]==255 && image.rgba8[1]==0 && image.rgba8[2]==0 && image.rgba8[3]==255);
    const auto look=ayt::render::colorStylizationPreset(ayt::render::ColorStylizationPreset::TimeEcho);
    const auto path=asUtf8(root/fs::u8path("作品/嵌套/色板-🌙.rsl"));std::string error;
    CHECK(ayt::render::saveColorStylizationLook(path,look,&error));CHECK(error.empty());
    ayt::render::ColorStylizationSettings loaded;
    CHECK(ayt::render::loadColorStylizationLook(path,loaded,&error));
    CHECK(ayt::render::serializeColorStylizationLook(loaded)==ayt::render::serializeColorStylizationLook(look));
}

TEST_CASE(capture_screenshot_queues_without_crash_on_noop_frame)
{
    if (!shadercAvailable()) {
        std::cerr << "[Renderer test] SKIP: shaderc not available.\n";
        return;
    }

    ayt::render::Renderer renderer;
    ayt::render::InitDesc desc;
    desc.backend = ayt::render::Backend::Noop;
    desc.width   = 800;
    desc.height  = 600;
    CHECK(renderer.initialize(desc));

    ayt::render::MaterialHandle material =
        renderer.createMaterialFromPhoskia(kUnlitMaterial, "capture_unlit");
    if (!material.isValid()) {
        std::cerr << "[Renderer test] SKIP: material acquire failed.\n";
        renderer.shutdown();
        return;
    }

    ayt::render::MeshHandle mesh = renderer.createUnitCube();
    CHECK(mesh.isValid());

    ayt::render::RenderScene scene;
    scene.add(mesh, material);

    renderer.beginFrame({});
    renderer.render(scene);
    CHECK(!renderer.captureScreenshot("noop_shot.png"));
    renderer.endFrame();

    CHECK(!fileExists("noop_shot.png"));

    renderer.destroyMesh(mesh);
    renderer.destroyMaterial(material);
    renderer.shutdown();
}

TEST_SUITE_END
