#pragma once

#include "AYRenderer/ShadowSettings.h"
#include "AYRenderer/RenderTypes.h"

#include <string_view>

namespace ayt::render
{

// Phase 5 — receiver material contract for shadow-aware Phoskia shaders.
//
// A material is a shadow *receiver* when it declares ALL of:
//   texture2d shadowMap
//   uniform mat4  u_lightViewProj   (alias: lightViewProj)
//   property      shadowBias        (optional; default ShadowSettings::kBiasDefault)
//   property      shadowDebugVis    (optional; driven by AY_SHADOW_DEBUG)
//
// Depth semantics MUST match ShadowDepthCodec / caster:
//   refNdc01 = (clip.z / clip.w) * 0.5 + 0.5
//   occluder = sample(shadowMap, uv).r
//   lit when occluder >= 1.0 (cleared map) OR refNdc01 < occluder + bias
//
// Bind contract (tryBindShadowSampler):
//   1. No shadowMap sampler on the program → no-op (pre-shadow shaders OK).
//   2. DrawItem without Receive flag → bind lit fallback (≈1.0), full lit.
//   3. ShadowPass sample-ready → bind resolve texture + upload LVP bytes.
//   4. Otherwise → lit fallback + identity LVP (safe fully-lit path).
//
// Texture stages are shader-reflection owned. PBR currently declares base
// color, opacity, then shadow; passes must query stages rather than assume 0/1.
struct ShadowReceiverContract {
    static constexpr std::string_view kShadowMapName     = "shadowMap";
    static constexpr std::string_view kLightViewProjName = "u_lightViewProj";
    static constexpr std::string_view kLightViewProjAlt  = "lightViewProj";
    static constexpr std::string_view kShadowBiasName    = "shadowBias";
    static constexpr std::string_view kShadowDebugName   = "shadowDebugVis";
    static constexpr std::string_view kShadowMapTexelName = "shadowMapTexel";
    static constexpr std::string_view kShadowPcfName     = "shadowPcf";
    static constexpr uint8_t          kShadowSamplerStage = 1;

    /// R32F stores the clear value exactly. Only 1.0 is the empty-map
    /// sentinel; valid Spot depths arbitrarily close to one still occlude.
    /// PCF uses point samples and averages visibility after each comparison.
    static constexpr float kClearedOccluderMin = 1.0f;
    static constexpr float kDefaultBias = ShadowSettings::kBiasDefault;

    // True when the draw item should sample the real shadow map.
    static bool shouldSampleShadowMap(ShadowFlags flags) noexcept
    {
        return receivesShadow(flags);
    }
};

} // namespace ayt::render
