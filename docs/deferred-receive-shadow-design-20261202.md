# Deferred receive-shadow metadata

The PCF atlas and contact-shadow paths passed device tests on D3D11 and D3D12.
A separate case checks the hard atlas variant with PCF disabled.

## Confirmed problem (#723)

`DrawItem.shadowFlags` already carries independent cast and receive bits from
the Entity renderer. Forward opaque rendering uses the receive bit. Deferred
Before the fix, GBuffer production wrote a constant `1` to RT3 alpha, leaving
fullscreen lighting without the receive bit.

The sealed review index records a D3D11 GBuffer + Lighting measurement with a
range-20 spot light and a caster at distance 6: the same receiver pixel was
`0.61132812` without the shadow atlas, and `0.02999878` with the atlas for both
receive enabled and disabled. Those values describe the pre-fix capture.

The current pre-fix D3D11 and D3D12 binaries reproduce the same behavior for
ordinary opaque, cutout, and WorldLit2D. Red radiance was 0.611816 without the
atlas and 0.0299988 with the atlas for either flag. Each device ran 263 checks
with eight expected failures, including the combined rigid-instance check.
The separate contact-shadow probe ran 527 checks per backend and reproduced
four pixels where a receive-disabled blocker incorrectly stopped occluding.
Reports are in `renderer-receive723-red-*` and `renderer-contact723-red-*` in the
task's F evidence directory. The green contact fixture changes receiver and
blocker metadata on separate pixels so either behavior can fail independently.

The repaired binary `E3CD2E67F4AA61FFF52E1445BD92D95D16ADBC6747A658D82D002E9BEEF5BAFE`
passed 263 receive and 527 contact assertions per backend. For each producer
variant, receive-disabled radiance matched the 0.611816 no-atlas control.
Receive-enabled radiance remained 0.0299988. A receive-disabled blocker still
occluded a different receiver. Reports are in `renderer-receive723-green-*`.

The first engine package bake reported an unused receive flag in the hard
shadow specialization. A dedicated `pcf=false` run in `29517262…` failed
4 of 263 assertions on each backend. All three producer variants returned
0.0299988 with receiving disabled and 0.682617 without the atlas.
The receive flag now gates `_inMapN`, the shared validity term for both the
single-tap hard and nine-tap PCF variants. The no-shadow variant removes the
whole sampling block. `lighting_v40_receive_shadow_modes` identifies the new
source. Fixed device executable `E9CD460A5CD1F7B48ECCF11608345818344089CABF23DD98913E64F40C2B9211`
passed all 263 hard-shadow assertions on each backend. In all three producer
variants, receiving disabled now matches the 0.682617 unshadowed control.
The receiving-enabled pixel remains 0.0299988. Reports are in
`renderer-hard-ssr-green-hard-receive-{d3d11,d3d12}/`.

## Attachment contract

Keep the four existing color attachments and the existing RT2 AO/model packing.
Extend RT3 alpha from binary coverage to geometry metadata:

| RT3 alpha | Meaning |
| --- | --- |
| 0 | No opaque geometry |
| 0.75 | Opaque geometry, shadow receiving disabled |
| 1 | Opaque geometry, shadow receiving enabled |

Geometry validity remains `alpha >= 0.5`. Shadow receiving is `alpha >= 0.875`.
The latter must gate both atlas shadows and contact shadows, without changing
whether the same surface is an occluder for other receivers. Existing/default
producers that write 1 retain their behavior.

The RGBA16F RT3 stores both values exactly and retains HDR emissive in RGB.
The RGBA32F RT2 stores world position and packed material values independently.
The GBuffer and Decal replacement targets use point-clamped sampling so flag
values survive reads at geometry boundaries.

Use the currently unused `materialModel.y` draw uniform component as
`disableShadowReceiving` (0 = enabled, 1 = disabled). Emit
`1 - 0.25 * materialModel.y` into RT3 alpha from all built-in GBuffer producer
variants. Rigid instance batching already includes `shadowFlags` in its key,
so differing receive settings cannot share that per-batch uniform.

## Read/write audit

| Producer or consumer | Behavior before the fix | Contract |
| --- | --- | --- |
| GBufferPass standard Phoskia, WorldLit2D/cutout, raw fallback shaders | Emit RT3 alpha = 1 | Emit encoded per-item metadata; update all variants and cache stamps |
| GBufferPass CPU uniform upload | `materialModel = (model,0,0,0)` | Set y from `DrawItem.shadowFlags` |
| LightingPass | Coverage uses `step(0.5,surface.a)`; all available atlas shadows participate | Gate all 8 light shadow selections using receiving metadata; retain opaque output alpha = 1 |
| PerformanceSurface | Final coverage uses `step(0.5,coverage)`; atlas/contact shadows unconditional | Gate atlas/contact visibility by receiver metadata |
| PerformanceSurface contact occluder | Uses `seenCoverage > 0.999` | Use geometry threshold 0.5, so receive-disabled surfaces still occlude |
| PerformanceTransparent derived kernel | Shares the opaque optical/shadow block. `receiveShadows` already disables atlas selection, while the contact distance is still sent to the shader | Supply the shared block's receive predicate and disable the contact distance in the per-draw bindings when receiving is disabled |
| SSAO | Center and all neighbor coverage use `step(0.5,alpha)` | No logic change |
| SSR + indirect bounce | Start/hit/refined hit tests use 0.5 | No logic change; receiving metadata is not history validity |
| TAA | Surface reprojection/history path uses `coverage > 0.5` | No logic change; reactive/transparent rules remain separate |
| DepthHaze | Coverage uses `step(0.5,alpha)` | No logic change |
| Volumetric + Froxel | Geometry endpoints selected with threshold 0.5 | No logic change |
| Cloud | Geometry endpoint determined with threshold 0.5 | No logic change |
| Deferred Decal | `DeferredDecalShaderSources.h:36` tests `e.a > 0.5`; line 57 writes `outSurface=e` | No shader logic change; preserve receiving metadata |
| GBufferDebug | `GBufferDebugPass.cpp:96` masks debug views with `step(0.5,s.a)` | No logic change |
| TransparentPass | Uses scene-color/output coverage alpha rather than RT3 metadata; lines 779/850 already select shadow fallback by receive flag | No RT3 packing change; Lighting preserves opaque scene alpha 1 |

`RigidInstancing.h:60` explicitly compares `candidate.shadowFlags` with the
batch key. GBuffer material metadata is uploaded after batch selection and is
shared by the entire batch.

The base GBuffer and both Deferred Decal ping-pong sets use
`GBufferLayout::kColorFormats`, so decal copies retain RT3 precision and geometry metadata.

## Minimal patch boundary

`GBufferLayout.h`, `GBufferPass.cpp`, the receiver-selection hunks in
`LightingPass.cpp`, `PerformanceShaderSources.h`, and the PerformanceSurface
cache key in `PerformanceLightPass.cpp`. Keep the derived transparent source,
its cache key and the per-draw contact bindings coherent. Add/adjust contract assertions in
`Test_GBufferMaterialContract.cpp` and extend the existing
`Test_ShadowHardeningGpu.cpp` fixture rather than creating another GPU target.
Update `docs/gbuffer-material-contract.md` (or the canonical GBuffer design
section), relevant Doxygen, and shader/cache stamps in the same change.

No changes are required to mesh submission, Entity flag transfer, public
material APIs, skinning, or reserved RenderPass/asset bridge files.

## Device verification plan

1. Preserve the existing failing #723 source/log/identity and compile the
   receive-flag measurement against the current pre-fix source where feasible.
   Existing source and log are
   `D:/_Cache/Codex/2026-11-24/ban/work/sol-audit-03/math/deferred-receive-shadow.*`.
2. On D3D11 and D3D12, compare the same receiver with no atlas, atlas plus
   receive enabled, and atlas plus receive disabled. Enabled must remain
   shadowed; disabled must match the no-atlas linear HDR value.
3. Read RT3 alpha for both states and a clear pixel. Both geometry states must
   preserve scene-color alpha 1; the background must remain clear.
4. Submit adjacent receivers with the same mesh/material and opposite receive
   flags, including rigid instancing, to detect erroneous batch merging.
5. Cover ordinary and cutout/WorldLit2D producer variants; a discarded alpha
   texel must remain empty, independent of receive mode.
6. Exercise Performance spot atlas shadows and area/contact shadows. A
   receive-disabled foreground surface must still occlude an enabled receiver.
7. Confirm Decal output preserves the receiving bit and HDR RGB. Run the
   existing SSAO/SSR/TAA validity regressions, with the receiving-disabled
   geometry flag included where a readback fixture permits it.

The first implementation may remain uncommitted if these checks expose a
consumer conflict; no acceptance claim is based only on a source-string test.
