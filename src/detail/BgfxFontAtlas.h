#pragma once

#include "AYFont/IFontManager.h"
#include "AYFont/IShaper.h"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ayt::render::detail {

class BGFXAdapter;

// Uploads glyph atlas pages (512x512) to persistent bgfx textures.
class BgfxFontAtlas {
public:
    static constexpr int kAtlasWidth  = 512;
    static constexpr int kAtlasHeight = 512;

    BgfxFontAtlas();
    ~BgfxFontAtlas();

    BgfxFontAtlas(const BgfxFontAtlas&) = delete;
    BgfxFontAtlas& operator=(const BgfxFontAtlas&) = delete;

    bool initialize(BGFXAdapter& adapter);
    void shutdown(BGFXAdapter& adapter);

    // Default-family face (size-keyed; legacy path).
    ayt::font::IFont* acquireFont(int pixelSize);
    // Family-aware acquire: known family names (seeded from the default
    // system candidates in initialize) resolve to their own face; unknown
    // or null/empty family falls back to the default face at that size.
    ayt::font::IFont* acquireFont(const wchar_t* familyName, int pixelSize);
    ayt::font::IFont* acquireFont(const wchar_t* familyName, int pixelSize,
                                  int fontWeight, bool italic);
    ayt::font::IFont* fontForHandle(ayt::font::FontHandle handle) const;
    ayt::font::FontHandle handleForSize(int pixelSize) const;
    uint16_t atlasTextureIdx(ayt::font::IFont* font, size_t page) const;

    // Shape UTF-16 text with HarfBuzz (falls back to empty on failure).
    std::vector<ayt::font::ShapedGlyph> shapeText(ayt::font::IFont* font,
                                                  const std::wstring& text);
    std::vector<ayt::font::ShapedGlyph> shapeText(
        ayt::font::IFont* font, const std::wstring& text,
        ayt::font::ShapingDirection direction, const char* language = nullptr);

    struct ShapedFontRun {
        ayt::font::IFont* font = nullptr;
        size_t sourceStart = 0;
        size_t sourceLength = 0;
        std::vector<ayt::font::ShapedGlyph> glyphs;
    };

    // Shapes contiguous grapheme ranges with the first registered face that
    // covers the entire cluster. The source indices in each returned glyph
    // are document-relative, not substring-relative.
    std::vector<ShapedFontRun> shapeTextWithFallback(
        ayt::font::IFont* primary, int pixelSize, const std::wstring& text,
        ayt::font::ShapingDirection direction, const char* language = nullptr);

    // Rasterize shaped glyphs; marks atlas dirty when a new glyph index appears.
    void prepareShapedGlyphs(ayt::font::IFont* font, int pixelSize,
                             const std::vector<ayt::font::ShapedGlyph>& shaped);

    // Legacy char-path warm-up (still used if shaping fails).
    void prepareGlyphs(ayt::font::IFont* font, int pixelSize, const std::wstring& text);

    float measureShapedWidth(const std::vector<ayt::font::ShapedGlyph>& shaped) const;

    void syncAtlasToGpu(ayt::font::IFont* font);

private:
    struct FontFace {
        std::wstring path;
        int faceIndex = 0;

        bool empty() const { return path.empty(); }
        std::wstring key() const { return path + L":" + std::to_wstring(faceIndex); }
    };

    ayt::font::IFont* registerFontForSize(int pixelSize);
    bool tryRegisterFont(int pixelSize, const FontFace& face);
    ayt::font::FontHandle registerFace(const std::wstring& name, const FontFace& face, int pixelSize);
    ayt::font::IAYShaper* acquireShaper(ayt::font::IFont* font);
    void trackLegacyGlyph(ayt::font::IFont& font, const ayt::font::GlyphInfo* glyph,
                          uint64_t key);
    void ensureFallbackFonts(int pixelSize, ayt::font::IFont* primary);

    struct FamilyFaces {
        FontFace regular;
        FontFace bold;
        FontFace italic;
        FontFace boldItalic;
    };

    struct FontGpuPage {
        uint16_t textureIdx = UINT16_MAX;
        bool dirty = true;
        uint64_t revision = 0;
    };
    static bool ensureGpuAtlas(FontGpuPage& page);

    struct FontGpuAtlas {
        std::vector<FontGpuPage> pages;
        std::unordered_set<uint64_t> knownLegacyGlyphs;
    };

    std::unique_ptr<ayt::font::IFontManager> _fontManager;
    std::unordered_map<int, ayt::font::FontHandle> _fontsBySize;
    FontFace _defaultFace;
    // Family and style resolve to an individual font file face.
    std::unordered_map<std::wstring, FamilyFaces> _familyFaces;
    std::unordered_map<std::wstring, ayt::font::FontHandle> _fontsByFaceRequest;
    std::unordered_map<int, std::unique_ptr<ayt::font::IAYShaper>> _shapersByFontId;
    std::unordered_map<int, FontGpuAtlas> _gpuAtlases;
    std::vector<uint8_t> _bgraScratch;
    std::unordered_map<int, std::vector<ayt::font::FontHandle>> _fallbackFontsBySize;
    BGFXAdapter*         _adapter         = nullptr;
};

} // namespace ayt::render::detail
