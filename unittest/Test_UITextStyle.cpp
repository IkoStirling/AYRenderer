// Test_UITextStyle.cpp — styled drawText (Align + VAlign) + measureText
// wrapping. Alignment math is exercised through the pure functions
// (uiTextAlignX / uiTextBaselineY); dispatch is asserted via draw calls
// on the Noop backend (shaders don't execute, geometry can't be read).

#include "AYRenderer.h"
#include "AYTest.h"
#include "AYRenderer/UIRenderBackend.h"
#include "detail/UiTextParagraphs.h"

#include <cstdio>
#include <vector>
#include <cmath>
#include <algorithm>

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
    return false;
#endif
}

struct TextHarness {
    ayt::render::Renderer renderer;
    ayt::render::UIRenderBackend ui;

    bool init()
    {
        ayt::render::InitDesc desc;
        desc.backend = ayt::render::Backend::Noop;
        desc.width   = 800;
        desc.height  = 600;
        if (!renderer.initialize(desc)) {
            return false;
        }
        if (!ui.initialize(renderer)) {
            renderer.shutdown();
            return false;
        }
        ui.setFramebufferSize(800, 600);
        return true;
    }

    ~TextHarness()
    {
        ui.shutdown();
        renderer.shutdown();
    }
};

} // namespace

TEST_SUITE(UITextStyleTests)

TEST_CASE(single_line_keeps_each_bidirectional_script_in_visual_order)
{
#if defined(_WIN32)
    if (!systemFontAvailable()) SKIP_TEST("System font needed for real shaping");
    TextHarness harness;
    const bool initialized = harness.init();
    CHECK(initialized);
    if (!initialized) return;
    ayt::ui::IRenderBackend::TextStyle style;
    style.fontFamily = L"Arial";
    const auto checkOrder = [&](const std::wstring& text, bool rtl, const std::vector<size_t>& expected) {
        const auto shaped = harness.ui.shapeText(text, 24, style);
        CHECK(shaped.rightToLeft == rtl);
        std::vector<size_t> visual;
        for (const auto& cluster : shaped.clusters) {
            visual.push_back(cluster.sourceStart);
            const bool hebrew = text[cluster.sourceStart] >= L'\u05d0' && text[cluster.sourceStart] <= L'\u05d2';
            if (text[cluster.sourceStart] != L' ') CHECK((cluster.bidiLevel & 1u) == hebrew);
        }
        std::printf("[UiBidi] baseRTL=%d visual:", rtl);
        for (size_t offset : visual) std::printf(" %zu", offset);
        std::printf("\n");
        CHECK(visual == expected);
    };
    checkOrder(L"\u05d0\u05d1\u05d2 ABC", true, {4, 5, 6, 3, 2, 1, 0});
    checkOrder(L"ABC \u05d0\u05d1\u05d2", false, {0, 1, 2, 3, 6, 5, 4});
#else
    SKIP_TEST("Arial needed for native shaping regression");
#endif
}

TEST_CASE(same_face_latin_prefix_preserves_devanagari_conjunct_shaping)
{
#if defined(_WIN32)
    if (GetFileAttributesW(L"C:\\Windows\\Fonts\\Nirmala.ttf") == INVALID_FILE_ATTRIBUTES
        && GetFileAttributesW(L"C:\\Windows\\Fonts\\Nirmala.ttc") == INVALID_FILE_ATTRIBUTES)
        SKIP_TEST("Nirmala UI needed for Indic shaping regression");
    TextHarness harness;
    const bool initialized = harness.init();
    CHECK(initialized);
    if (!initialized) return;
    ayt::ui::IRenderBackend::TextStyle style;
    style.fontFamily = L"Nirmala UI";
    const std::wstring conjunct = L"\u0915\u094d\u0937\u093f";
    const auto indic = harness.ui.shapeText(conjunct, 30, style);
    const auto latin = harness.ui.shapeText(L"A ", 30, style);
    const auto mixed = harness.ui.shapeText(L"A " + conjunct, 30, style);
    CHECK(indic.clusters.size() == 1);
    CHECK(mixed.clusters.size() == latin.clusters.size() + 1);
    if (!mixed.clusters.empty()) {
        CHECK(mixed.clusters.back().sourceStart == 2);
        CHECK(mixed.clusters.back().sourceLength == conjunct.size());
    }
    CHECK(std::abs(mixed.metrics.width - latin.metrics.width - indic.metrics.width) < .01f);
#else
    SKIP_TEST("Nirmala UI needed for Indic shaping regression");
#endif
}

TEST_CASE(wrapped_rtl_measurement_follows_logical_words)
{
#if defined(_WIN32)
    if (!systemFontAvailable()) SKIP_TEST("System font needed for real shaping");
    TextHarness harness;
    const bool initialized = harness.init();
    CHECK(initialized);
    if (!initialized) return;
    ayt::ui::IRenderBackend::TextStyle style;
    style.fontFamily = L"Arial";
    style.wrapToBounds = true;
    const std::wstring text=L"\u05d0\u05d1\u05d2 \u05d3\u05d4\u05d5";
    constexpr int size = 24;
    for (const auto direction : {ayt::ui::TextDirection::Auto, ayt::ui::TextDirection::RightToLeft}) {
        style.direction = direction;
        const float lineHeight = harness.ui.measureText(text, size, style).height;
        CHECK(lineHeight > 0);
        CHECK(harness.ui.measureText(text, size, style, 23).height == 5 * lineHeight);
    }
#else
    SKIP_TEST("Arial needed for native shaping regression");
#endif
}

TEST_CASE(hard_paragraph_boundaries_preserve_empty_ranges_crlf_and_utf_code_units)
{
    const std::wstring text=L"\nA\r\n\rB\u2028\u2029\U0001f600\n";
    std::vector<std::wstring> paragraphs;
    ayt::render::detail::forEachUiTextParagraph(text,true,[&](auto range){
        CHECK(range.begin<=range.end);CHECK(range.end<=text.size());
        paragraphs.push_back(text.substr(range.begin,range.end-range.begin));
    });
    const std::vector<std::wstring> expected={L"",L"A",L"",L"B",L"",L"\U0001f600",L""};
    CHECK(paragraphs==expected);
    size_t visits=0;
    ayt::render::detail::forEachUiTextParagraph(text,false,[&](auto range){++visits;
        CHECK(range.begin==0);CHECK(range.end==text.size());});
    CHECK(visits==1);
    visits=0;
    ayt::render::detail::forEachUiTextParagraph({},true,[&](auto range){++visits;CHECK(range.begin==range.end);});
    CHECK(visits==1);
}

TEST_CASE(wrapped_measure_honors_hard_breaks_and_empty_lines_without_control_glyph_width)
{
    TextHarness h;CHECK(h.init());
    const auto one=h.ui.measureText(L"MM",20);CHECK(one.width>0);CHECK(one.height>0);
    for(const auto* text:{L"MM\nMM",L"MM\r\nMM",L"MM\rMM",L"MM\u2028MM",L"MM\u2029MM"}){
        const auto measured=h.ui.measureText(text,20,1000);
        CHECK(std::abs(measured.width-one.width)<.001f);CHECK(measured.height==2*one.height);
    }
    CHECK(h.ui.measureText(L"MM\n\nMM\n",20,1000).height==4*one.height);
    const auto empty=h.ui.measureText(L"\r\n\n",20,1000);
    CHECK(empty.width==0);CHECK(empty.height==3*one.height);
    // Default unconstrained measurement keeps its historical single-line domain.
    CHECK(h.ui.measureText(L"MM\nMM",20).height==one.height);
}

TEST_CASE(wrapped_styled_measure_counts_paragraph_spacing_and_independent_word_wrap)
{
    TextHarness h;CHECK(h.init());
    ayt::ui::IRenderBackend::TextStyle style;style.wrapToBounds=true;style.lineSpacing=3;
    const auto one=h.ui.measureText(L"MMMM",20);
    const auto spaced=h.ui.measureText(L"MMMM\n\nMMMM",20,style,1000);
    CHECK(spaced.height==3*one.height+6);CHECK(std::abs(spaced.width-one.width)<.001f);
    style.lineSpacing=0;
    const auto width=one.width*1.05f;
    const auto first=h.ui.measureText(L"MMMM",20,style,width);
    const auto second=h.ui.measureText(L"MMMM MMMM",20,style,width);
    const auto combined=h.ui.measureText(L"MMMM\nMMMM MMMM",20,style,width);
    CHECK(combined.height==first.height+second.height);
    CHECK(std::abs(combined.width-std::max(first.width,second.width))<.001f);
}

TEST_CASE(wrapped_draw_does_not_emit_hard_separator_control_glyphs)
{
    TextHarness h;CHECK(h.init());
    ayt::ui::IRenderBackend::TextStyle style;style.wrapToBounds=true;
    style.valign=ayt::ui::IRenderBackend::TextStyle::VAlign::Top;
    const ayt::math::FRectangle bounds{20,20,780,580};
    h.ui.beginFrame();h.ui.drawText(bounds,L"MM",20,style);
    const auto one=h.ui.getPendingUiItemCountForDebug();CHECK(one>0);h.ui.endFrame();
    for(const auto* text:{L"MM\nMM",L"MM\r\nMM",L"MM\rMM",L"MM\u2028MM",L"MM\u2029MM"}){
        h.ui.beginFrame();h.ui.drawText(bounds,text,20,style);
        CHECK(h.ui.getPendingUiItemCountForDebug()==one*2);h.ui.endFrame();
    }
    h.ui.beginFrame();h.ui.drawText(bounds,L"\n\r\n\u2028",20,style);
    CHECK(h.ui.getPendingUiItemCountForDebug()==0);h.ui.endFrame();
}

TEST_CASE(ui_text_align_x_pure)
{
    using Align = ayt::ui::IRenderBackend::TextStyle::Align;
    // bounds = 100..300 (200 wide); line 60 px wide.
    CHECK(ayt::render::uiTextAlignX(Align::Left, 100.0f, 200.0f, 60.0f) == 100.0f);
    CHECK(ayt::render::uiTextAlignX(Align::Center, 100.0f, 200.0f, 60.0f) == 170.0f);
    CHECK(ayt::render::uiTextAlignX(Align::Right, 100.0f, 200.0f, 60.0f) == 240.0f);
    // Line wider than bounds clamps to the left edge.
    CHECK(ayt::render::uiTextAlignX(Align::Center, 100.0f, 200.0f, 240.0f) == 100.0f);
    CHECK(ayt::render::uiTextAlignX(Align::Right, 100.0f, 200.0f, 240.0f) == 100.0f);
}

TEST_CASE(ui_text_baseline_y_pure)
{
    using VAlign = ayt::ui::IRenderBackend::TextStyle::VAlign;
    // bounds 200..300 (100 tall), lineHeight 20, ascent 14.
    // Top: baseline = top edge + ascent.
    CHECK(ayt::render::uiTextBaselineY(VAlign::Top, 200.0f, 100.0f, 20.0f, 14.0f) == 214.0f);
    // Middle: line box centered in bounds.
    CHECK(ayt::render::uiTextBaselineY(VAlign::Middle, 200.0f, 100.0f, 20.0f, 14.0f) == 254.0f);
    // Bottom: line box flush to the bottom edge.
    CHECK(ayt::render::uiTextBaselineY(VAlign::Bottom, 200.0f, 100.0f, 20.0f, 14.0f) == 294.0f);
    // Line taller than bounds clamps to the top edge (all three agree).
    CHECK(ayt::render::uiTextBaselineY(VAlign::Top, 200.0f, 100.0f, 120.0f, 14.0f) == 214.0f);
    CHECK(ayt::render::uiTextBaselineY(VAlign::Middle, 200.0f, 100.0f, 120.0f, 14.0f) == 214.0f);
    CHECK(ayt::render::uiTextBaselineY(VAlign::Bottom, 200.0f, 100.0f, 120.0f, 14.0f) == 214.0f);
}

TEST_CASE(ui_text_styled_route_and_dispatch)
{
    TextHarness h;
    CHECK(h.init());

    h.ui.beginFrame();
    // FRectangle is (minX, minY, maxX, maxY) — a 400x130 box at (100,100).
    h.ui.drawText(ayt::math::FRectangle(100, 100, 500, 230), L"Hello", 16,
                  ayt::math::FVector4(1.0f, 1.0f, 1.0f, 1.0f));
    h.ui.endFrame();
    CHECK(h.ui.getDrawCallCount() == 1);

    h.ui.beginFrame();
    ayt::ui::IRenderBackend::TextStyle style;
    style.color  = ayt::math::FVector4(0.9f, 0.1f, 0.1f, 1.0f);
    style.align  = ayt::ui::IRenderBackend::TextStyle::Align::Center;
    style.valign = ayt::ui::IRenderBackend::TextStyle::VAlign::Top;
    h.ui.drawText(ayt::math::FRectangle(100, 100, 500, 230), L"Centered", 16, style);
    h.ui.endFrame();
    CHECK(h.ui.getDrawCallCount() == 1);
}

TEST_CASE(ui_text_measure_wrap_single_line_no_max)
{
    if (!systemFontAvailable()) {
        return;
    }
    TextHarness h;
    CHECK(h.init());

    const auto m = h.ui.measureText(L"Hello World", 16);
    CHECK(m.width > 0.0f);
    CHECK(m.height > 0.0f);
    CHECK(m.ascent > 0.0f);
    // No maxWidth: single line — height is exactly one lineHeight.
    const auto one = h.ui.measureText(L"A", 16);
    CHECK(m.height == one.height);
}

TEST_CASE(ui_text_measure_wrap_greedy_word)
{
    if (!systemFontAvailable()) {
        return;
    }
    TextHarness h;
    CHECK(h.init());

    // Two 4-char words. Wrap at ~1 word per line → exactly 2 lines.
    const float full = h.ui.measureText(L"AAAA BBBB", 16).width;
    const float word = h.ui.measureText(L"AAAA", 16).width;
    const float oneH = h.ui.measureText(L"A", 16).height;
    const float maxW = word * 1.05f;
    const auto  m    = h.ui.measureText(L"AAAA BBBB", 16, maxW);
    CHECK(m.height == oneH * 2.0f);
    CHECK(m.width <= maxW);
    CHECK(m.width > 0.0f);
    CHECK(full > maxW);  // sanity: the constraint actually binds
}

TEST_CASE(ui_text_measure_wrap_hard_break_no_spaces)
{
    if (!systemFontAvailable()) {
        return;
    }
    TextHarness h;
    CHECK(h.init());

    // 8 identical glyphs, no spaces: word wrap degrades to per-glyph
    // hard breaking. maxWidth ≈ 2.5 glyph widths → 2 per line → 4 lines.
    const float oneA  = h.ui.measureText(L"A", 16).width;
    const float oneH  = h.ui.measureText(L"A", 16).height;
    const auto  m     = h.ui.measureText(L"AAAAAAAA", 16, oneA * 2.5f);
    CHECK(m.height == oneH * 4.0f);
    CHECK(m.width <= oneA * 2.5f);
}

TEST_CASE(ui_text_measure_wrap_max_wide_enough_stays_one_line)
{
    if (!systemFontAvailable()) {
        return;
    }
    TextHarness h;
    CHECK(h.init());

    const float full = h.ui.measureText(L"Hello World", 16).width;
    const float oneH = h.ui.measureText(L"A", 16).height;
    const auto  m    = h.ui.measureText(L"Hello World", 16, full * 1.1f);
    CHECK(m.height == oneH);
    CHECK(m.width == full);
}

TEST_CASE(ui_text_line_width_letter_spacing_pure)
{
    const float adv[3] = {10.0f, 20.0f, 15.0f};
    CHECK(ayt::render::uiTextLineWidth(adv, 3, 0.0f) == 45.0f);
    // letterSpacing applies after every glyph (trailing spacing invisible
    // but keeps wrap widths == pen advances): 10+4+20+4+15+4 = 57.
    CHECK(ayt::render::uiTextLineWidth(adv, 3, 4.0f) == 57.0f);
    CHECK(ayt::render::uiTextLineWidth(adv, 0, 4.0f) == 0.0f);
}

TEST_CASE(ui_text_wrap_to_lines_pure_word_break)
{
    // "AA BB" → advances [10,10,6,10,10], space at 2, maxWidth 30.
    const float adv[5] = {10.0f, 10.0f, 6.0f, 10.0f, 10.0f};
    const std::vector<bool> spc = {false, false, true, false, false};
    std::vector<ayt::render::UiTextLineRange> lines;
    ayt::render::uiTextWrapToLines(adv, spc, 5, 30.0f, 0.0f, lines);
    CHECK(lines.size() == 2);
    // The space stays on line 1; line 2 starts after it.
    CHECK(lines[0].begin == 0);
    CHECK(lines[0].end == 3);
    CHECK(lines[0].width == 26.0f);
    CHECK(lines[1].begin == 3);
    CHECK(lines[1].end == 5);
    CHECK(lines[1].width == 20.0f);
}

TEST_CASE(ui_text_wrap_to_lines_pure_hard_break)
{
    // No spaces → per-glyph breaking (CJK degradation path).
    const float adv[4] = {10.0f, 10.0f, 10.0f, 10.0f};
    const std::vector<bool> spc(4, false);
    std::vector<ayt::render::UiTextLineRange> lines;
    ayt::render::uiTextWrapToLines(adv, spc, 4, 25.0f, 0.0f, lines);
    CHECK(lines.size() == 2);
    CHECK(lines[0].begin == 0);
    CHECK(lines[0].end == 2);
    CHECK(lines[1].begin == 2);
    CHECK(lines[1].end == 4);
}

TEST_CASE(ui_text_wrap_rechecks_the_suffix_after_a_word_break)
{
    const float advances[] = {4, 6, 23, 23};
    const std::vector<bool> spaces{false, true, false, false};
    std::vector<ayt::render::UiTextLineRange> lines;
    ayt::render::uiTextWrapToLines(advances, spaces, 4, 40.0f, 0.0f, lines);
    CHECK(lines.size() == 3);
    if (lines.size() == 3) {
        CHECK(lines[0].begin == 0 && lines[0].end == 2 && lines[0].width == 10.f);
        CHECK(lines[1].begin == 2 && lines[1].end == 3 && lines[1].width == 23.f);
        CHECK(lines[2].begin == 3 && lines[2].end == 4 && lines[2].width == 23.f);
    }

    if (!systemFontAvailable()) return;
    TextHarness h;
    const bool ready = h.init();
    CHECK(ready);
    if (!ready) return;
    ayt::ui::IRenderBackend::TextStyle style;
    style.fontFamily = L"Arial";
    const auto one = h.ui.measureText(L"W", 24, style);
    const auto wrapped = h.ui.measureText(L"i WW", 24, style, one.width * 1.75f);
    CHECK(wrapped.width == one.width);
    CHECK(wrapped.height == one.height * 3.0f);
}

TEST_CASE(ui_text_wrap_to_lines_pure_letter_spacing)
{
    // Effective widths [15,15] (10 + ls 5) → both break.
    const float adv[2] = {10.0f, 10.0f};
    const std::vector<bool> spc(2, false);
    std::vector<ayt::render::UiTextLineRange> lines;
    ayt::render::uiTextWrapToLines(adv, spc, 2, 22.0f, 5.0f, lines);
    CHECK(lines.size() == 2);
    CHECK(lines[0].width == 15.0f);
    CHECK(lines[1].width == 15.0f);
}

TEST_CASE(ui_text_wrap_to_lines_pure_no_max_single_line)
{
    const float adv[3] = {10.0f, 20.0f, 15.0f};
    const std::vector<bool> spc = {false, true, false};
    std::vector<ayt::render::UiTextLineRange> lines;
    ayt::render::uiTextWrapToLines(adv, spc, 3, 0.0f, 0.0f, lines);
    CHECK(lines.size() == 1);
    CHECK(lines[0].begin == 0);
    CHECK(lines[0].end == 3);
    CHECK(lines[0].width == 45.0f);
}

TEST_CASE(ui_text_styled_outline_shadow_letter_spacing_dispatch)
{
    if (!systemFontAvailable()) {
        return;
    }
    TextHarness h;
    CHECK(h.init());

    h.ui.beginFrame();
    ayt::ui::IRenderBackend::TextStyle style;
    style.color          = ayt::math::FVector4(1.0f, 1.0f, 1.0f, 1.0f);
    style.outlineColor   = ayt::math::FVector4(0.0f, 0.0f, 0.0f, 1.0f);
    style.outlineWidth   = 2.0f;
    style.shadowColor    = ayt::math::FVector4(0.0f, 0.0f, 0.0f, 0.5f);
    style.shadowOffset   = ayt::math::FVector2(3.0f, 3.0f);
    style.letterSpacing  = 2;
    h.ui.drawText(ayt::math::FRectangle(100, 100, 600, 230), L"Outlined Shadowed", 16, style);
    h.ui.endFrame();
    // shadow(1) + outline(4-dir) + fill(1) = 6 passes over the same
    // atlas/state → one flush run.
    CHECK(h.ui.getDrawCallCount() == 1);
}

TEST_CASE(ui_text_styled_wrap_to_bounds_dispatch)
{
    if (!systemFontAvailable()) {
        return;
    }
    TextHarness h;
    CHECK(h.init());

    h.ui.beginFrame();
    ayt::ui::IRenderBackend::TextStyle style;
    style.wrapToBounds = true;
    style.lineSpacing  = 4;
    style.valign       = ayt::ui::IRenderBackend::TextStyle::VAlign::Middle;
    // 3 words in a 120-wide box → wraps to multiple lines; block layout
    // with lineSpacing + block-centered VAlign must not crash and must
    // stay one run.
    h.ui.drawText(ayt::math::FRectangle(100, 100, 220, 300), L"AAAA BBBB CCCC", 16, style);
    h.ui.endFrame();
    CHECK(h.ui.getDrawCallCount() == 1);
}

TEST_CASE(ui_text_styled_wrap_disabled_single_line)
{
    if (!systemFontAvailable()) {
        return;
    }
    TextHarness h;
    CHECK(h.init());

    // Default (wrapToBounds false): wider-than-bounds text stays one
    // clipped line — the legacy behavior must not regress.
    h.ui.beginFrame();
    ayt::ui::IRenderBackend::TextStyle style;
    style.color = ayt::math::FVector4(1.0f, 1.0f, 1.0f, 1.0f);
    h.ui.drawText(ayt::math::FRectangle(100, 100, 160, 230), L"OverflowClippedText", 16, style);
    h.ui.endFrame();
    CHECK(h.ui.getDrawCallCount() == 1);
}

} // TEST_SUITE
