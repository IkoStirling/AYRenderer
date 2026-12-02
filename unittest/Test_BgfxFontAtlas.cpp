// Test_BgfxFontAtlas.cpp — UIRenderBackend + AYFont (measure + shaped draw)

#include "AYRenderer.h"
#include "AYTest.h"
#include "AYRenderer/UIRenderBackend.h"
#include "AYFont/SystemFontDiscovery.h"
#include "detail/BGFXAdapter.h"
#include "detail/BgfxFontAtlas.h"

#include <cstdio>

#if defined(_WIN32)
#  include <Windows.h>
#endif

namespace {

bool systemFontAvailable()
{
#if defined(_WIN32)
    const DWORD attr = GetFileAttributesW(L"C:\\Windows\\Fonts\\segoeui.ttf");
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        return true;
    }
    const DWORD arial = GetFileAttributesW(L"C:\\Windows\\Fonts\\arial.ttf");
    return arial != INVALID_FILE_ATTRIBUTES && (arial & FILE_ATTRIBUTE_DIRECTORY) == 0;
#else
    return !ayt::font::discoverSystemFonts().empty();
#endif
}

} // namespace

TEST_SUITE(BgfxFontAtlasTests)

TEST_CASE(font_atlas_uses_the_matched_face_in_a_collection)
{
#if defined(_WIN32)
    if (GetFileAttributesW(L"C:\\Windows\\Fonts\\cambria.ttc") == INVALID_FILE_ATTRIBUTES) {
        SKIP_TEST("Cambria font collection is unavailable");
    }
    using namespace ayt::font;
    using namespace ayt::render;
    using namespace ayt::render::detail;
    const auto* matched = matchSystemFont(L"Cambria Math", 400, false);
    CHECK(matched != nullptr);
    if (!matched) return;
    CHECK(matched->faceIndex == 1);

    BGFXAdapter adapter;
    BGFXInitParams params;
    params.backend = Backend::Noop;
    const bool initialized = adapter.initialize(params);
    CHECK(initialized);
    if (!initialized) return;
    {
        BgfxFontAtlas atlas;
        CHECK(atlas.initialize(adapter));
        auto* loaded = atlas.acquireFont(L"Cambria Math", 18);
        CHECK(loaded != nullptr);

        std::unique_ptr<IFontManager> manager(createFontManager());
        IFontDesc desc;
        desc.name = L"CollectionFace";
        desc.path = matched->path;
        desc.baseSize = 18;
        desc.faceIndex = matched->faceIndex;
        auto* reference = manager->getFont(manager->registerFont(desc));
        desc.name = L"FirstFace";
        desc.faceIndex = 0;
        auto* first = manager->getFont(manager->registerFont(desc));
        CHECK(reference != nullptr);
        CHECK(first != nullptr);
        if (loaded && reference && first) {
            bool sawDifference = false;
            for (const std::uint32_t codepoint : {0x2211u, 0x222Bu, 0x1D4C1u, 0x1D7D8u}) {
                const bool expected = reference->hasGlyph(codepoint);
                CHECK(loaded->hasGlyph(codepoint) == expected);
                sawDifference = sawDifference || expected != first->hasGlyph(codepoint);
            }
            CHECK(sawDifference);
        }
    }
    adapter.shutdown();
#else
    SKIP_TEST("Cambria collection fixture is Windows-specific");
#endif
}

TEST_CASE(font_atlas_selects_installed_light_weight)
{
    using namespace ayt::font;
    using namespace ayt::render;
    using namespace ayt::render::detail;
    const auto* light = matchSystemFont(L"Candara", 300, false);
    const auto* regular = matchSystemFont(L"Candara", 400, false);
    if (!light || !regular || light->path == regular->path) {
        SKIP_TEST("Distinct Candara Light and Regular system fonts are unavailable");
    }

    BGFXAdapter adapter;
    BGFXInitParams params;
    params.backend = Backend::Noop;
    const bool initialized = adapter.initialize(params);
    CHECK(initialized);
    if (!initialized) return;
    {
        BgfxFontAtlas atlas;
        CHECK(atlas.initialize(adapter));
        auto* requestedLight = atlas.acquireFont(L"Candara", 36, 300, false);
        auto* requestedRegular = atlas.acquireFont(L"Candara", 36, 400, false);
        CHECK(requestedLight != nullptr);
        CHECK(requestedRegular != nullptr);

        std::unique_ptr<IFontManager> manager(createFontManager());
        IFontDesc desc;
        desc.name = L"ExpectedLight";
        desc.path = light->path;
        desc.faceIndex = light->faceIndex;
        desc.baseSize = 36;
        auto* expectedLight = manager->getFont(manager->registerFont(desc));
        CHECK(expectedLight != nullptr);
        if (requestedLight && requestedRegular && expectedLight) {
            std::unique_ptr<IAYShaper> reference(createShaper(expectedLight));
            CHECK(reference != nullptr);
            if (reference) {
                const std::wstring text = L"The quick brown fox jumps over the lazy dog.";
                const float width = atlas.measureShapedWidth(atlas.shapeText(requestedLight, text));
                const float regularWidth = atlas.measureShapedWidth(atlas.shapeText(requestedRegular, text));
                CHECK(width == atlas.measureShapedWidth(reference->shape(text.c_str())));
                CHECK(width != regularWidth);
            }
        }
    }
    adapter.shutdown();
}

TEST_CASE(font_atlas_text_keeps_drawing_when_a_face_needs_more_pages)
{
#if defined(_WIN32)
    using namespace ayt::font;
    using namespace ayt::render;
    using namespace ayt::ui;
    const auto* match = matchSystemFont(L"Microsoft YaHei", 400, false);
    if (match == nullptr || match->path.find(L"msyh.ttc") == std::wstring::npos) {
        SKIP_TEST("Microsoft YaHei collection is unavailable");
    }

    constexpr int size = 48;
    std::unique_ptr<IFontManager> fonts(createFontManager());
    IFontDesc source;
    source.name = L"AtlasPageCoverage";
    source.path = match->path;
    source.baseSize = size;
    source.faceIndex = match->faceIndex;
    auto* face = fonts->getFont(fonts->registerFont(source));
    CHECK(face != nullptr);
    if (face == nullptr) return;

    const std::wstring label = L"\u5f15\u64ce";
    std::wstring glyphs;
    for (wchar_t ch = 0x4e00; ch <= 0x4f7f; ++ch) {
        if (face->hasGlyph(ch) && label.find(ch) == std::wstring::npos) glyphs.push_back(ch);
    }
    CHECK(glyphs.size() >= 300u);
    if (glyphs.empty()) return;

    Renderer renderer;
    InitDesc desc;
    desc.backend = Backend::Noop;
    desc.width = 900;
    desc.height = 750;
    const bool ready = renderer.initialize(desc);
    CHECK(ready);
    if (!ready) return;
    UIRenderBackend backend;
    const bool uiReady = backend.initialize(renderer);
    CHECK(uiReady);
    if (uiReady) {
        backend.setFramebufferSize(900, 750);
        IRenderBackend::TextStyle style;
        style.fontFamily = L"Microsoft YaHei";
        style.color = {1.f, 1.f, 1.f, 1.f};
        const ayt::math::FRectangle bounds(0, 0, 880, 740);
        const auto draw = [&](const std::wstring& text) {
            backend.beginFrame();
            backend.drawText(bounds, text, size, style);
            const auto submitted = backend.getPendingUiItemCountForDebug();
            backend.endFrame();
            return submitted;
        };
        const auto initialWidth = backend.measureText(label, size, style).width;
        size_t submitted = 0;
        for (size_t i = 0; i < glyphs.size(); i += 12u) submitted += draw(glyphs.substr(i, 12u));
        CHECK(submitted == glyphs.size());
        CHECK(backend.measureText(label, size, style).width == initialWidth);
        CHECK(draw(label) == label.size());
        backend.setBatchMode(UIRenderBackend::BatchMode::OrderedRuns);
        const std::wstring mixed = glyphs.substr(0, 1) + label + glyphs.substr(0, 1);
        CHECK(draw(mixed) == mixed.size());
        CHECK(backend.getDrawCallCount() >= 3);
        backend.shutdown();
    }
    renderer.shutdown();
#else
    SKIP_TEST("Microsoft YaHei collection fixture is Windows-specific");
#endif
}

TEST_CASE(font_atlas_draws_at_half_scale_and_small_positive_sizes)
{
    using namespace ayt::render;
    if (!systemFontAvailable()) SKIP_TEST("No system UI font is available");

    Renderer renderer;
    InitDesc desc;
    desc.backend = Backend::Noop;
    desc.width = 160;
    desc.height = 80;
    const bool ready = renderer.initialize(desc);
    CHECK(ready);
    if (!ready) return;

    UIRenderBackend backend;
    const bool uiReady = backend.initialize(renderer);
    CHECK(uiReady);
    if (uiReady) {
        backend.setFramebufferSize(160, 80);
        backend.setUiScale(0.5f);
        const ayt::math::FRectangle bounds(4, 4, 152, 72);
        const ayt::math::FVector4 tint(1, 1, 1, 1);
        CHECK(backend.measureText(L"Test", 14).width > 0);
        CHECK(backend.measureText(L"Test", 7).width > 0);
        backend.beginFrame();
        backend.drawText(bounds, L"Test", 14, tint);
        CHECK(backend.getPendingUiItemCountForDebug() == 4u);
        backend.drawText(bounds, L"Test", 0, tint);
        CHECK(backend.getPendingUiItemCountForDebug() == 4u);
        backend.endFrame();
        backend.shutdown();
    }
    renderer.shutdown();
}

TEST_CASE(font_atlas_clips_a_single_line_to_its_own_bounds)
{
    using namespace ayt::render;
    if (!systemFontAvailable()) SKIP_TEST("No system UI font is available");

    Renderer renderer;
    InitDesc desc;
    desc.backend = Backend::Noop;
    desc.width = 320;
    desc.height = 160;
    const bool ready = renderer.initialize(desc);
    CHECK(ready);
    if (!ready) return;

    UIRenderBackend backend;
    const bool uiReady = backend.initialize(renderer);
    CHECK(uiReady);
    if (uiReady) {
        backend.setFramebufferSize(320, 160);
        const std::wstring label = L"WWWWWW";
        const ayt::math::FRectangle narrow(10, 10, 28, 80);
        const ayt::math::FRectangle wide(10, 10, 280, 80);
        const ayt::math::FVector4 tint(1, 1, 1, 1);
        const auto submitted = [&](const ayt::math::FRectangle& bounds, bool parentClip) {
            backend.beginFrame();
            if (parentClip) backend.pushClip(narrow);
            backend.drawText(bounds, label, 24, tint);
            if (parentClip) backend.popClip();
            const auto count = backend.getPendingUiItemCountForDebug();
            backend.endFrame();
            return count;
        };
        CHECK(submitted(wide, false) == label.size());
        const auto clipped = submitted(narrow, false);
        CHECK(clipped > 0u && clipped < label.size());
        CHECK(clipped == submitted(wide, true));
        backend.shutdown();
    }
    renderer.shutdown();
}

TEST_CASE(ui_render_backend_draw_text_with_font)
{
    if (!systemFontAvailable()) {
        std::fprintf(stderr, "[UIRenderBackend font test] SKIP: system UI font not found\n");
        return;
    }

    ayt::render::Renderer renderer;
    ayt::render::InitDesc desc;
    desc.backend = ayt::render::Backend::Noop;
    desc.width   = 800;
    desc.height  = 600;
    CHECK(renderer.initialize(desc));

    ayt::render::UIRenderBackend ui;
    CHECK(ui.initialize(renderer));
    ui.setFramebufferSize(800, 600);
    ui.beginFrame();
    ui.drawText(ayt::math::FRectangle(10.0f, 10.0f, 120.0f, 36.0f), L"Play", 14,
                ayt::math::FVector4(1.0f, 1.0f, 1.0f, 1.0f));
    ui.endFrame();
    CHECK(ui.getDrawCallCount() > 0);

    ui.shutdown();
    renderer.shutdown();
}

TEST_CASE(ui_render_backend_measure_text_nonzero)
{
    if (!systemFontAvailable()) {
        std::fprintf(stderr, "[UIRenderBackend measure test] SKIP: system UI font not found\n");
        return;
    }

    ayt::render::Renderer renderer;
    ayt::render::InitDesc desc;
    desc.backend = ayt::render::Backend::Noop;
    desc.width   = 800;
    desc.height  = 600;
    CHECK(renderer.initialize(desc));

    ayt::render::UIRenderBackend ui;
    CHECK(ui.initialize(renderer));

    const auto m = ui.measureText(L"Hello", 14);
    CHECK(m.width > 1.0f);
    CHECK(m.height > 1.0f);
    CHECK(m.ascent > 0.0f);

    const auto wide = ui.measureText(L"Hello World", 14);
    CHECK(wide.width > m.width);

    const ayt::font::FontHandle handle = ui.getFontHandle(L"UI", 14);
    CHECK(handle.isValid());
    const ayt::font::FontMetrics fm = ui.getFontMetrics(handle);
    CHECK(fm.lineHeight > 0.0f);

    ui.shutdown();
    renderer.shutdown();
}

TEST_CASE(ui_render_backend_shaped_cjk_draw)
{
    if (!systemFontAvailable()) {
        std::fprintf(stderr, "[UIRenderBackend CJK test] SKIP: system UI font not found\n");
        return;
    }

    ayt::render::Renderer renderer;
    ayt::render::InitDesc desc;
    desc.backend = ayt::render::Backend::Noop;
    desc.width   = 800;
    desc.height  = 600;
    CHECK(renderer.initialize(desc));

    ayt::render::UIRenderBackend ui;
    CHECK(ui.initialize(renderer));
    ui.setFramebufferSize(800, 600);

    // "你好" — exercises HarfBuzz path + glyph-index atlas upload.
    const std::wstring cjk = L"\u4f60\u597d";
    const auto metrics = ui.measureText(cjk, 16);
    CHECK(metrics.width > 1.0f);

    ui.beginFrame();
    ui.drawText(ayt::math::FRectangle(10.0f, 40.0f, 200.0f, 80.0f), cjk, 16,
                ayt::math::FVector4(1.0f, 1.0f, 1.0f, 1.0f));
    ui.endFrame();
    CHECK(ui.getDrawCallCount() > 0);

    ui.shutdown();
    renderer.shutdown();
}

TEST_CASE(ui_render_backend_mixed_script_fallback_keeps_source_clusters)
{
    if (!systemFontAvailable()) return;
    ayt::render::Renderer renderer;
    ayt::render::InitDesc desc;
    desc.backend = ayt::render::Backend::Noop;
    desc.width = 800;
    desc.height = 600;
    CHECK(renderer.initialize(desc));
    ayt::render::UIRenderBackend ui;
    CHECK(ui.initialize(renderer));
    ui.setFramebufferSize(800, 600);

    ayt::ui::IRenderBackend::TextStyle style;
    style.fontFamily = L"Arial"; // intentionally lacks CJK
    style.language = "zh-CN";
    const std::wstring mixed = L"AY \u4f60\u597d \U0001F600";
    const auto shaped = ui.shapeText(mixed, 18, style);
    size_t invalidClusterStarts = 0;
    for (const auto& cluster : shaped.clusters) {
        if (cluster.sourceStart < mixed.size()
            && mixed[cluster.sourceStart] >= 0xDC00
            && mixed[cluster.sourceStart] <= 0xDFFF) ++invalidClusterStarts;
    }
    CHECK(shaped.metrics.width > 1.0f);
    CHECK(!shaped.clusters.empty());
    CHECK(invalidClusterStarts == 0u);

    ui.beginFrame();
    ui.drawText(ayt::math::FRectangle(8, 8, 300, 48), mixed, 18, style);
    ui.endFrame();
    CHECK(ui.getDrawCallCount() > 0);
    ui.shutdown();
    renderer.shutdown();
}

TEST_SUITE_END
