# GBuffer world-position precision decision

Status: #626/#627 format migration applied to source on 2026-12-03 after an
independent current-production GPU red on both D3D11 and D3D12. Both backends
now pass the two dedicated format/alias cases (85468 assertions per backend).
The fixed-format executable also passed the existing temporal/instancing/PBR
integration gates on both backends (18 cases, 11192 assertions). These results
precede the subsequent TAA depth-encoding change and do not verify that change.
The SDK routes rendering through `3d.render.mesh`; GBuffer storage is
internal Renderer infrastructure rather than a new gameplay API.

## Evidence and scope

The existing D3D11 production GBuffer probe
`D:/_Cache/Codex/2026-11-24/ban/work/sol-audit-03/math/gbuffer-world-position.log`
records the same camera-relative geometry at three translations:

| Translation X | Two adjacent RT2 X samples |
| --- | --- |
| 0 | -0.072144 / +0.072144 |
| 12,345 | 12,344 / 12,344 |
| 100,000 | 65,504 / 65,504 |

The original RT2 stored absolute world XYZ plus packed AO/material model in
RGBA16F. This measurement proves that storage lost distinct visible points and
clips finite coordinates. It does not by itself prove an entire final frame's
appearance or D3D12 behavior. The CPU world transforms and shaders remain
float32, so changing the attachment cannot provide arbitrary large-world or
double-precision rendering.

The new `AYRenderer_GBufferPrecisionGpu` subsequently reproduced the storage
failures on both backends with actual GBuffer, Lighting and both Decal targets:
the origin-12345 samples were both 12344, origin-100000 samples both 65504, and
authored emissive (4,2,.25) became (1,1,.25098). Each backend completed the
precision case with 69220 assertions/284 failures, and the independent texture
alias case with 16248 assertions/509 failures. Sources, executable identity and
reports are retained under `F:/AliyatVerification/Renderer-12h-20261202/evidence/`
in `resume-combined-gbuffer-d3d11/` and `resume-combined-gbuffer-d3d12/`.
The earlier `resume-batch2-effects-gbuffer-*` fixture parse failure is not format
evidence; its three leading-dot Phoskia literals were corrected before this run.

The unchanged precision and alias oracles then passed on both D3D11 and D3D12,
with 69220 + 16248 assertions, no skipped cases and no timeout. Evidence is in
`renderer-format-green-gbuffer-d3d11/` and `renderer-format-green-gbuffer-d3d12/`
under the same F: evidence root. Executable SHA256:
`94708A024CD0793F99331B69D4EB1CD4C4733381542A9E842743634B31258CFB`.
This proves actual GBuffer HDR/world positions survive both Decal targets and
direct texture aliases match their named routes.

The same executable passed PbrReplay, Instancing, TAAResident, basic TAA,
TAASupport, TAARejection and TAAEdge on both backends: 14 isolated processes,
18 cases, 11192 assertions and no skips. The exact run matrix is recorded in
`renderer-format-fixed-regression-gpu-summary.json` under the same evidence
root. The separate large-scene fixture initially used a position/UV-only cube
for lit rendering; its explicit-normal/tangent control subsequently passed on
both backends. The missing built-in cube attributes are tracked separately and
are not evidence of a GBuffer storage or instancing algorithm defect.

## Candidate comparison

| Criterion | Absolute RGBA32F RT2 | Camera-relative RGBA16F RT2 |
| --- | --- | --- |
| Stored bytes per pixel | 16, up from 8 | 8, unchanged |
| Geometry producer | Same float32 world XYZ expression | Every standard/cutout/WorldLit2D/raw/instanced producer must subtract the same origin |
| Existing lighting/post shader meaning | Preserved | Every sampled position must be reconstructed or every dependent matrix/light/volume translated |
| Precision limit | Float32 spacing: about 0.000977 at X=12,345 and 0.0078125 at X=100,000 | Float16 precision tracks distance from origin, not global translation; far visible points still lose resolution |
| Multi-view contract | Existing world-space contract | GBuffer origin must accompany each produced view/blackboard entry |
| Decal path | Two replacement target formats must match | Projection matrix/origin and copied RT2 meaning must match |
| History impact | Same coordinates and current temporal semantics | Audit current position reconstruction, motion/reprojection assumptions, and origin changes between views/frames |
| Verification scope | Typed RT/readback + unchanged consumers + translated lighting scene | Producer/consumer/origin consistency across all relevant effects and history paths |

Recommendation for this bounded repair: validate absolute RGBA32F first. It
directly removes the observed storage bottleneck while preserving all current
consumer semantics. A camera-relative design remains a worthwhile bandwidth
optimization, but it should have an explicit view-origin contract and its own
translation/history regression suite. Merely adding the camera back at some
consumers would create mixed coordinate spaces; merely widening the target does
not fix float32 matrix cancellation at much larger coordinates.

## Rigid instance clip positions

The stock textured cube initially exposed a separate precision limit after its
vertex basis was corrected. At X=100000, the scalar and instanced paths agreed
at all 2304 object centers but differed at 3072 silhouette pixels. The instance
vertex program added the local offset to the large translation before applying
the view-projection matrix. The scalar path applied a precombined MVP instead.

The rigid variants apply view-projection to the instance translation and local
offset separately. The local offset uses homogeneous w=0. The world-position
varying keeps its existing expression, and each instance still uploads 48 bytes.
The shadow variant computes the clip position once and shares it between depth
and position output. The engine package uses the same source for its three
rigid entries.

Fixed executable `0673FAC3A594AC2301CFD706B2DF406B0DB9EC1AD18C618BAD73BD99FEEF5C21`
passed 38 assertions on each backend. The 256² result is pixel-identical at
X=0 and X=100000. The workload has 3328 items, culls 1024, and batches 2304.
Submission counts remain 3331, 2307, and 12 for the three tested modes.
Reports are `renderer-scale-froxel-refined-scale-*` before the change and
`renderer-split-clip-green-scale-*` after it under the F verification root.

## Logical storage cost

MiB below means bytes / 1,048,576. Counts are uncompressed attachment payloads
at one sample per pixel, excluding driver allocation/alignment, readback,
history, mipmaps, and other scene targets. Current GBuffer allocations do not
request MSAA texture flags. This is a storage calculation, not measured VRAM
residency or a frame-time estimate.

| Attachment | Bytes/pixel | 1920x1080 MiB | 2560x1440 MiB | 3840x2160 MiB |
| --- | ---: | ---: | ---: | ---: |
| RT0 albedo/metallic RGBA8 | 4 | 7.910 | 14.063 | 31.641 |
| RT1 normal/roughness RGBA8 | 4 | 7.910 | 14.063 | 31.641 |
| RT2 previous RGBA16F | 8 | 15.820 | 28.125 | 63.281 |
| RT2 current RGBA32F | 16 | 31.641 | 56.250 | 126.563 |
| RT3 previous RGBA8 | 4 | 7.910 | 14.063 | 31.641 |
| RT3 current HDR RGBA16F (#626) | 8 | 15.820 | 28.125 | 63.281 |
| Shared depth D24S8 | 4 | 7.910 | 14.063 | 31.641 |

Without decals, RT2 alone adds 8 bytes/pixel: 15.820 / 28.125 / 63.281 MiB.
RT2 plus the HDR RT3 adds 12 bytes/pixel: 23.730 / 42.188 / 94.922 MiB.
Color payload changes from 20 to 32 bytes/pixel (+60%); including the same
4-byte depth target, the base GBuffer changes from 24 to 36 bytes/pixel (+50%).

When prepared, DeferredDecalPass retains two additional full color sets and
borrows the original depth. It uses shader copies, not a cross-format blit.
The primary GBuffer remains allocated. Thus RT2's additional payload is
47.461 / 84.375 / 189.844 MiB across all three sets. RT2 plus HDR RT3 adds
71.191 / 126.563 / 284.766 MiB. The complete base-plus-two-decal sets change
from 64 to 100 bytes/pixel, including the single shared depth attachment.

World-position write/read traffic also grows. A single full-resolution RT2
write or read transfers 8 additional logical bytes per pixel. SSR and SSAO
sample repeatedly, and each decal pass reads/writes a color set, so timings
must be measured on representative scenes; these byte counts cannot predict
cache behavior or GPU milliseconds.

## Allocation and format acceptance

`BGFXAdapter::createGbufferFrameBuffer` rejects uninitialized/Noop devices and
invalid extents. Each attachment passes `textureRequestValid`, which validates
the enum/extent and calls `bgfx::isTextureValid` with the actual render-target
and point-sampling flags. Each texture and the final MRT handle are checked;
partial failures release owned resources. There is no lower-precision GBuffer
fallback. Keep that behavior for RGBA32F, with a useful diagnostic if the device
cannot satisfy the contract.

`DeferredDecalPass::prepare` now preflights and allocates both replacement target
sets from `GBufferLayout::kColorFormats`, shared with the base GBuffer. Attachment
indices and AO/model packing remain unchanged. Failure retains the base GBuffer
instead of publishing partial or lower-precision replacements.

The two-backend GBuffer precision test validates the new MRT formats through
actual draw, nearest sampling, staging blit, and readback. The supported
device gate remains the requested render-target format and flags.

`RenderPassContract.h/.cpp` now describes RT2 as RGBA32F and RT3 as RGBA16F.
R32F/RGBA32F enum entries are appended without changing existing values, and
`PostProcessGraphPlan::toFgFormat` maps both. The graph imports this pass-owned target, so it does
not allocate another RT2. `RenderTargetPool::estimateBytes` already handles
RGBA32F as 16 bytes; no new estimator branch is needed.

## Camera-relative consumer audit

This list explains why a storage-only format change has a smaller correctness
boundary than changing RT2's coordinate space:

- Lighting uses sampled world XYZ for light distances, shadow projections,
  camera vectors, and cascade selection.
- Performance surface/contact shading uses it for world light distance,
  performance shadow matrices, contact ray projection, and contact depth gaps.
- SSR and its indirect bounce transform start, hit, refined, and final sampled
  positions into view space and compare world-space ray travel.
- SSAO transforms the center and every neighbor sample into view space.
- Deferred Decal multiplies sampled XYZ by `decalWorldToLocal` and copies RT2
  unchanged to its next target.
- DepthHaze, Volumetric, Froxel, Cloud, and PerformanceVolume compare sampled
  positions with world camera/volume/light coordinates or transform them with
  view matrices.
- GBufferDebug displays world position directly.
- TAA currently uses sampled world position for current clip validity. Its
  history depth is raster depth and reprojection uses the motion buffer, not
  reconstructed RGBA16F depth. Preserve that distinction; no history-origin
  mechanism should be invented without checking the actual temporal data.

The blackboard currently exposes an attachment handle/generation/extent, not a
world-origin field. A robust relative path must define where that origin lives
and how callers supplying synthetic GBuffer inputs declare their coordinate
space. All affected shader cache keys and source-contract fixtures would need
matching updates.

## Existing test impact and minimal verification plan

`Test_PhoskiaGpu.cpp` has a Decal fixed-scene timing/readback fixture around
line1758. Its RT2 inputs/readbacks now use RGBA32F/16 bytes and RT3 uses
RGBA16F/8 bytes, with unchanged culling image equivalence and numerical bounds.
`Test_TAAGpu.cpp` PbrReplay likewise reads RT3 into matching RGBA16F staging and
decodes half alpha; its target/motion/normal/resident readbacks now retain buffers
through fixture shutdown and throw on timeout. Synthetic shader input tests may
continue using 16F/32F when they deliberately test shader semantics, but a
readback destination must match its real production source format.

1. Preserve the old probe source/log/identity and pre-change measured data.
2. Add an explicit D3D11/12 format capability check and run the real GBuffer
   producer with typed RGBA32F readback at translations 0, 12,345, and 100,000.
   Adjacent visible positions must remain distinct and finite, with expected
   values checked against float32 ULP-based tolerances. They must not clamp at
   65,504. Preserve AO/material-model W and empty/background semantics.
3. Translate the same camera/receiver/local lights together. Compare linear
   HDR lighting against the origin case, then run shadow receiving separately
   so shadow-matrix precision is not confused with attachment precision.
4. Read the world-position output after one and two Decal passes at a large
   origin, covering both ping-pong outputs; require unchanged position values.
   If HDR RT3 is added, require authored emissive >1 and receiving metadata to
   survive both passes too.
5. Run existing GBuffer material, Decal image equivalence, SSR, SSAO, TAA, and
   volumetric device regressions. Add translated-scene samples where fixtures
   support actual production attachments rather than synthetic input alone.
6. Record representative 1080p and 1440p GPU timings and draw counts with
   decals off/on and SSR/SSAO enabled. Treat 4K cost as the explicit logical
   allocation table until an actual 4K device run is performed.

No claimed fix or performance acceptance follows solely from a successful
compile, `isTextureValid`, or changing the format enum.
