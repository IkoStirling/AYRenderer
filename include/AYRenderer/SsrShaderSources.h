#pragma once
namespace ayt::render {
inline constexpr char kSsrCacheKey[] = "ssr_v8_orthographic_and_indirect";
inline constexpr char kSsrPhoskiaSource[] = R"PHOSKIA(
material ScreenSpaceReflection {
    texture2d sceneColor
    texture2d worldPosition
    texture2d geometryCoverage
    texture2d normalRoughness
    texture2d albedoMetallic
    texture2d ssaoTexture
    texturecube prefilteredSpecularCube
    texture2d brdfLut
    // Fullscreen view builtins are identity, not the scene camera.
    uniform mat4 ssrViewMatrix
    uniform mat4 ssrProjectionMatrix
    uniform vec4 cameraPosition
    uniform vec4 traceParams
    uniform vec4 materialParams
    uniform vec4 iblParams
    uniform vec4 indirectParams
    uniform vec4 indirectSamples
    uniform vec4 ssaoParams
    vertex {
        in pos : position
        out vUv : texcoord = pos.xy * vec2(0.5) + vec2(0.5)
        return vec4(pos.xy, 0.0, 1.0)
    }
    fragment {
        in vUv : texcoord
        let uv = vec2(vUv.x, 1.0 - vUv.y)
        let raw = sample(sceneColor, uv)
        let wp = sample(worldPosition, uv)
        let surface = sample(geometryCoverage, uv)
        let nr = sample(normalRoughness, uv)
        let albedo = sample(albedoMetallic, uv)
        let model = floor(wp.a * 0.5 + 0.0001)
        let result = raw
        if (traceParams.x > 0.0 && surface.a >= 0.5 && model < 0.5 && nr.a < materialParams.y) {
        let N = normalize(nr.xyz * 2.0 - vec3(1.0))
        let toCamera = cameraPosition.xyz - wp.xyz
        let projectionW = (ssrProjectionMatrix * vec4(0.0, 0.0, 1.0, 0.0)).w
        if (abs(projectionW) < 0.00001) {
            // An orthographic camera has parallel sight lines. The view-space
            // +Z axis expressed in world space is the XYZ part of the view Z row.
            let viewZx = (ssrViewMatrix * vec4(1.0, 0.0, 0.0, 0.0)).z
            let viewZy = (ssrViewMatrix * vec4(0.0, 1.0, 0.0, 0.0)).z
            let viewZz = (ssrViewMatrix * vec4(0.0, 0.0, 1.0, 0.0)).z
            toCamera = -vec3(viewZx, viewZy, viewZz)
        }
        let V = normalize(toCamera)
        let R = reflect(V * -1.0, N)
        let origin = (ssrViewMatrix * vec4(wp.xyz + N * traceParams.z, 1.0)).xyz
        let direction = normalize((ssrViewMatrix * vec4(R, 0.0)).xyz)
        let stride = traceParams.y / traceParams.w
        let found = 0.0
        let confidence = 0.0
        let hitColor = vec3(0.0)
        let previousDelta = -traceParams.z
        for (i in range(int(traceParams.w), 64)) {
            let ray = origin + direction * (float(i + 1) * stride)
            let clip = ssrProjectionMatrix * vec4(ray, 1.0)
            if (found < 0.5 && clip.w > 0.0001 && ray.z > 0.0) {
                let ndc = clip.xy / clip.w
                let hitUv = vec2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5)
                if (hitUv.x > 0.0 && hitUv.x < 1.0 && hitUv.y > 0.0 && hitUv.y < 1.0) {
                    let hitCoverage = sampleLod(geometryCoverage, hitUv, 0.0).a
                    let hitWorld = sampleLod(worldPosition, hitUv, 0.0).xyz
                    let sceneZ = (ssrViewMatrix * vec4(hitWorld, 1.0)).z
                    let delta = ray.z - sceneZ
                    // Only covered geometry in the forward half-ray can supply
                    // a refinement endpoint. The depth-direction test also holds
                    // for rays toward the camera, without dividing by direction.z.
                    let forwardSurface = hitCoverage > 0.5 && (sceneZ - origin.z) * direction.z >= 0.0
                    if (forwardSurface && previousDelta < 0.0 && delta >= 0.0 && delta < traceParams.z + abs(direction.z) * stride) {
                        let low = max(float(i) * stride, 0.0)
                        let high = float(i + 1) * stride
                        let refinedUv = hitUv
                        // At the supported maximum stride (200/8) and minimum
                        // thickness (.001), 16 bisections bound the interval below
                        // half the thickness. Stop sampling once that bound holds.
                        // 64 coarse steps x 16 refinements stays within budget 1024.
                        for (j in range(16)) {
                            if (high - low > traceParams.z * 0.5) {
                                let mid = (low + high) * 0.5
                                let refinedRay = origin + direction * mid
                                let refinedClip = ssrProjectionMatrix * vec4(refinedRay, 1.0)
                                let q = refinedClip.xy / max(refinedClip.w, 0.0001)
                                refinedUv = vec2(q.x * 0.5 + 0.5, 0.5 - q.y * 0.5)
                                let refinedWorld = sampleLod(worldPosition, refinedUv, 0.0).xyz
                                let refinedZ = (ssrViewMatrix * vec4(refinedWorld, 1.0)).z
                                let refinedCoverage = sampleLod(geometryCoverage, refinedUv, 0.0).a
                                // Empty pixels and foreground on the opposite side
                                // of the ray origin must not replace a valid high.
                                if (refinedCoverage > 0.5 && (refinedZ - origin.z) * direction.z >= 0.0 && refinedRay.z >= refinedZ) {
                                    high = mid
                                } else { low = mid }
                            }
                        }
                        // Compare and sample one final point. The last midpoint
                        // may be the low endpoint and can fall in another pixel.
                        let finalRay = origin + direction * high
                        let finalClip = ssrProjectionMatrix * vec4(finalRay, 1.0)
                        let finalNdc = finalClip.xy / max(finalClip.w, 0.0001)
                        refinedUv = vec2(finalNdc.x * 0.5 + 0.5, 0.5 - finalNdc.y * 0.5)
                        let hitNormal = normalize(sampleLod(normalRoughness, refinedUv, 0.0).xyz * 2.0 - vec3(1.0))
                        let finalWorld = sampleLod(worldPosition, refinedUv, 0.0).xyz
                        let finalCoverage = sampleLod(geometryCoverage, refinedUv, 0.0).a
                        let finalZ = (ssrViewMatrix * vec4(finalWorld, 1.0)).z
                        let validHit = step(0.5, finalCoverage)
                                     * (1.0 - step(traceParams.z, abs(finalRay.z - finalZ)))
                                     * step(traceParams.z * 2.0, length(finalWorld - wp.xyz))
                        let border = min(min(refinedUv.x, 1.0 - refinedUv.x), min(refinedUv.y, 1.0 - refinedUv.y))
                        let facing = smoothstep(0.0, 0.2, dot(hitNormal, R * -1.0))
                        confidence = smoothstep(0.0, 0.08, border) * facing * validHit
                                   * max(1.0 - high / traceParams.y, 0.0)
                                   * (1.0 - smoothstep(materialParams.y * 0.65, materialParams.y, nr.a))
                        hitColor = sampleLod(sceneColor, refinedUv, 0.0).rgb
                        // A rejected self hit must not terminate the ray before
                        // it reaches a different receiver farther along the screen.
                        found = validHit
                    }
                    // Invalid depth is empty space, not a crossing reference.
                    previousDelta = -traceParams.z
                    if (forwardSurface) { previousDelta = delta }
                } else { found = 1.0 }
            }
        }
        let roughness = max(nr.a, 0.045)
        let NdotV = max(dot(N, V), 0.001)
        let F0 = mix(vec3(0.04), albedo.rgb, clamp(albedo.a, 0.0, 1.0))
        let F = F0 + (max(vec3(1.0 - roughness), F0) - F0) * pow(1.0 - NdotV, 5.0)
        let brdf = sample(brdfLut, vec2(NdotV, roughness)).xy
        let brdfWeight = F * brdf.x + vec3(brdf.y)
        let oldSpecular = sampleLod(prefilteredSpecularCube, R, roughness * iblParams.y).rgb
        let ao0 = sample(ssaoTexture, uv)
        let ao1 = sample(ssaoTexture, uv + vec2(-ssaoParams.y, 0.0))
        let ao2 = sample(ssaoTexture, uv + vec2(ssaoParams.y, 0.0))
        let ao3 = sample(ssaoTexture, uv + vec2(0.0, -ssaoParams.z))
        let ao4 = sample(ssaoTexture, uv + vec2(0.0, ssaoParams.z))
        let aoSum = ao0.a + ao1.a + ao2.a + ao3.a + ao4.a
        let occlusion = clamp((ao0.r * ao0.a + ao1.r * ao1.a + ao2.r * ao2.a + ao3.r * ao3.a + ao4.r * ao4.a) / max(aoSum, 1.0), 0.0, 1.0)
        let ambientAo = clamp(wp.a - model * 2.0, 0.0, 1.0) * clamp(1.0 - occlusion * ssaoParams.x, 0.0, 1.0)
        let weight = confidence * traceParams.x
        // Replace precisely the existing split-sum IBL specular on valid hits;
        // preserve direct light, diffuse, emissive, AO and miss fallback.
        // Screen radiance already includes illumination; ambient strength only
        // scales the environment term being replaced, never the reflected hit.
        if (materialParams.z > 1.5) { result = vec4(hitColor * confidence, raw.a) }
        else if (materialParams.z > 0.5) { result = vec4(vec3(confidence), raw.a) }
        else { result = vec4(max(raw.rgb + (hitColor - oldSpecular * iblParams.x) * brdfWeight * ambientAo * weight, vec3(0.0)), raw.a) }
        } else if (materialParams.z > 0.5) { result = vec4(0.0, 0.0, 0.0, raw.a) }
        if (indirectParams.x > 0.0 && materialParams.z < 0.5 && surface.a >= 0.5 && model < 0.5 && albedo.a < 0.999) {
            let bounceN=normalize(nr.xyz*2.0-vec3(1.0))
            let reference=vec3(0.0,1.0,0.0)
            if(abs(bounceN.y)>0.95){reference=vec3(0.0,0.0,1.0)}
            let bounceTangent=normalize(cross(reference,bounceN))
            let bounceBitangent=cross(bounceN,bounceTangent)
            let gathered=vec3(0.0)
            for(bounceIndex in range(int(indirectSamples.x),4)) {
                // Deterministic cosine quadrature. No frame noise or history feedback.
                let radius=sqrt((float(bounceIndex)+0.5)/indirectSamples.x)
                let angle=float(bounceIndex)*2.39996323
                let bounceDirection=normalize(bounceTangent*(cos(angle)*radius)+bounceBitangent*(sin(angle)*radius)+bounceN*sqrt(max(1.0-radius*radius,0.0)))
        let bounce_origin = (ssrViewMatrix * vec4(wp.xyz + bounceN * indirectParams.z, 1.0)).xyz
        let bounce_direction = normalize((ssrViewMatrix * vec4(bounceDirection, 0.0)).xyz)
        let bounce_stride = indirectParams.y / indirectParams.w
        let bounce_found = 0.0
        let bounce_confidence = 0.0
        let bounce_hitColor = vec3(0.0)
        let bounce_previousDelta = -indirectParams.z
        for (bounce_i in range(int(indirectParams.w), 32)) {
            let bounce_ray = bounce_origin + bounce_direction * (float(bounce_i + 1) * bounce_stride)
            let bounce_clip = ssrProjectionMatrix * vec4(bounce_ray, 1.0)
            if (bounce_found < 0.5 && bounce_clip.w > 0.0001 && bounce_ray.z > 0.0) {
                let bounce_ndc = bounce_clip.xy / bounce_clip.w
                let bounce_hitUv = vec2(bounce_ndc.x * 0.5 + 0.5, 0.5 - bounce_ndc.y * 0.5)
                if (bounce_hitUv.x > 0.0 && bounce_hitUv.x < 1.0 && bounce_hitUv.y > 0.0 && bounce_hitUv.y < 1.0) {
                    let bounce_hitCoverage = sampleLod(geometryCoverage, bounce_hitUv, 0.0).a
                    let bounce_hitWorld = sampleLod(worldPosition, bounce_hitUv, 0.0).xyz
                    let bounce_sceneZ = (ssrViewMatrix * vec4(bounce_hitWorld, 1.0)).z
                    let bounce_delta = bounce_ray.z - bounce_sceneZ
                    // Bracket crossings only, with a finite thickness. Never accept
                    // a bounce_ray already behind the first sampled surface or a sky texel.
                    let bounce_forwardSurface = bounce_hitCoverage > 0.5 && (bounce_sceneZ - bounce_origin.z) * bounce_direction.z >= 0.0
                    if (bounce_forwardSurface && bounce_previousDelta < 0.0 && bounce_delta >= 0.0 && bounce_delta < indirectParams.z + abs(bounce_direction.z) * bounce_stride) {
                        let bounce_low = max(float(bounce_i) * bounce_stride, 0.0)
                        let bounce_high = float(bounce_i + 1) * bounce_stride
                        let bounce_refinedUv = bounce_hitUv
                        for (bounce_j in range(4)) {
                            let bounce_mid = (bounce_low + bounce_high) * 0.5
                            let bounce_refinedRay = bounce_origin + bounce_direction * bounce_mid
                            let bounce_refinedClip = ssrProjectionMatrix * vec4(bounce_refinedRay, 1.0)
                            let bounce_q = bounce_refinedClip.xy / max(bounce_refinedClip.w, 0.0001)
                            bounce_refinedUv = vec2(bounce_q.x * 0.5 + 0.5, 0.5 - bounce_q.y * 0.5)
                            let bounce_refinedWorld = sampleLod(worldPosition, bounce_refinedUv, 0.0).xyz
                            let bounce_refinedZ = (ssrViewMatrix * vec4(bounce_refinedWorld, 1.0)).z
                            let bounce_refinedCoverage = sampleLod(geometryCoverage, bounce_refinedUv, 0.0).a
                            if (bounce_refinedCoverage > 0.5 && (bounce_refinedZ - bounce_origin.z) * bounce_direction.z >= 0.0 && bounce_refinedRay.z >= bounce_refinedZ) { bounce_high = bounce_mid } else { bounce_low = bounce_mid }
                        }
                        let bounce_finalRay = bounce_origin + bounce_direction * bounce_high
                        let bounce_finalClip = ssrProjectionMatrix * vec4(bounce_finalRay, 1.0)
                        let bounce_finalNdc = bounce_finalClip.xy / max(bounce_finalClip.w, 0.0001)
                        bounce_refinedUv = vec2(bounce_finalNdc.x * 0.5 + 0.5, 0.5 - bounce_finalNdc.y * 0.5)
                        let bounce_hitNormal = normalize(sampleLod(normalRoughness, bounce_refinedUv, 0.0).xyz * 2.0 - vec3(1.0))
                        let bounce_finalWorld = sampleLod(worldPosition, bounce_refinedUv, 0.0).xyz
                        let bounce_finalCoverage = sampleLod(geometryCoverage, bounce_refinedUv, 0.0).a
                        let bounce_finalZ = (ssrViewMatrix * vec4(bounce_finalWorld, 1.0)).z
                        let bounce_validHit = step(0.5, bounce_finalCoverage)
                                     * (1.0 - step(indirectParams.z, abs(bounce_finalRay.z - bounce_finalZ)))
                                     * step(indirectParams.z * 2.0, length(bounce_finalWorld - wp.xyz))
                        let bounce_border = min(min(bounce_refinedUv.x, 1.0 - bounce_refinedUv.x), min(bounce_refinedUv.y, 1.0 - bounce_refinedUv.y))
                        let bounce_facing = smoothstep(0.0, 0.2, dot(bounce_hitNormal, bounceDirection * -1.0))
                        bounce_confidence = smoothstep(0.0, 0.08, bounce_border) * bounce_facing * bounce_validHit
                                   * max(1.0 - bounce_high / indirectParams.y, 0.0)

                        bounce_hitColor = sampleLod(sceneColor, bounce_refinedUv, 0.0).rgb
                        // A rejected self hit must not terminate the bounce_ray before
                        // it reaches a different receiver farther along the screen.
                        bounce_found = bounce_validHit
                    }
                    bounce_previousDelta = -indirectParams.z
                    if (bounce_forwardSurface) { bounce_previousDelta = bounce_delta }
                } else { bounce_found = 1.0 }
            }
        }

                gathered=gathered+bounce_hitColor*bounce_confidence
            }
            let diffuseWeight=clamp(albedo.rgb,vec3(0.0),vec3(1.0))*(1.0-clamp(albedo.a,0.0,1.0))*0.96
            // Cosine sampling cancels Lambert's 1/pi. Each ray contributes at most
            // one non-recursive screen hit; missing samples contribute zero.
            result=vec4(result.rgb+gathered*diffuseWeight*(indirectParams.x/indirectSamples.x),raw.a)
        }
        return result
    }
}
)PHOSKIA";
}
