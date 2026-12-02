#include "detail/BgfxFontAtlas.h"

#include "detail/BGFXAdapter.h"

#include "AYFont/SystemFontDiscovery.h"
#include "AYUI/UnicodeText.h"

#include <AYCore/CoreUtility.h>

#include <bgfx/bgfx.h>

#include <cstdio>
#include <cwctype>
#include <filesystem>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <Windows.h>
#endif

namespace ayt::render::detail {

namespace {

constexpr uint16_t kInvalidIdx = UINT16_MAX;

bool fileExists(const wchar_t* path)
{
    if (path == nullptr || path[0] == L'\0') {
        return false;
    }
    std::error_code ec;
    return std::filesystem::is_regular_file(std::filesystem::path(path), ec);
}

std::wstring normalizedFamily(std::wstring value)
{
    std::transform(value.begin(), value.end(), value.begin(), [](wchar_t ch) {
        return static_cast<wchar_t>(std::towlower(ch));
    });
    return value;
}

uint32_t nextTextCodePoint(const std::wstring& text, size_t& index)
{
    const uint32_t first = static_cast<uint32_t>(text[index++]);
    if constexpr (sizeof(wchar_t) == 2) {
        if (first >= 0xD800u && first <= 0xDBFFu && index < text.size()) {
            const uint32_t second = static_cast<uint32_t>(text[index]);
            if (second >= 0xDC00u && second <= 0xDFFFu) {
                ++index;
                return 0x10000u + ((first - 0xD800u) << 10u) + (second - 0xDC00u);
            }
        }
        if (first >= 0xD800u && first <= 0xDFFFu) return 0xFFFDu;
    }
    return first;
}

constexpr uint32_t scriptTag(char a, char b, char c, char d)
{
    return (uint32_t(a) << 24u) | (uint32_t(b) << 16u) | (uint32_t(c) << 8u) | uint32_t(d);
}

bool isNeutralScript(uint32_t script)
{
    return script == 0 || script == scriptTag('Z', 'y', 'y', 'y')  // Common
        || script == scriptTag('Z', 'i', 'n', 'h')                 // Inherited
        || script == scriptTag('Z', 'z', 'z', 'z');                // Unknown
}

} // namespace

BgfxFontAtlas::BgfxFontAtlas() = default;

BgfxFontAtlas::~BgfxFontAtlas()
{
    if (_adapter != nullptr) {
        shutdown(*_adapter);
    }
}

bool BgfxFontAtlas::initialize(BGFXAdapter& adapter)
{
    if (_fontManager != nullptr) {
        return true;
    }

    _adapter = &adapter;
    _fontManager.reset(ayt::font::createFontManager());
    if (_fontManager == nullptr) {
        std::fprintf(stderr, "[BgfxFontAtlas] createFontManager failed\n");
        return false;
    }

    static const wchar_t* kCandidates[] = {
        // Prefer a CJK-capable face so TextInput / labels can show Chinese.
        // Segoe UI / Arial alone render missing glyphs as tofu (□□□□).
        L"C:\\Windows\\Fonts\\msyh.ttc",
        L"C:\\Windows\\Fonts\\msyhbd.ttc",
        L"C:\\Windows\\Fonts\\simsun.ttc",
        L"C:\\Windows\\Fonts\\segoeui.ttf",
        L"C:\\Windows\\Fonts\\arial.ttf",
    };

    bool registered = false;
    for (const wchar_t* path : kCandidates) {
        if (tryRegisterFont(14, {path})) {
            registered = true;
            break;
        }
    }

    if (!registered) {
        static const wchar_t* kPortableDefaults[] = {
            L"Noto Sans CJK SC", L"Noto Sans", L"DejaVu Sans",
            L"Liberation Sans", L"Arial"
        };
        for (const wchar_t* family : kPortableDefaults) {
            if (const ayt::font::SystemFontFace* face =
                    ayt::font::matchSystemFont(family, 400, false)) {
                if (tryRegisterFont(14, {face->path, face->faceIndex})) {
                    registered = true;
                    break;
                }
            }
        }
    }

    if (!registered) {
        std::fprintf(stderr, "[BgfxFontAtlas] no UI font registered\n");
        return false;
    }

    // Seed the family → path table for getFontHandle(familyName, size).
    // Only families whose file actually exists are mapped (same existence
    // check tryRegisterFont uses); anything else falls back to the default
    // face at that size.
    static const struct {
        const wchar_t* family;
        const wchar_t* regular;
        const wchar_t* bold;
        const wchar_t* italic;
        const wchar_t* boldItalic;
        int collectionIndex = 0;
    } kFamilyPaths[] = {
        {L"Microsoft YaHei", L"C:\\Windows\\Fonts\\msyh.ttc",
         L"C:\\Windows\\Fonts\\msyhbd.ttc", nullptr, nullptr},
        {L"Microsoft YaHei UI", L"C:\\Windows\\Fonts\\msyh.ttc",
         L"C:\\Windows\\Fonts\\msyhbd.ttc", nullptr, nullptr, 1},
        {L"SimSun", L"C:\\Windows\\Fonts\\simsun.ttc", nullptr, nullptr, nullptr},
        {L"Segoe UI", L"C:\\Windows\\Fonts\\segoeui.ttf",
         L"C:\\Windows\\Fonts\\segoeuib.ttf",
         L"C:\\Windows\\Fonts\\segoeuii.ttf",
         L"C:\\Windows\\Fonts\\segoeuiz.ttf"},
        {L"Arial", L"C:\\Windows\\Fonts\\arial.ttf",
         L"C:\\Windows\\Fonts\\arialbd.ttf",
         L"C:\\Windows\\Fonts\\ariali.ttf",
         L"C:\\Windows\\Fonts\\arialbi.ttf"},
    };
    for (const auto& entry : kFamilyPaths) {
        if (!fileExists(entry.regular)) continue;
        FamilyFaces faces;
        faces.regular = {entry.regular, entry.collectionIndex};
        if (fileExists(entry.bold)) faces.bold = {entry.bold, entry.collectionIndex};
        if (fileExists(entry.italic)) faces.italic = {entry.italic, entry.collectionIndex};
        if (fileExists(entry.boldItalic)) faces.boldItalic = {entry.boldItalic, entry.collectionIndex};
        _familyFaces[normalizedFamily(entry.family)] = std::move(faces);
    }

    // Fill the same family table from platform font discovery. This is the
    // primary path on Linux/macOS and also exposes installed Windows fonts
    // beyond the small compatibility list above.
    for (const ayt::font::SystemFontFace& entry : ayt::font::discoverSystemFonts()) {
        FamilyFaces& faces = _familyFaces[normalizedFamily(entry.family)];
        const FontFace face{entry.path, entry.faceIndex};
        if (entry.italic) {
            if (entry.weight >= 600) {
                if (faces.boldItalic.empty()) faces.boldItalic = face;
            } else if (faces.italic.empty()) {
                faces.italic = face;
            }
        } else if (entry.weight >= 600) {
            if (faces.bold.empty()) faces.bold = face;
        } else if (faces.regular.empty()
                   || std::abs(entry.weight - 400) < 100) {
            faces.regular = face;
        }
    }

    const auto* defaultFont = acquireFont(14);
    if (defaultFont == nullptr
        || !ensureGpuAtlas(_gpuAtlases[defaultFont->getHandle().id].pages.emplace_back())) {
        std::fprintf(stderr, "[BgfxFontAtlas] atlas texture creation failed\n");
        return false;
    }
    return true;
}

void BgfxFontAtlas::shutdown(BGFXAdapter& adapter)
{
    if (adapter.isInitialized()) {
        for (const auto& [id, atlas] : _gpuAtlases) {
            for (const auto& page : atlas.pages) {
                if (page.textureIdx != kInvalidIdx) {
                    adapter.destroy(bgfx::TextureHandle{page.textureIdx});
                }
            }
        }
    }
    _gpuAtlases.clear();
    _bgraScratch.clear();

    _shapersByFontId.clear();

    if (_fontManager != nullptr) {
        _fontManager->releaseAll();
        _fontManager.reset();
    }

    _fontsBySize.clear();
    _defaultFace = {};
    _familyFaces.clear();
    _fontsByFaceRequest.clear();
    _fallbackFontsBySize.clear();
    _adapter    = nullptr;
}

ayt::font::FontHandle BgfxFontAtlas::registerFace(const std::wstring& name,
                                                 const FontFace& face, int pixelSize)
{
    ayt::font::IFontDesc desc;
    desc.name = name;
    desc.path = face.path;
    desc.baseSize = pixelSize;
    desc.faceIndex = face.faceIndex;
    desc.preloadLatin = false;
    desc.preloadDigits = false;
    return _fontManager->registerFont(desc);
}

bool BgfxFontAtlas::tryRegisterFont(int pixelSize, const FontFace& face)
{
    if (!fileExists(face.path.c_str())) {
        return false;
    }

    wchar_t name[32] = {};
#if defined(_WIN32)
    swprintf_s(name, L"UI_%d", pixelSize);
#else
    swprintf(name, sizeof(name) / sizeof(name[0]), L"UI_%d", pixelSize);
#endif
    const ayt::font::FontHandle handle = registerFace(name, face, pixelSize);
    if (!handle.isValid()) {
        return false;
    }

    _fontManager->preloadFont(handle);
    if (!_fontManager->getFont(handle)) return false;
    _fontsBySize[pixelSize] = handle;
    if (pixelSize == 14) _defaultFace = face;
    return true;
}

ayt::font::IFont* BgfxFontAtlas::registerFontForSize(int pixelSize)
{
    const auto existing = _fontsBySize.find(pixelSize);
    if (existing != _fontsBySize.end()) {
        return _fontManager->getFont(existing->second);
    }

    const auto baseIt = _fontsBySize.find(14);
    if (baseIt == _fontsBySize.end()) {
        return nullptr;
    }

    if (_defaultFace.empty() || !tryRegisterFont(pixelSize, _defaultFace)) {
        return _fontManager->getFont(baseIt->second);
    }

    return _fontManager->getFont(_fontsBySize[pixelSize]);
}

ayt::font::IFont* BgfxFontAtlas::acquireFont(int pixelSize)
{
    if (_fontManager == nullptr || pixelSize <= 0) {
        return nullptr;
    }

    const auto it = _fontsBySize.find(pixelSize);
    if (it != _fontsBySize.end()) {
        return _fontManager->getFont(it->second);
    }

    return registerFontForSize(pixelSize);
}

ayt::font::IFont* BgfxFontAtlas::acquireFont(const wchar_t* familyName, int pixelSize)
{
    return acquireFont(familyName, pixelSize, 400, false);
}

ayt::font::IFont* BgfxFontAtlas::acquireFont(const wchar_t* familyName,
                                              int pixelSize,
                                              int fontWeight,
                                              bool italic)
{
    if (_fontManager == nullptr || pixelSize <= 0) return nullptr;
    const bool bold = fontWeight >= 600;
    std::wstring family = familyName != nullptr ? familyName : L"";
    if (family.empty() && !bold && !italic) return acquireFont(pixelSize);
    if (family.empty()) {
        if (_familyFaces.find(normalizedFamily(L"Microsoft YaHei UI")) != _familyFaces.end()) {
            family = L"Microsoft YaHei UI";
        } else {
            return acquireFont(pixelSize);
        }
    }

    const int requestedWeight = std::clamp(fontWeight, 100, 900);
    const auto familyKey = normalizedFamily(family);
    const std::wstring requestKey = familyKey + L"|" + std::to_wstring(pixelSize)
        + L"|" + std::to_wstring(requestedWeight) + L"|" + std::to_wstring(italic ? 1 : 0);
    const auto existing = _fontsByFaceRequest.find(requestKey);
    if (existing != _fontsByFaceRequest.end()) {
        return _fontManager->getFont(existing->second);
    }

    FontFace installedFace;
    const FontFace* face = &installedFace;
    if (const auto* installed = ayt::font::matchSystemFont(family, requestedWeight, italic)) {
        installedFace = {installed->path, installed->faceIndex};
    } else {
        const auto facesIt = _familyFaces.find(familyKey);
        if (facesIt == _familyFaces.end()) return acquireFont(pixelSize);
        const auto& faces = facesIt->second;
        face = &faces.regular;
        if (bold && italic && !faces.boldItalic.empty()) face = &faces.boldItalic;
        else if (bold && !faces.bold.empty()) face = &faces.bold;
        else if (italic && !faces.italic.empty()) face = &faces.italic;
    }
    if (face->empty()) return acquireFont(pixelSize);

    wchar_t name[128] = {};
#if defined(_WIN32)
    swprintf_s(name, L"UI_%ls_%d_%d_%d", family.c_str(), pixelSize,
               requestedWeight, italic ? 1 : 0);
#else
    swprintf(name, sizeof(name) / sizeof(name[0]), L"UI_%ls_%d_%d_%d",
             family.c_str(), pixelSize, requestedWeight, italic ? 1 : 0);
#endif
    const ayt::font::FontHandle handle = registerFace(std::wstring(name) + L"|" + face->key(), *face, pixelSize);
    if (!handle.isValid() || _fontManager->getFont(handle) == nullptr) {
        return acquireFont(pixelSize);
    }
    _fontManager->preloadFont(handle);
    if (ayt::font::IFont* loaded = _fontManager->getFont(handle);
        loaded != nullptr && loaded->hasVariationAxes()) {
        // CSS weight maps directly to the standard OpenType wght axis.
        // Fonts without that axis simply keep their default instance.
        (void)loaded->setVariationAxis(L"wght", static_cast<float>(requestedWeight));
    }
    _fontsByFaceRequest[requestKey] = handle;
    return _fontManager->getFont(handle);
}

ayt::font::IFont* BgfxFontAtlas::fontForHandle(ayt::font::FontHandle handle) const
{
    if (_fontManager == nullptr || !handle.isValid()) {
        return nullptr;
    }
    return _fontManager->getFont(handle);
}

ayt::font::FontHandle BgfxFontAtlas::handleForSize(int pixelSize) const
{
    const auto it = _fontsBySize.find(pixelSize);
    if (it == _fontsBySize.end()) {
        return ayt::font::FontHandle{};
    }
    return it->second;
}

ayt::font::IAYShaper* BgfxFontAtlas::acquireShaper(ayt::font::IFont* font)
{
    if (font == nullptr) {
        return nullptr;
    }
    const int id = font->getHandle().id;
    const auto it = _shapersByFontId.find(id);
    if (it != _shapersByFontId.end()) {
        return it->second.get();
    }

    ayt::font::IAYShaper* raw = ayt::font::createShaper(font);
    if (raw == nullptr) {
        return nullptr;
    }
    _shapersByFontId[id].reset(raw);
    return raw;
}

std::vector<ayt::font::ShapedGlyph> BgfxFontAtlas::shapeText(ayt::font::IFont* font,
                                                             const std::wstring& text)
{
    return shapeText(font, text, ayt::font::ShapingDirection::Auto, nullptr);
}

std::vector<ayt::font::ShapedGlyph> BgfxFontAtlas::shapeText(
    ayt::font::IFont* font, const std::wstring& text,
    ayt::font::ShapingDirection direction, const char* language, uint32_t script)
{
    if (font == nullptr || text.empty()) {
        return {};
    }
    ayt::font::IAYShaper* shaper = acquireShaper(font);
    if (shaper == nullptr) {
        return {};
    }
    ayt::font::ShapingOptions options;
    options.direction = direction;
    options.script = script;
    options.language = language;
    return shaper->shapeWithOptions(text.c_str(), static_cast<int>(text.size()), options);
}

void BgfxFontAtlas::ensureFallbackFonts(int pixelSize, ayt::font::IFont* primary)
{
    if (_fontManager == nullptr || primary == nullptr
        || _fallbackFontsBySize.find(pixelSize) != _fallbackFontsBySize.end()) return;

    std::vector<const ayt::font::SystemFontFace*> candidates;
    for (const auto& face : ayt::font::discoverSystemFonts()) {
        // One upright regular/variable face per family is enough for glyph
        // coverage. The requested style remains on the primary face.
        if (!face.italic && face.weight >= 300 && face.weight <= 500) {
            candidates.push_back(&face);
        }
    }
    auto priority = [](const ayt::font::SystemFontFace* face) {
        const std::wstring name = normalizedFamily(face->family);
        if (face->color || name.find(L"emoji") != std::wstring::npos) return 0;
        if (name.find(L"symbol") != std::wstring::npos) return 1;
        if (name.find(L"cjk") != std::wstring::npos
            || name.find(L"yahei") != std::wstring::npos
            || name.find(L"simsun") != std::wstring::npos) return 2;
        if (name.find(L"noto sans") != std::wstring::npos) return 3;
        return 4;
    };
    std::stable_sort(candidates.begin(), candidates.end(), [&](const auto* a, const auto* b) {
        return priority(a) < priority(b);
    });

    std::vector<ayt::font::FontHandle> handles;
    std::unordered_set<std::wstring> families;
    for (const auto* face : candidates) {
        if (handles.size() >= 32u) break;
        const std::wstring familyKey = normalizedFamily(face->family);
        if (!families.insert(familyKey).second) continue;
        const FontFace source{face->path, face->faceIndex};
        const std::wstring key = L"fallback|" + source.key() + L"|" + std::to_wstring(pixelSize);
        ayt::font::FontHandle handle;
        const auto existing = _fontsByFaceRequest.find(key);
        if (existing != _fontsByFaceRequest.end()) {
            handle = existing->second;
        } else {
            const std::wstring name = L"UI_Fallback_" + std::to_wstring(pixelSize)
                + L"_" + std::to_wstring(handles.size());
            handle = registerFace(name, source, pixelSize);
            if (handle.isValid()) _fontsByFaceRequest[key] = handle;
        }
        if (handle.isValid() && handle != primary->getHandle()) handles.push_back(handle);
    }
    _fallbackFontsBySize[pixelSize] = handles;
    _fontManager->setFallbackChain(primary->getHandle(), handles);
}

std::vector<BgfxFontAtlas::ShapedFontRun> BgfxFontAtlas::shapeTextWithFallback(
    ayt::font::IFont* primary, int pixelSize, const std::wstring& text,
    ayt::font::ShapingDirection direction, const char* language)
{
    std::vector<ShapedFontRun> result;
    if (primary == nullptr || text.empty() || _fontManager == nullptr) return result;
    ensureFallbackFonts(pixelSize, primary);
    using FontDirection = ayt::font::ShapingDirection;
    using TextDirection = ayt::ui::TextDirection;
    const auto paragraphDirection = direction == FontDirection::Auto ? TextDirection::Auto
        : direction == FontDirection::RightToLeft ? TextDirection::RightToLeft : TextDirection::LeftToRight;
    const auto analysis = ayt::ui::analyzeUnicodeText(text, paragraphDirection);
    const auto* scriptDetector = acquireShaper(primary);
    struct LogicalRun {
        ShapedFontRun shaped;
        uint32_t script;
        uint8_t bidiLevel;
    };
    std::vector<LogicalRun> logicalRuns;
    std::vector<size_t> runByCluster;
    runByCluster.reserve(analysis.clusters.size());
    for (const auto& cluster : analysis.clusters) {
        ayt::font::IFont* selected = primary;
        std::vector<ayt::font::IFont*> candidates{primary};
        const auto fallbackIt = _fallbackFontsBySize.find(pixelSize);
        if (fallbackIt != _fallbackFontsBySize.end()) {
            for (const auto handle : fallbackIt->second) {
                if (ayt::font::IFont* candidate = _fontManager->getFont(handle)) {
                    candidates.push_back(candidate);
                }
            }
        }
        auto covers = [&](ayt::font::IFont* candidate) {
            bool coversCluster = true;
            bool sawRequiredCodePoint = false;
            size_t cpIndex = cluster.textStart;
            while (cpIndex < cluster.textStart + cluster.textLength) {
                const uint32_t cp = nextTextCodePoint(text, cpIndex);
                // Joiners and variation selectors are shaping controls and
                // legitimately have no cmap glyph of their own.
                if (cp == 0x200Du || (cp >= 0xFE00u && cp <= 0xFE0Fu)
                    || (cp >= 0xE0100u && cp <= 0xE01EFu)) continue;
                sawRequiredCodePoint = true;
                if (!candidate->hasGlyph(cp)) { coversCluster = false; break; }
            }
            return coversCluster && sawRequiredCodePoint;
        };
        bool foundCoveringFace = false;
        for (ayt::font::IFont* candidate : candidates) {
            if (!covers(candidate)) continue;
            selected = candidate;
            foundCoveringFace = true;
            break;
        }
        // Uncommon scripts should not depend on falling inside a fixed
        // startup shortlist. Resolve the first matching installed family on
        // demand, then cache its handle in this size's fallback set.
        if (!foundCoveringFace) {
            for (const auto& face : ayt::font::discoverSystemFonts()) {
                if (face.italic || face.weight < 300 || face.weight > 500) continue;
                ayt::font::IFont* candidate = acquireFont(
                    face.family.c_str(), pixelSize, 400, false);
                if (candidate == nullptr || !covers(candidate)) continue;
                selected = candidate;
                foundCoveringFace = true;
                auto& handles = _fallbackFontsBySize[pixelSize];
                if (std::find(handles.begin(), handles.end(), candidate->getHandle()) == handles.end()) {
                    handles.push_back(candidate->getHandle());
                    _fontManager->setFallbackChain(primary->getHandle(), handles);
                }
                break;
            }
        }
        uint32_t script = scriptDetector ? scriptDetector->getScript(
            text.data() + cluster.textStart, static_cast<int>(cluster.textLength)) : 0;
        if (isNeutralScript(script)) script = 0;
        if (!logicalRuns.empty() && logicalRuns.back().shaped.font == selected
            && logicalRuns.back().bidiLevel == cluster.bidiLevel
            && (script == 0 || logicalRuns.back().script == 0 || logicalRuns.back().script == script)) {
            auto& previous = logicalRuns.back();
            previous.shaped.sourceLength += cluster.textLength;
            if (previous.script == 0) previous.script = script;
        } else {
            logicalRuns.push_back({{selected, cluster.textStart, cluster.textLength, {}},
                                   script, cluster.bidiLevel});
        }
        runByCluster.push_back(logicalRuns.size() - 1);
    }

    const auto order = ayt::ui::reorderUnicodeClusters(analysis, 0, analysis.clusters.size());
    size_t previous = logicalRuns.size();
    for (const size_t clusterIndex : order) {
        const size_t index = runByCluster[clusterIndex];
        if (index == previous) continue;
        previous = index;
        auto& logical = logicalRuns[index];
        auto& run = logical.shaped;
        const std::wstring span = text.substr(run.sourceStart, run.sourceLength);
        const auto runDirection = (logical.bidiLevel & 1u) ? FontDirection::RightToLeft : FontDirection::LeftToRight;
        run.glyphs = shapeText(run.font, span, runDirection, language, logical.script);
        for (auto& glyph : run.glyphs) glyph.charIndex += static_cast<uint32_t>(run.sourceStart);
        if (!run.glyphs.empty()) result.push_back(std::move(run));
    }
    return result;
}

void BgfxFontAtlas::prepareShapedGlyphs(ayt::font::IFont* font, int pixelSize,
                                        const std::vector<ayt::font::ShapedGlyph>& shaped)
{
    if (font == nullptr) {
        return;
    }
    for (const ayt::font::ShapedGlyph& sg : shaped) {
        constexpr uint64_t byGlyphIndex = uint64_t{1} << 32u;
        trackLegacyGlyph(*font, font->getGlyphByIndex(sg.glyphIndex),
                         byGlyphIndex | sg.glyphIndex);
    }
}

void BgfxFontAtlas::trackLegacyGlyph(ayt::font::IFont& font,
                                    const ayt::font::GlyphInfo* glyph, uint64_t key)
{
    if (glyph == nullptr || glyph->metrics.width <= 0 || glyph->metrics.height <= 0
        || glyph->atlasPage >= font.getAtlasPageCount()
        || font.getAtlasPageRevision(glyph->atlasPage) != 0) return;

    FontGpuAtlas& atlas = _gpuAtlases[font.getHandle().id];
    if (atlas.knownLegacyGlyphs.insert(key).second) {
        if (glyph->atlasPage >= atlas.pages.size()) atlas.pages.resize(glyph->atlasPage + 1u);
        atlas.pages[glyph->atlasPage].dirty = true;
    }
}

void BgfxFontAtlas::prepareGlyphs(ayt::font::IFont* font, int pixelSize, const std::wstring& text)
{
    if (font == nullptr) {
        return;
    }

    for (size_t index = 0; index < text.size();) {
        const uint32_t codepoint = nextTextCodePoint(text, index);
        trackLegacyGlyph(*font, font->getGlyph(codepoint), codepoint);
    }
}

float BgfxFontAtlas::measureShapedWidth(const std::vector<ayt::font::ShapedGlyph>& shaped) const
{
    float width = 0.0f;
    for (const ayt::font::ShapedGlyph& sg : shaped) {
        width += static_cast<float>(sg.xAdvance) / 64.0f;
    }
    return width;
}

bool BgfxFontAtlas::ensureGpuAtlas(FontGpuPage& page)
{
    if (page.textureIdx != kInvalidIdx) return true;
    const bgfx::TextureHandle handle = bgfx::createTexture2D(
        static_cast<uint16_t>(kAtlasWidth), static_cast<uint16_t>(kAtlasHeight), false, 1,
        bgfx::TextureFormat::BGRA8,
        BGFX_TEXTURE_NONE | BGFX_SAMPLER_MIN_POINT | BGFX_SAMPLER_MAG_POINT,
        nullptr);
    if (!bgfx::isValid(handle)) return false;
    page.textureIdx = handle.idx;
    return true;
}

uint16_t BgfxFontAtlas::atlasTextureIdx(ayt::font::IFont* font, size_t page) const
{
    if (font == nullptr || page >= font->getAtlasPageCount()) return kInvalidIdx;
    const auto it = _gpuAtlases.find(font->getHandle().id);
    if (it == _gpuAtlases.end() || page >= it->second.pages.size()) return kInvalidIdx;
    const auto& gpuPage = it->second.pages[page];
    return gpuPage.dirty ? kInvalidIdx : gpuPage.textureIdx;
}

void BgfxFontAtlas::syncAtlasToGpu(ayt::font::IFont* font)
{
    if (font == nullptr) return;
    const auto pageCount = font->getAtlasPageCount();
    FontGpuAtlas& atlas = _gpuAtlases[font->getHandle().id];
    if (atlas.pages.size() < pageCount) atlas.pages.resize(pageCount);

    constexpr size_t pixelCount = static_cast<size_t>(kAtlasWidth) * kAtlasHeight;
    constexpr uint32_t uploadBytes = static_cast<uint32_t>(pixelCount * 4u);
    const bool bgra = font->getAtlasBytesPerPixel() == 4;
    for (size_t index = 0; index < pageCount; ++index) {
        auto& page = atlas.pages[index];
        const auto revision = font->getAtlasPageRevision(index);
        if (!page.dirty && page.revision == revision) continue;
        const auto* pixels = static_cast<const uint8_t*>(font->getAtlasPagePixels(index));
        if (pixels == nullptr || !ensureGpuAtlas(page)) continue;

        if (!bgra) {
            _bgraScratch.resize(uploadBytes);
            for (size_t i = 0; i < pixelCount; ++i) {
                const size_t dst = i * 4u;
                _bgraScratch[dst + 0] = 255;
                _bgraScratch[dst + 1] = 255;
                _bgraScratch[dst + 2] = 255;
                _bgraScratch[dst + 3] = pixels[i];
            }
            pixels = _bgraScratch.data();
        }

        const bgfx::Memory* mem = bgfx::copy(pixels, uploadBytes);
        bgfx::updateTexture2D(bgfx::TextureHandle{page.textureIdx}, 0, 0, 0, 0,
                              static_cast<uint16_t>(kAtlasWidth), static_cast<uint16_t>(kAtlasHeight),
                              mem);
        page.revision = revision;
        page.dirty = false;
    }
}

} // namespace ayt::render::detail
