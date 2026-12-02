#pragma once

#include "AYRenderer/RenderTypes.h"

namespace ayt::render
{

// CM-1 (2026-08-11) — 2D lane shader source, shared by the tilemap
// and sprite paths (a sprite is a "source rect = authored rect" single
// quad). Compiles at runtime through the standard phoskia →
// AYShadercDriver → shaderc.exe → bgfx Program chain — zero CMake
// involvement (same shape as kSimpleLitShadowPhoskiaSource in
// AYRenderer/ShadowShaderSources.h).
//
// Per-draw uniforms (uploaded by Forward2DOpaquePass::execute from
// the DrawPayload2D):
//   - srcRect : UV-space source rect (min corner, max corner)
//   - tint    : per-instance color
//   - flip    : x = flip horizontal, y = flip vertical
//
// V-axis convention: AY2D tileUV is origin-bottom-left
// (AY2D/TileSamplerUV.h:75-80), so the fragment flips V once before
// sampling — tile source rects authored with row 0 = bottom land
// correctly.
inline constexpr const char* kTilemapPhoskiaSource = R"(
material Tilemap2D {
    texture2d albedoMap
    property srcRect = vec4(0.0, 0.0, 1.0, 1.0)
    property tint    = vec4(1.0, 1.0, 1.0, 1.0)
    property flip    = vec4(0.0, 0.0, 0.0, 0.0)

    vertex {
        in pos : position
        in uv  : texcoord
        out uvOut : texcoord = uv
        return modelViewProjection * vec4(pos, 1.0)
    }
    fragment {
        in uvOut : texcoord
        let v = 1.0 - uvOut.y
        let u = mix(uvOut.x, 1.0 - uvOut.x, flip.x)
        let vv = mix(v, 1.0 - v, flip.y)
        let uvInRect = vec2(mix(srcRect.x, srcRect.z, u), mix(srcRect.y, srcRect.w, vv))
        let albedo = sample(albedoMap, uvInRect) * tint
        return vec4(albedo.rgb, albedo.a)
    }
}
)";

/// Optional avatar-layer alpha mask. The mask alpha uses the same UV layout
/// as the active albedo atlas/variant; the author supplies matching artwork.
/// This material works with both rigid Sprite quads and BakedAtlas mesh UVs.
/// BakedAtlas samples both textures directly with the final mesh UVs.
inline constexpr const char* kPuppetMasked2DPhoskiaSource = R"(
material PuppetMasked2D {
    texture2d albedoMap
    texture2d maskMap
    property srcRect = vec4(0.0, 0.0, 1.0, 1.0)
    property tint    = vec4(1.0, 1.0, 1.0, 1.0)
    property flip    = vec4(0.0, 0.0, 0.0, 0.0)
    property uvMapping = vec4(0.0, 0.0, 0.0, 0.0)
    vertex {
        in pos : position
        in uv  : texcoord
        out uvOut : texcoord = uv
        return modelViewProjection * vec4(pos, 1.0)
    }
    fragment {
        in uvOut : texcoord
        let v = 1.0 - uvOut.y
        let u = mix(uvOut.x, 1.0 - uvOut.x, flip.x)
        let vv = mix(v, 1.0 - v, flip.y)
        let uvInRect = vec2(mix(srcRect.x, srcRect.z, u), mix(srcRect.y, srcRect.w, vv))
        let atlasUv = mix(uvInRect, uvOut, uvMapping.x)
        let albedo = sample(albedoMap, atlasUv) * tint
        let coverage = sample(maskMap, atlasUv).a
        return vec4(albedo.rgb, albedo.a * coverage)
    }
}
)";

// Sprite-only opt-in filter for pixel artwork presented at a non-integer
// screen scale. It reconstructs a stable texel footprint from screen-space
// derivatives before the normal bilinear sample. This keeps moving camera
// edges from alternating between different texel blends while preserving
// smooth subpixel motion. `albedoTexel.xy` is the inverse source texture size
// uploaded by Forward2DOpaquePass.
inline constexpr const char* kSpriteRetroAaPhoskiaSource = R"(
material SpriteRetroAA {
    texture2d albedoMap
    uniform vec4 albedoTexel
    property srcRect = vec4(0.0, 0.0, 1.0, 1.0)
    property tint    = vec4(1.0, 1.0, 1.0, 1.0)
    property flip    = vec4(0.0, 0.0, 0.0, 0.0)

    vertex {
        in pos : position
        in uv  : texcoord
        out uvOut : texcoord = uv
        return modelViewProjection * vec4(pos, 1.0)
    }
    fragment {
        in uvOut : texcoord
        let v = 1.0 - uvOut.y
        let u = mix(uvOut.x, 1.0 - uvOut.x, flip.x)
        let vv = mix(v, 1.0 - v, flip.y)
        let uvInRect = vec2(mix(srcRect.x, srcRect.z, u), mix(srcRect.y, srcRect.w, vv))
        let pixel = vec2(uvInRect.x / albedoTexel.x, uvInRect.y / albedoTexel.y)
        let center = vec2(floor(pixel.x + 0.5), floor(pixel.y + 0.5))
        let footprint = fwidth(pixel)
        let offset = vec2(clamp((pixel.x - center.x) / max(footprint.x, 0.0001), -0.5, 0.5),
                          clamp((pixel.y - center.y) / max(footprint.y, 0.0001), -0.5, 0.5))
        let stableUv = vec2((center.x + offset.x) * albedoTexel.x,
                            (center.y + offset.y) * albedoTexel.y)
        let minUv = vec2(srcRect.x + albedoTexel.x * 0.5,
                         srcRect.y + albedoTexel.y * 0.5)
        let maxUv = vec2(srcRect.z - albedoTexel.x * 0.5,
                         srcRect.w - albedoTexel.y * 0.5)
        let clampedUv = vec2(clamp(stableUv.x, minUv.x, maxUv.x),
                             clamp(stableUv.y, minUv.y, maxUv.y))
        let albedo = sample(albedoMap, clampedUv) * tint
        return vec4(albedo.rgb, albedo.a)
    }
}
)";

// Sprite-only nearest-texel sampling. The atlas texture may be bilinear;
// sampling its texel center yields a hard pixel edge without changing shared
// sampler state. Clamp within the source rectangle to avoid bleeding from an
// adjacent trimmed frame at UV boundaries. `albedoTexel.xy` is supplied by
// Forward2DOpaquePass from the resident atlas dimensions.
inline constexpr const char* kSpriteNearestPhoskiaSource = R"(
material SpriteNearest {
    texture2d albedoMap
    uniform vec4 albedoTexel
    property srcRect = vec4(0.0, 0.0, 1.0, 1.0)
    property tint    = vec4(1.0, 1.0, 1.0, 1.0)
    property flip    = vec4(0.0, 0.0, 0.0, 0.0)

    vertex {
        in pos : position
        in uv  : texcoord
        out uvOut : texcoord = uv
        return modelViewProjection * vec4(pos, 1.0)
    }
    fragment {
        in uvOut : texcoord
        let v = 1.0 - uvOut.y
        let u = mix(uvOut.x, 1.0 - uvOut.x, flip.x)
        let vv = mix(v, 1.0 - v, flip.y)
        let uvInRect = vec2(mix(srcRect.x, srcRect.z, u), mix(srcRect.y, srcRect.w, vv))
        let minUv = vec2(srcRect.x + albedoTexel.x * 0.5,
                         srcRect.y + albedoTexel.y * 0.5)
        let maxUv = vec2(srcRect.z - albedoTexel.x * 0.5,
                         srcRect.w - albedoTexel.y * 0.5)
        let clampedUv = vec2(clamp(uvInRect.x, minUv.x, maxUv.x),
                             clamp(uvInRect.y, minUv.y, maxUv.y))
        let texel = vec2(floor(clampedUv.x / albedoTexel.x),
                         floor(clampedUv.y / albedoTexel.y))
        let nearestUv = vec2((texel.x + 0.5) * albedoTexel.x,
                             (texel.y + 0.5) * albedoTexel.y)
        let albedo = sample(albedoMap, nearestUv) * tint
        return vec4(albedo.rgb, albedo.a)
    }
}
)";

// Chunk-mesh variants sample baked atlas UVs directly. `atlasTexel.xy` is the
// inverse atlas size uploaded per draw. The 4/9-tap variants are opt-in quality
// filters for scaled/rotated presentation; Linear is the normal default.
// Multi-tap chunk meshes also pass the tile's inclusive texel-center UV bounds
// in Color0 as (uMin, vMin, uMax, vMax), repeated at every corner.
inline constexpr const char* kTilemapChunkNearestPhoskiaSource = R"(
material TilemapChunkNearest {
    texture2d albedoMap
    uniform vec4 atlasTexel
    property tint = vec4(1.0, 1.0, 1.0, 1.0)
    vertex {
        in pos : position
        in uv : texcoord
        out uvOut : texcoord = uv
        return modelViewProjection * vec4(pos, 1.0)
    }
    fragment {
        in uvOut : texcoord
        let snapped = vec2((floor(uvOut.x / atlasTexel.x) + 0.5) * atlasTexel.x,
                           (floor(uvOut.y / atlasTexel.y) + 0.5) * atlasTexel.y)
        return sample(albedoMap, snapped) * tint
    }
}
)";

inline constexpr const char* kTilemapChunkLinearPhoskiaSource = R"(
material TilemapChunkLinear {
    texture2d albedoMap
    uniform vec4 atlasTexel
    property tint = vec4(1.0, 1.0, 1.0, 1.0)
    vertex {
        in pos : position
        in uv : texcoord
        out uvOut : texcoord = uv
        return modelViewProjection * vec4(pos, 1.0)
    }
    fragment {
        in uvOut : texcoord
        return sample(albedoMap, uvOut) * tint
    }
}
)";

inline constexpr const char* kTilemapChunk4TapPhoskiaSource = R"(
fn clampTileUv(uv:vec2, bounds:vec4):vec2 {
    return vec2(clamp(uv.x, bounds.x, bounds.z), clamp(uv.y, bounds.y, bounds.w))
}
material TilemapChunk4Tap {
    texture2d albedoMap
    uniform vec4 atlasTexel
    property tint = vec4(1.0, 1.0, 1.0, 1.0)
    vertex {
        in pos : position
        in uv : texcoord
        in tileBounds : color
        out uvOut : texcoord = uv
        out boundsOut : color = tileBounds
        return modelViewProjection * vec4(pos, 1.0)
    }
    fragment {
        in uvOut : texcoord
        in boundsOut : color
        let d = atlasTexel.xy * 0.25
        let c = sample(albedoMap, clampTileUv(uvOut + vec2(-d.x, -d.y), boundsOut))
              + sample(albedoMap, clampTileUv(uvOut + vec2( d.x, -d.y), boundsOut))
              + sample(albedoMap, clampTileUv(uvOut + vec2(-d.x,  d.y), boundsOut))
              + sample(albedoMap, clampTileUv(uvOut + vec2( d.x,  d.y), boundsOut))
        return c * 0.25 * tint
    }
}
)";

inline constexpr const char* kTilemapChunk9TapPhoskiaSource = R"(
fn clampTileUv(uv:vec2, bounds:vec4):vec2 {
    return vec2(clamp(uv.x, bounds.x, bounds.z), clamp(uv.y, bounds.y, bounds.w))
}
material TilemapChunk9Tap {
    texture2d albedoMap
    uniform vec4 atlasTexel
    property tint = vec4(1.0, 1.0, 1.0, 1.0)
    vertex {
        in pos : position
        in uv : texcoord
        in tileBounds : color
        out uvOut : texcoord = uv
        out boundsOut : color = tileBounds
        return modelViewProjection * vec4(pos, 1.0)
    }
    fragment {
        in uvOut : texcoord
        in boundsOut : color
        let d = atlasTexel.xy * 0.3333333
        let c = sample(albedoMap, clampTileUv(uvOut + vec2(-d.x, -d.y), boundsOut))
              + sample(albedoMap, clampTileUv(uvOut + vec2( 0.0, -d.y), boundsOut))
              + sample(albedoMap, clampTileUv(uvOut + vec2( d.x, -d.y), boundsOut))
              + sample(albedoMap, clampTileUv(uvOut + vec2(-d.x,  0.0), boundsOut))
              + sample(albedoMap, clampTileUv(uvOut, boundsOut))
              + sample(albedoMap, clampTileUv(uvOut + vec2( d.x,  0.0), boundsOut))
              + sample(albedoMap, clampTileUv(uvOut + vec2(-d.x,  d.y), boundsOut))
              + sample(albedoMap, clampTileUv(uvOut + vec2( 0.0,  d.y), boundsOut))
              + sample(albedoMap, clampTileUv(uvOut + vec2( d.x,  d.y), boundsOut))
        return c * 0.1111111 * tint
    }
}
)";

// Runtime v3 semantic shadows are authored as quarter-cell masks rather
// than baked pixels. Geometry supplies the selected quarters and this
// transparent untextured material supplies the map-wide shadow color.
inline constexpr const char* kTilemapSemanticShadowPhoskiaSource = R"(
material TilemapSemanticShadow {
    property tint = vec4(0.0, 0.0, 0.0, 0.5)
    vertex {
        in pos : position
        return modelViewProjection * vec4(pos, 1.0)
    }
    fragment {
        return tint
    }
}
)";

[[nodiscard]] inline constexpr const char* tilemapChunkShaderSource(
    TilemapSamplingQuality quality) noexcept
{
    switch (quality) {
    case TilemapSamplingQuality::Nearest: return kTilemapChunkNearestPhoskiaSource;
    case TilemapSamplingQuality::Tap4: return kTilemapChunk4TapPhoskiaSource;
    case TilemapSamplingQuality::Tap9: return kTilemapChunk9TapPhoskiaSource;
    case TilemapSamplingQuality::Linear: break;
    }
    return kTilemapChunkLinearPhoskiaSource;
}

} // namespace ayt::render
