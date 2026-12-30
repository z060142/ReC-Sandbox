# Scene-Referred HDR Path — Pipeline Audit

Status: research (read-only audit), 2026-08-28

Scope: CRYENGINE 5.7.1 source at `E:\coding3\ReC_sandbox\CRYENGINE_Source`, as modified by the
CinematicCamera work already present in this repo. Every claim carries a `file:line` citation
against the working tree at the time of the audit; where something could not be determined from
the source it is marked **UNKNOWN**. Paths are given relative to the repo root
`E:\coding3\ReC_sandbox\CRYENGINE_Source\`. No file other than this report was modified.

---

## A. Render-target formats and precision

### A0. The three format-selection helpers

| Helper | Definition | Result |
|---|---|---|
| `CRendererResources::GetHDRFormat(withAlpha, lowQuality)` | `Code/CryEngine/RenderDll/Common/RendererResources.cpp:428-441` | `eTF_R16G16B16A16F`, downgraded to `eTF_R11G11B10F` when `!withAlpha` and the quality rules below permit |
| `CRendererResources::GetLDRFormat(precisionBits)` | `Common/RendererResources.cpp:443-451` | `eTF_R8G8B8A8`, or `eTF_R10G10B10A2` when `precisionBits` |
| `CRendererResources::GetDisplayFormat()` | `Common/RendererResources.cpp:453-458` | always `eTF_R8G8B8A8` |

`GetHDRFormat` body (`Common/RendererResources.cpp:430-440`):

```cpp
ETEX_Format candidate = eTF_R16G16B16A16F;
if (!withAlpha && s_hwTexFormatSupport.IsFormatSupported(eTF_R11G11B10F))
{
    if (CRenderer::CV_r_HDRTexFormat <= 1 && lowQuality)
        candidate = eTF_R11G11B10F;
    if (CRenderer::CV_r_HDRTexFormat <= 0)
        candidate = eTF_R11G11B10F;
}
return candidate;
```

`r_HDRTexFormat` is registered at `Common/RendererCVars.cpp:1192-1198` with **default 1**
("standard precision"); its change callback (`Common/RendererCVars.cpp:705-711`) only releases
permanent render objects.

With stock cvars:

* `nHDRFormat  = GetHDRFormat(false, false)` → **`eTF_R16G16B16A16F`**
* `nHDRAFormat = GetHDRFormat(true , false)` → **`eTF_R16G16B16A16F`** (alpha forces fp16)
* `nHDRQFormat = GetHDRFormat(false, true )` → **`eTF_R11G11B10F`**  ← the lossy one
* `nLDRPFormat = GetLDRFormat(true)`         → **`eTF_R10G10B10A2`** (UNORM, clamps to `[0,1]`)

ETEX → DXGI, `XRenderD3D9/DeviceManager/DeviceFormats.cpp`:

* `:86`  `m_FormatR8G8B8A8.CheckSupport(DXGI_FORMAT_R8G8B8A8_UNORM, "R8G8B8A8")`
* `:102` `m_FormatR11G11B10F.CheckSupport(DXGI_FORMAT_R11G11B10_FLOAT, "R11G11B10F")`
* `:103` `m_FormatR10G10B10A2.CheckSupport(DXGI_FORMAT_R10G10B10A2_UNORM, "R10G10B10A2")`
* `:104` `m_FormatR16G16B16A16.CheckSupport(DXGI_FORMAT_R16G16B16A16_UNORM, "R16G16B16A16")`
* `:106` `m_FormatR16G16B16A16F.CheckSupport(DXGI_FORMAT_R16G16B16A16_FLOAT, "R16G16B16A16F")`

`R11G11B10_FLOAT` has **no sign bit** and 6/6/5 mantissa bits: every negative value is clamped to
0 on write. This is the single most important precision fact in the current pipeline.

### A1. Every HDR / post render target

Created in `XRenderD3D9/GraphicsPipeline/Common/GraphicsPipeline.cpp`,
`CGraphicsPipelineResources::CreateHDRMaps()` at `:208-271`.

| Target (member) | Line | Size | Format (default cvars) | Notes |
|---|---|---|---|---|
| `m_pTexHDRTarget` (`$HDRTarget`) | `:221` | full | **R16G16B16A16F** | UAV; written by tiled shading |
| `m_pTexHDRTargetScaled[0][0]` (`$HDRTarget 1/2a`) | `:224` | 1/2 | R16G16B16A16F | bloom / sun-shafts source |
| `m_pTexHDRTargetScaled[1][0]` (`$HDRTarget 1/4a`) | `:225` | 1/4 | R16G16B16A16F | bloom / auto-exposure source |
| `m_pTexHDRTargetScaled[1][1]` (`$HDRTarget 1/4b`) | `:226` | 1/4 | R16G16B16A16F | bloom ping-pong |
| `m_pTexHDRTargetMaskedScaled[0][0..3]` | `:229-232` | 1/2 | R16G16B16A16F (`nHDRAFormat`) | DOF near/far layers |
| `m_pTexHDRTargetMaskedScaled[1][0..1]` | `:233-234` | 1/4 | R16G16B16A16F | |
| `m_pTexHDRTargetMaskedScaled[2][0..1]` | `:235-236` | 1/8 | R16G16B16A16F | |
| `m_pTexHDRTargetMaskedScaled[3][0..1]` | `:237-238` | 1/16 | R16G16B16A16F | |
| `m_pTexHDRTargetPrev[0]` (`$HDRTargetPrev_Left`) | `:239` | full | **R11G11B10F** (`nHDRQFormat`) | **lossy**; read by SSR, water, motion blur |
| `m_pTexHDRTargetPrev[1]` (`$HDRTargetPrev_Right`) | `:240` | full | **R11G11B10F** | |
| `m_pTexHDRTargetMasked` (`$HDRTargetMasked`) | `:241` | full | R16G16B16A16F | |
| `m_pTexSceneTargetR11G11B10F[0]` | `:243` | full | **R11G11B10F** | heavily shared — see below |
| `m_pTexSceneTargetR11G11B10F[1]` | `:244` | full | **R11G11B10F** | |
| `m_pTexHDRFinalBloom` (`$HDRFinalBloom`) | `:246` | 1/4 | **R11G11B10F** (`nHDRQFormat`) | **the bloom result is R11G11B10F** |
| `m_pTexVelocity` | `:248` | full | eTF_R8G8B8A8 | motion vectors, not colour |
| `m_pTexVelocityTiles[0..2]` | `:249-251` | tile | eTF_R8G8B8A8 | not colour |
| `m_pTexSceneCoCTemp` / `m_pTexSceneCoC[i]` | `:254`, `:259` | 1/2… | eTF_R16G16F | CoC, not colour |
| `m_pTexHDRMeasuredLuminance[i]` | `:266` | 1×1 | eTF_R16G16F | (luminance, illuminance) |

**`m_pTexSceneTargetR11G11B10F[]` is the most heavily shared lossy buffer in the pipeline.** Its
consumers, all working in R11G11B10F:

* **Subsurface scattering** — the tiled-shading compute writes the SSS diffuse accumulation into
  `[0]` as a UAV (`XRenderD3D9/GraphicsPipeline/TiledShading.cpp:121`
  `SetOutputUAV(2, …m_pTexSceneTargetR11G11B10F[0]);`, matching `TiledShading.cfi:1068`
  `DiffuseAccUAV[pixelCoord] = float3( diffuseAcc );`), and `CScreenSpaceSSSStage` blurs through
  `[1]` (`ScreenSpaceSSS.cpp:28`, `:57`).
* **Lens optics / flares** — `XRenderD3D9/GraphicsPipeline/LensOptics.cpp:29` renders into `[0]`,
  read back by the PostAA composite at `PostAA.cpp:401`.
* **Water caustics** — `Water.cpp:593` writes `[1]`, consumed by `TiledShading.cpp:97`.
* **Motion blur** — the copy at `MotionBlur.cpp:185` and the read at `:201`.

Other colour targets:

* `m_pTexSceneTarget` (`$SceneTarget`) — `GraphicsPipeline.cpp:313`, full res,
  `eHDRTF = GetHDRFormat(false,false)` → **R16G16B16A16F**. DOF/refraction scratch.
* `m_pTexDisplayTargetSrc` / `m_pTexDisplayTargetDst` — `GraphicsPipeline.cpp:294` / `:295`,
  full res, `nLDRPFormat` = **eTF_R10G10B10A2 (UNORM)**. *This is the tone-mapper's output
  target, so everything past the tone-map is hard-clamped to `[0,1]` in 10 bits.*
* `m_pTexDisplayTargetScaled[0..2]` — `GraphicsPipeline.cpp:289-291`, `nLDRPFormat`
  (**R10G10B10A2 UNORM**). **The sun-shafts stage uses these as its working buffers**
  (`XRenderD3D9/GraphicsPipeline/SunShafts.cpp:36-43`), so sun shafts are computed in a UNORM
  `[0,1]` buffer.
* `m_pTexDisplayTargetScaledTemp[0..1]` — `GraphicsPipeline.cpp:297-298`, same UNORM format.
* `m_pTexWaterVolumeRefl[0..1]` — `GraphicsPipeline.cpp:300-301`, `nHDRQFormat` → R11G11B10F.
* G-buffer `$SceneNormalsMap` / `$SceneDiffuse` / `$SceneSpecular` — `GraphicsPipeline.cpp:141-143`,
  all `eTF_R8G8B8A8` with `FT_USAGE_ALLOWREADSRGB`.
* HUD `m_pTexHUD3D[0..1]` — `GraphicsPipeline.cpp:337`, `:349`, `eTF_R8G8B8A8`.

Auto-exposure ladder (still allocated by the legacy resource manager):

* `CRendererResources::s_ptexHDRAdaptedLuminanceCur[0..7]` — 1×1, `eTF_R16G16F`,
  `Common/RendererResources.cpp:571-572`.
* `CRendererResources::s_ptexHDRToneMaps[i]` (`$HDRToneMap_i`) — `4^i` square, `eTF_R16G16F`,
  `Common/RendererResources.cpp:582-584`. Index 0 is 1×1 and carries `FT_STAGE_READBACK`.

**PostAA history ("prev back buffer") targets** — `XRenderD3D9/GraphicsPipeline/PostAA.cpp:622-656`:

```cpp
ETEX_Format accumulatorFormat = eTF_R16G16B16A16;                 // PostAA.cpp:627  (UNORM!)
if (CRenderer::CV_r_AntialiasingMode <= eAT_SMAA_2TX && CRendererCVars::CV_r_HDRTexFormat == 0)
    accumulatorFormat = eTF_R10G10B10A2;                          // PostAA.cpp:628-629
```

`$PrevBackBuffer0/1` (`PostAA.cpp:641-642`, `_R` variants `:647-649`) are therefore
**DXGI_FORMAT_R16G16B16A16_UNORM** — 16 bits but still clamped to `[0,1]`. Harmless today
because PostAA runs after tone-mapping; a hard blocker for HDR post-AA.

Formats that lose sign and/or range, summarised:

* **R11G11B10F (no sign, low mantissa):** `m_pTexHDRTargetPrev[]`, `m_pTexSceneTargetR11G11B10F[]`,
  `m_pTexHDRFinalBloom`, `m_pTexWaterVolumeRefl[]`.
* **R10G10B10A2 UNORM (`[0,1]` clamp):** `m_pTexDisplayTargetSrc/Dst`,
  `m_pTexDisplayTargetScaled[]`, `m_pTexDisplayTargetScaledTemp[]` — i.e. the whole LDR stage
  *and* the sun-shafts working set.
* **R16G16B16A16 UNORM (`[0,1]` clamp):** PostAA history buffers.
* **R8G8B8A8:** G-buffer, HUD, velocity, colour chart, swapchain.

### A2. Backbuffer / swapchain format and colour space

`CSwapChain::GetSwapChainFormat()` — `Common/SwapChain.cpp:38-72`:

```cpp
//	TODO: Activate once sRGB encoding is gone from the shader           // SwapChain.cpp:40
DXGI_FORMAT fmt = DXGI_FORMAT_R8G8B8A8_UNORM;                           // SwapChain.cpp:53
switch (CRendererCVars::CV_r_HDRSwapChain)
{
case 0: fmt = DXGI_FORMAT_R8G8B8A8_UNORM /*_SRGB*/; break;              // SwapChain.cpp:57
case 1: fmt = DXGI_FORMAT_R16G16B16A16_UNORM; break;                    // SwapChain.cpp:58
case 2: fmt = DXGI_FORMAT_R16G16B16A16_FLOAT; break;                    // SwapChain.cpp:59
#if defined(__dxgi1_5_h__) || false /* TODO */
case 3..9: /* BT.709 / BT.2020 variants */                              // SwapChain.cpp:61-67
#endif
}
```

**`r_HDRSwapChain` is never registered as a cvar.** Both `REGISTER_CVAR3("r_HDRSwapChain", …)`
calls sit inside an `#if 0` opened at `Common/RendererCVars.cpp:1161-1163`
(`// TODO: Activate once sRGB encoding is gone from the shader`) and closed at `:1190`; the
registrations themselves are at `:1165` and `:1174`. The variable is a zero-initialised static
(`Common/RendererCVars.cpp:185`, declared `Common/RendererCVars.h:248`), so
`CV_r_HDRSwapChain == 0` always and the swapchain is **`DXGI_FORMAT_R8G8B8A8_UNORM` — non-sRGB,
plain 8-bit UNORM**.

Consequences:

* No HDR swapchain is reachable at runtime. Cases 3–9 are behind a second
  `#if defined(__dxgi1_5_h__)` guard as well.
* Platform overrides: Durango `R8G8B8A8_UNORM` (`SwapChain.cpp:46`); **GNM/PS4 is the only sRGB
  swapchain** — `SwapChain.cpp:49` `DXGI_FORMAT_R8G8B8A8_UNORM_SRGB`; SDL2 `B8G8R8X8_UNORM`
  (`SwapChain.cpp:51`).
* Applied at `Common/SwapChain.cpp:85` (`scDesc.BufferDesc.Format = GetSwapChainFormat();`) and
  `:171` (`swapChainDesc.Format = …`).
* `CSwapChainBackedRenderDisplayContext::AllocateBackBuffers()` sets the proxy's `SRGBRead` flag
  by comparing the display format's sRGB twin against the swapchain surface format —
  `Common/RenderDisplayContext.cpp:286` and per-buffer at `:308` — which with a UNORM chain
  evaluates **false**.
* `Common/RenderDisplayContext.h:103` `GetColorFormat()` → `GetDisplayFormat()` → `eTF_R8G8B8A8`;
  `Common/RenderDisplayContext.h:100` `NeedsTempColor() { return false; }`, so no intermediate
  colour target is inserted.
* `Common/RenderDisplayContext.h:98`
  `bool IsHighDynamicRangeDisplay() const { return false; /* CRendererCVars::CV_r_HDRSwapChain */ }`
  — hard-coded false. `Common/Renderer.h:1309` `IsHDRDisplayEnabled()` is therefore always false,
  and `CD3D9Renderer::ResolveHighDynamicRangeDisplay` (`XRenderD3D9/DriverD3D.cpp:1326`)
  early-returns at `:1329`.
* `SetColorSpace1` / `CheckColorSpaceSupport` exist **only** as COM passthroughs in the DX12
  emulation shim — `XRenderD3D9/DX12/GI/CCryDX12SwapChain.hpp:269-284`,
  `XRenderD3D9/DX12/GI/CCryDX12GIOutput.cpp:59-61`. No `DXGI_COLOR_SPACE_RGB_*` constant is
  passed anywhere in `Code/`; there is no `IDXGIOutput6` / `DXGI_OUTPUT_DESC1` capability query.
* Vulkan is hard-coded SDR — `XRenderD3D9/Vulkan/API/VKSwapChain.cpp:146`
  `Info.imageColorSpace = VK_COLORSPACE_SRGB_NONLINEAR_KHR;`.

---

## B. Clamps and thresholds between lighting and the tone-mapper

### B3. Every clamp / threshold / limited-range encode on the colour path

**Deferred lighting output is clean.** The tiled shading compute shader writes the unclamped sum:

* `Engine/Shaders/HWScripts/CryFX/TiledShading.cfi:1054`
  `float3 finalCol = diffuseAcc * surfAlbedo + specularAcc;`
* `TiledShading.cfi:1071` `HDRSceneTargetUAV[pixelCoord] = float3( finalCol );`

There is **no `saturate` on the lighting result**. The nearby `saturate` at `TiledShading.cfi:1052`
is a diffuse/specular energy-conservation term on the albedo — a weight, not a range limit.

Everything after that, in pipeline order
(`CStandardGraphicsPipeline::ExecuteHDRPostProcessing()`,
`XRenderD3D9/GraphicsPipeline/StandardGraphicsPipeline.cpp:169-267`):

| # | Where | file:line | What it does | Affects |
|---|---|---|---|---|
| 1 | `$HDRTarget → $HDRTargetPrev` copy | `StandardGraphicsPipeline.cpp:188` | `CStretchRectPass` into an **R11G11B10F** target (`Common/UtilityPasses.cpp:24-60`) | **colour** — negatives clipped, precision lost; read by SSR / water / motion blur |
| 2 | DOF layer downscale / gather | `DepthOfField.cpp:704-706`, `:801-803`, `:901-903` | targets are `nHDRAFormat` = fp16 | colour, no clamp |
| 3 | DOF composition alpha | `DepthOfField.cfx:1614`, `:1633` `saturate(cLayerNear.a)` | blend weight | **mask/weight only** |
| 4 | DOF gather normalisation | `DepthOfField.cfx:1552-1553` `max(caccNear, 1e-6)` | divisor guard | weight |
| 5 | Motion-blur source copy | `MotionBlur.cpp:185` `m_passCopy.Execute(m_pTexHDRTarget, m_pTexSceneTargetR11G11B10F[0])` | **R11G11B10F** | **colour** |
| 6 | Motion-blur input select | `MotionBlur.cpp:201` — `m_pTexSceneTargetR11G11B10F[0]` or `m_pTexHDRTargetPrev[]` | both R11G11B10F | **colour** |
| 7 | Motion-blur weights | `MotionBlur.cfx:45-46`, `:158`, `:164` `saturate(...)` | sample weights / velocity | **weight only** |
| 8 | Half/quarter HDR downsample (bloom + exposure feed) | `StandardGraphicsPipeline.cpp:208-223` → `CStableDownsamplePass::Execute` (`Common/UtilityPasses.cpp:427-450`) | technique `DownsampleStable` | colour |
| 9 | Firefly suppression inside that downsample | `PostEffects.cfx:305-353` `tex /= 1 + GetLuminance(tex)` per tap; inverse `block /= (1 - GetLuminance(block))` at `:356-364` | reversible Reinhard weighting, but exact only for the average; enabled when `r_HDRBloomQuality >= 1` (default 2, `Common/RendererCVars.cpp:1212-1213`) | **colour of the bloom / exposure feed** |
| 10 | Luminance measure — NaN filter | `HDRPostProcess.cfx:750` `all(isfinite(cTex)) ? GetLuminance(cTex) : 0` | drops non-finite | metering |
| 11 | Luminance measure — albedo floor | `HDRPostProcess.cfx:743` `max(..., 0.01)`; `:747` `baseColorLum = 0.2` for zero-albedo (sky) | metering |
| 12 | Luminance measure — log epsilon | `HDRPostProcess.cfx:752-753` `log(fLum + 1e-6)` | metering |
| 13 | Eye-adaptation accumulate | `HDRPostProcess.cfx:792` `max(0, vAdaptedLum + …)` | metering (clamps negative luminance) |
| 14 | Streak / sunstar threshold | `HDRPostProcess.cfx:168-181`, soft-knee high pass on `max(r,g,b)`; threshold `HDR_Streaks_Threshold` default **4.0** (`Common/PostProcess/PostEffects.h:412`) | **colour of the streak layer only**; source untouched |
| 15 | Sun-shafts mask | `Sunshafts.cfx:136-151` writes `sceneDepth * dot(sceneCol, 1.32)` into `m_pTexDisplayTargetScaled[]` = **R10G10B10A2 UNORM** (`GraphicsPipeline.cpp:289-291`, `SunShafts.cpp:36-43`) | **colour, hard `[0,1]` clamp** |
| 16 | Sun-shafts gen falloff | `Sunshafts.cfx:166` `saturate(fSign) * saturate(1 - saturate(length(...)))` | radial weight | weight |
| 17 | **Tone map — exposure clamp** | `HDRPostProcess.cfx:810` `EV100 = clamp(EV100, HDREyeAdaptation.x, HDREyeAdaptation.y)` (EV mode); `:827` `fExposure = clamp(fSceneKey/vAdaptedLum.x, HDREyeAdaptation.y, HDREyeAdaptation.z)` (legacy mode) | **exposure scalar** |
| 18 | **Tone map — negative clip** | `HDRPostProcess.cfx:838` `half4 c = half4(max(cColor, 0), HDRFilmCurve.w)` | **colour** — negatives clipped |
| 19 | **Tone map — output saturate** | `HDRPostProcess.cfx:841` `cScene = saturate(compressedCol / compressedCol.w)` | **colour → `[0,1]`** |
| 20 | **Tone map — sRGB encode** | `HDRPostProcess.cfx:844` exact sRGB piecewise curve | **colour → display-referred** |
| 21 | Second saturate on the way out | `HDRPostProcess.cfx:871` `return saturate(vSample)` in `HDRToneMapSample` | colour (redundant) |
| 22 | Sun-shaft composite | `HDRPostProcess.cfx:964` `oSample += shafts * SunShafts_SunCol * (1 - oSample)` | **display-referred additive**, already past the sRGB encode |
| 23 | Colour-chart LUT | `HDRPostProcess.cfx:968` → `PostEffectsLib.cfi:191` `float3 lookup = saturate(cImage) * scale + bias` | **colour, `[0,1]` domain only** |
| 24 | HDR dithering | `HDRPostProcess.cfx:970` (`%_RT_SAMPLE6`) → `ApplyRandomDithering` `:879-885`, ±1/255 in sRGB space; `r_HDRDithering` default **1** (`Common/RendererCVars.cpp:2918-2922`) | colour, ±1 LSB |
| 25 | Tone-map render target | `ToneMapping.cpp:96` `SetRenderTarget(0, m_pTexDisplayTargetDst)` → **R10G10B10A2 UNORM** | **colour, hard clamp** |
| 26 | TAA history neighbourhood clamp | `PostAA.cfx:255` `cHistory.rgb = clamp(cHistory.rgb, cMin, cMax)` | colour (intended AA behaviour) |
| 27 | TAA sharpen | `PostAA.cfx:179` `cM = saturate(lerp(cBlur, cM, params.x))` | **colour → `[0,1]`** |
| 28 | PostAA composite sharpening | `PostAA.cfx:1037` `sqrt(saturate(lerp(cFiltered, Color*Color, vParams.x)))` | **colour → `[0,1]`**, in a squared ("gamma 2") space |
| 29 | PostAA composite output | `PostAA.cfx:1064`, `:1185` `OUT.Color = saturate(OUT.Color)` | colour |
| 30 | Optional broadcast range limit | `PostAA.cfx:1188-1191` `LimitREC709_8Bit()` (`CommonMath.cfi:231-235`, 16–235) behind `r_ColorRangeCompression` (default **0**, `Common/RendererCVars.cpp:2207-2211`) | colour, off by default |

C++ constants worth naming:

* `RENDERER_LIGHT_UNIT_SCALE = 10000.0f` — `CryCommon/CryRenderer/IRenderer.h:778`, with the
  comment at `:777` `//! Scale factor between photometric and internal light units.`
  Mirrored in HLSL as `#define LIGHT_UNIT_SCALE 10000.0f` at `HDRPostProcess.cfx:799`.
* `m_vHDREyeAdaptation = Vec3(0.05f, 0.8f, 0.9f)` — `Cry3DEngine/3dEngine.cpp:239` (overwritten
  every frame by TOD, see §C5).
* `m_vHDRFilmCurveParams = Vec4(1,1,1,1)` — `Cry3DEngine/3dEngine.cpp:238`.
* `m_fHDRBloomAmount = 0.0f` — `Cry3DEngine/3dEngine.cpp:240`; scaled ×0.3 at
  `Cry3DEngine/3dEngine.cpp:2755` and again ×1/8 at `ToneMapping.cpp:131`.
* **`r_HDRRangeAdapt` is dead code.** `#define HDR_RANGE_ADAPT_DEFAULT_VAL 0` at
  `Common/Renderer.h:118`; the cvar and its `Max` / `MaxRange` / `LBufferMax` siblings
  (`Common/RendererCVars.cpp:1260-1283`) have **no readers anywhere in the renderer**.
* **No bloom threshold exists.** `HDRBloomGaussianPS` (`HDRPostProcess.cfx:126-149`) is a pure
  separable Gaussian over the whole quarter-res HDR target. The only thresholding in the glare
  family is the streak / diffraction / halation soft knee (row 14).
* `r_HDRVignetteAmount` default **0.0** — `Common/RendererCVars.cpp:1543`; the vignetting map is
  `%ENGINE%/EngineAssets/Shading/vignetting.tif` (`Common/RendererResources.cpp:289`).

### B4. Where TAA / PostAA sits, and what range it assumes

**PostAA runs entirely *after* tone-mapping**, on display-referred sRGB data.

* `CStandardGraphicsPipeline::Execute()` calls `ExecuteHDRPostProcessing()` (which ends with the
  tone-map) at `StandardGraphicsPipeline.cpp:472`, then the LDR post stage at `:486-489`.
* `CPostAAStage::Execute()` (`PostAA.cpp:545-585`) takes `pCurrRT = m_pTexDisplayTargetDst`,
  `pTempRT = m_pTexDisplayTargetSrc` (`:552-553`) — both R10G10B10A2 UNORM — and writes the final
  composite into `RenderView()->GetColorTarget()` (`:572`), the R8G8B8A8 output.
* The post-effect dispatcher switches off the "alt back buffer" exactly at the PostAA slot:
  `if (id >= EPostEffectID::PostAA) m_context.EnableAltBackBuffer(false);` in
  `CPostEffectStage::Execute()` (`XRenderD3D9/GraphicsPipeline/PostEffects.cpp`).

Resolve details:

* **SMAA edge detection is luminance-weighted and assumes sRGB-encoded input.**
  `PostAA.cfx:329` `const half3 weights = GetLuminanceWeights();` then `:330-332`, `:344-345`,
  `:352-353` `SRGBToLinearApproximation(LumEdSMAA_Source.Load(...), weights)`.
  `GetLuminanceWeights()` returns Rec.709 `(0.2126, 0.7152, 0.0722)` — `CommonMath.cfi:128-131`.
* **The temporal resolve is a plain RGB neighbourhood clamp, not a tone-mapped resolve.**
  `PostAA.cfx:255` `cHistory.rgb = clamp(cHistory.rgb, cMin, cMax);` with `cMin/cMax` from the
  3×3 neighbourhood; TSAA weights on `length()` differences (`:225-242`). There is **no**
  `x/(1+L)` tone-map / inverse-tone-map pair anywhere in `PostAA.cfx`.
* Assumed range is therefore **`[0,1]` display-referred**: the history buffer is UNORM
  (`PostAA.cpp:627`), the sharpen filter does `sqrt(saturate(...))` on squared values
  (`PostAA.cfx:1037`), and the composite ends in `saturate` (`:1185`).

Default AA mode is `eAT_DEFAULT_AA = eAT_SMAA_1TX` (`Common/Renderer.h:30`, registered
`Common/RendererCVars.cpp:1452`), which *is* in `eAT_REQUIRES_PREVIOUSFRAME_MASK`
(`Common/Renderer.h:40`) — so the temporal path with the UNORM history buffer is the default.

---

## C. Exposure and tone-mapping

### C5. Eye adaptation, end to end

**Pass 1 — initial luminance downsample.** `CAutoExposureStage::MeasureLuminance()` —
`XRenderD3D9/GraphicsPipeline/AutoExposure.cpp:28-127`. Technique `HDRSampleLumInitial`
(`:57`), rendering into `s_ptexHDRToneMaps[NUM_HDR_TONEMAP_TEXTURES-1]` (`:61`). Inputs (`:65-68`):
`m_pTexHDRTargetScaled[1][0]` (quarter-res HDR) plus the three G-buffer targets.

Shader `HDRSampleLumInitialPS` — `HDRPostProcess.cfx:725-757`. Four rotated-grid taps
(offsets set at `AutoExposure.cpp:81-82`); per tap it decodes the G-buffer for an albedo estimate
(`HDRPostProcess.cfx:736-747`) and accumulates two log quantities:

```hlsl
vLumInfo.x += log(fLum + 1e-6);                      // Luminance     // :752
vLumInfo.y += log(fLum / baseColorLum * PI + 1e-6);  // Illuminance   // :753
```

**Pass 2 — iterative 4×4 reduction.** `AutoExposure.cpp:91-121`, technique
`HDRSampleLumIterative` (`:103`), shader `HDRPostProcess.cfx:761-778`. The last iteration
(`curTexture == 0` → `%_RT_SAMPLE0`, set at `AutoExposure.cpp:98-99`) applies
`vResampleSum = exp(vResampleSum)` (`HDRPostProcess.cfx:773`), turning the log-average into a
geometric mean. Result lands in the 1×1 `s_ptexHDRToneMaps[0]`, copied to
`m_pTexHDRMeasuredLuminance[gpu]` at `AutoExposure.cpp:123-126`.

**Pass 3 — temporal adaptation.** `CAutoExposureStage::AdjustExposure()` —
`AutoExposure.cpp:129-173`. Ping-pongs the eight 1×1 `s_ptexHDRAdaptedLuminanceCur[]` textures
(`:136-142`), technique `HDRCalculateAdaptedLum` (`:149`), shader `HDRPostProcess.cfx:786-793`:

```hlsl
return max(0, vAdaptedLum + (vCurrentLum - vAdaptedLum) * ElapsedTime.yyzz);   // :792
```

with `ElapsedTime.y = 1 - exp(-r_HDREyeAdaptationSpeed * dt)` and
`.z = 1 - exp(-r_HDRRangeAdaptationSpeed * dt)` (`AutoExposure.cpp:164-169`). Defaults:
`r_HDREyeAdaptationSpeed` **1.0** (`Common/RendererCVars.cpp:1286-1288`),
`r_HDRRangeAdaptationSpeed` **4.0** (`Common/RendererCVars.cpp:1294-1296`). The result texture
pointer is published as `CRendererResources::s_ptexCurLumTexture` (`AutoExposure.cpp:142`).

**The two modes.** `r_HDREyeAdaptationMode` is registered at
`Common/RendererCVars.cpp:1290-1293` with **default 2**:

```
  1: Standard auto exposure (using EV values)
  2: Legacy auto exposure for backwards compatibility (CE 3.6 to 3.8.1)
```

`CToneMappingStage::Execute()` maps that onto a shader flag and a constant:

```cpp
if (CRenderer::CV_r_HDREyeAdaptationMode == 2) rtMask |= g_HWSR_MaskBit[HWSR_SAMPLE4]; // ToneMapping.cpp:80-81
m_passToneMapping.SetConstant(eyeAdaptationName,
    CRenderer::CV_r_HDREyeAdaptationMode == 2 ? hdrSetupParams[4] : hdrSetupParams[3],
    eHWSC_Pixel);                                                                      // ToneMapping.cpp:126
```

Mode 1 — **EV-based**, `ComputeExposure()` at `HDRPostProcess.cfx:801-816`:

```hlsl
half EV100 = log2(fIlluminance * LIGHT_UNIT_SCALE * 100.0 / 330.0);                       // :804
EV100 -= ((clamp(log10(fIlluminance*LIGHT_UNIT_SCALE + 1), 0.1, 5.2) - 3.0)/2.0)
         * HDREyeAdaptation.z;                                                           // :807
EV100 = clamp(EV100, HDREyeAdaptation.x, HDREyeAdaptation.y);                            // :810
float maxLum = exp2(EV100);                                                              // :813
return (LIGHT_UNIT_SCALE / 1.2f) * rcp(maxLum);                                           // :815
```

This is a textbook ISO-100 photographic model: `C = 330`, `L_sat = 1.2 · 2^EV100`. Here
`HDREyeAdaptation = hdrSetupParams[3] = Vec4(m_vHDREyeAdaptation, 1)` = (EV min, EV max, EV auto
compensation). TOD defaults, `Cry3DEngine/EnvironmentPreset.cpp`:

* `:379` "EV Min" `PARAM_HDR_EYEADAPTATION_EV_MIN` default **4.5** (range −10…20)
* `:380` "EV Max" `PARAM_HDR_EYEADAPTATION_EV_MAX` default **17.0**
* `:381` "EV Auto compensation" default **1.5** (range −5…5)

pushed into the 3D engine at `Cry3DEngine/TimeOfDay.cpp:1016-1019`. That is a **12.5-stop
adaptation window** before auto-compensation.

Mode 2 — **legacy Krawczyk**, `HDRPostProcess.cfx:824-828` under `%_RT_SAMPLE4`:

```hlsl
const half fSceneKey = 1.03h - 2.0h / (2.0h + log2(vAdaptedLum.x + 1.0));                // :826
fExposure = clamp(fSceneKey / vAdaptedLum.x, HDREyeAdaptation.y, HDREyeAdaptation.z);    // :827
```

with `HDREyeAdaptation = hdrSetupParams[4] = Vec4(m_vHDREyeAdaptationLegacy, 1)` = (scene key,
min exposure, max exposure). TOD defaults, shown under the "Obsolete" group,
`Cry3DEngine/EnvironmentPreset.cpp:426-428`: scene key **0.18**, min exposure **0.36**, max
exposure **2.8** (`Cry3DEngine/TimeOfDay.cpp:1021-1024`).

**How the exposure scalar reaches the shader.** It does not — the shader *computes* it from the
1×1 adapted-luminance texture:

* Texture slot 1 = `CRendererResources::s_ptexCurLumTexture` — `ToneMapping.cpp:105`.
* Constant `HDREyeAdaptation` (`float4`, declared `HDRPostProcess.cfx:26`) — set at
  `ToneMapping.cpp:126`.
* Read in the shader as `luminanceTex.Load(int3(0,0,0))` → `vAdaptedLum`
  (`HDRPostProcess.cfx:958`); `.x` is average luminance, `.y` average illuminance.
* `FilmMapping()` calls `ComputeExposure(vAdaptedLum.y)` at `HDRPostProcess.cfx:820`.

**Every consumer of the exposure / luminance data:**

| Consumer | file:line | What it reads |
|---|---|---|
| `CToneMappingStage` (main) | `ToneMapping.cpp:105`, `:126` | `s_ptexCurLumTexture`, `HDREyeAdaptation` |
| `CToneMappingStage::ExecuteDebug` | `ToneMapping.cpp:179`, `:193` | same (`r_HDRDebug 2` = `HDRPostProcess.cfx:982-986`, exposure ×1e-5 then sRGB, no film curve) |
| `CToneMappingStage::DisplayDebugInfo` | `ToneMapping.cpp:239-291` | CPU readback of `s_ptexHDRToneMaps[0]`; replicates both exposure formulas for the on-screen text |
| **`CPostAAStage::DoFinalComposition` (film grain)** | `PostAA.cpp:462`, `:476`, `:495` | binds `s_ptexCurLumTexture` to slot 7 and `hdrSetupParams[4]` to `HDREyeAdaptation`; used by `ApplyFilmGrain` (`PostAA.cfx:905-923`) **only** when `r_GrainEnableExposureThreshold` (default **0**, `Common/RendererCVars.cpp:1302-1305`) |
| **`CScreenSpaceReflectionsStage`** | `ScreenSpaceReflections.cpp:63` | binds `m_pTexHDRMeasuredLuminance[gpu]` to the raytracing pass |
| `CFogStage` | `Fog.cpp:236-239` | `m_vSceneLuminanceInfo.x` and `m_fAdaptedSceneScale` — **both hard-wired to 1.0**, see §C7 |

Bloom, DOF, sun shafts and motion blur do **not** read exposure.

**Note for the CinematicCamera plugin.** `CCinematicCameraComponent::ApplyExposureGlobalParam()`
(`Code/CryPlugins/CinematicCamera/Module/CinematicCameraComponent.cpp:1691-1769`) drives
`E3DPARAM_HDR_EYEADAPTATION_PARAMS`, i.e. `hdrSetupParams[3]` — the **EV-based** window
(`:1742-1744` AutoBiased, `:1759-1760` Manual). With the shipped default
`r_HDREyeAdaptationMode = 2` the tone-mapper feeds `hdrSetupParams[4]` instead
(`ToneMapping.cpp:126`) and takes the legacy Krawczyk branch (`HDRPostProcess.cfx:826-827`), so
those writes have **no effect** unless `r_HDREyeAdaptationMode 1` is set.

### C6. The tone-map itself

* Stage: `CToneMappingStage::Execute()` — `XRenderD3D9/GraphicsPipeline/ToneMapping.cpp:44-148`.
* Shader: `CShaderMan::s_shHDRPostProcess` (`ToneMapping.cpp:59`), technique **`HDRFinalPass`**
  (`ToneMapping.cpp:94`), declared `HDRPostProcess.cfx:1750-1757`, pixel shader
  `HDRFinalScenePS` (`HDRPostProcess.cfx:920-976`).
* Siblings: `HDRFinalDebugPass` (`:1759-1766`, C++ `ToneMapping.cpp:150-200`) and
  `HDRFinalPassFixedExposure` (`:1768-1775`) — the latter's C++ entry
  `CToneMappingStage::ExecuteFixedExposure` is **`return;`-ed out** at `ToneMapping.cpp:206-207`,
  so it is dead.
* Static feature flags (`ToneMapping.cpp:78-91`): `SAMPLE1` colour grading, `SAMPLE2` vignetting,
  `SAMPLE3` bloom, `SAMPLE4` legacy exposure, `SAMPLE5` sun shafts, `SAMPLE6` dithering.

**The curve** — `FilmMapping()`, `HDRPostProcess.cfx:818-846`, the Hable/Uncharted-2 filmic
operator with its shoulder/linear/toe knobs scaled by `HDRFilmCurve`:

```hlsl
half3 cColor = fVignetting * fExposure * lerp(cScene, cBloom, saturate(HDRBloomColor));   // :830
half fLuminance = GetLuminance(cColor);                                                   // :833
cColor = fLuminance + HDRColorBalance.a * (cColor - fLuminance);   // saturation          // :834
cColor *= HDRColorBalance.rgb;                                     // colour balance      // :835
half4 c = half4(max(cColor, 0), HDRFilmCurve.w);                                          // :838
const half ShoStren = 0.22*HDRFilmCurve.x, LinStren = 0.3*HDRFilmCurve.y, LinAngle = 0.1,
           ToeStren = 0.2, ToeNum = 0.01*HDRFilmCurve.z, ToeDenom = 0.3;                  // :839
half4 compressedCol = ((c*(ShoStren*c + LinAngle*LinStren) + ToeStren*ToeNum)
                     / (c*(ShoStren*c + LinStren)     + ToeStren*ToeDenom)) - ToeNum/ToeDenom; // :840
cScene = saturate(compressedCol / compressedCol.w);                                       // :841
cScene = (cScene < 0.0031308) ? 12.92h*cScene
       : 1.055h*pow(cScene, 1.0h/2.4h) - half3(0.055h,0.055h,0.055h);                     // :844
```

`HDRFilmCurve` = `hdrSetupParams[0]` = `m_vHDRFilmCurveParams` (`Cry3DEngine/3dEngine.cpp:2754`),
default `(1,1,1,1)` (`Cry3DEngine/3dEngine.cpp:238`) → shoulder 0.22, linear 0.3, toe-numerator
0.01, white point 1.0 (`.w` is the `compressedCol.w` normaliser).

There is **no separate "HDR_Legacy" curve branch** — the `%_RT_SAMPLE4` branch swaps the
*exposure* formula only.

**Gamma / sRGB encode point:** `HDRPostProcess.cfx:844`, inside `FilmMapping`, using the exact
piecewise sRGB inverse-EOTF. That is the only encode in the main path; duplicate inlined copies
exist at `HDRPostProcess.cfx:986` (debug pass), `:1021` (dead fixed-exposure pass),
`DeferredShading.cfx:1090-1093` (`ToSRGB` for the G-buffer debug view) and `ReferenceImage.cfx:31`.
Everything downstream — sun shafts (`:964`), colour chart (`:968`), dithering (`:970`), PostAA,
film grain, sharpening, vignette/viewfinder overlays — operates on **sRGB-encoded,
display-referred** values.

**Colour grading relative to the tone-map:** applied **after** the curve *and* after the sRGB
encode, at `HDRPostProcess.cfx:966-969` (`%_RT_SAMPLE1` → `TexColorChart2D(...)`), with
`%_RT_SAMPLE1` set at `ToneMapping.cpp:82-83` and the chart bound to slot 8 at `:108`.

* LUT resolution: `IColorGradingCtrl::s_colorChartSize = 16`, unwrapped to a **256 × 16** 2-D
  strip — `CryCommon/Cry3DEngine/IColorGradingCtrl.h:22-24`.
* LUT format: `const ETEX_Format COLORCHART_FORMAT = eTF_R8G8B8A8;` —
  `XRenderD3D9/GraphicsPipeline/ColorGrading.cpp:9`; targets `ColorGradingMergedLayer`
  (`:38`) and `ColorGradingFinalMerged` (`:44`). The RC preset treats charts as raw data —
  `Code/Tools/RC/rc.ini:348-354` `[ColorChart] colorspace=linear,linear`.
* Lookup: `PostEffectsLib.cfi:183-208`, with `float3 lookup = saturate(cImage) * scale + bias;`
  at `:191` — **domain hard-limited to `[0,1]`** — hardware bilinear within a slice and a manual
  lerp across the two neighbouring blue slices (`:201-206`).
* Chart build is two passes: `MergeColorCharts` (`PostEffectsGame.cfx:1169-1201`, dispatched
  `ColorGrading.cpp:145-176`) then `CombineColorGradingWithColorChart`
  (`PostEffectsGame.cfx:1237-1282`, dispatched `ColorGrading.cpp:185-218`), which bakes levels
  (`:1014`), photo filter (`:1030`), the composed colour matrix (`:1049`) and selective colour
  (`:1082`) into the chart. Cached every `r_ColorgradingChartsCache` frames
  (`ColorGrading.cpp:240`).
* A second application exists on the lens-flare path: `PostAA.cfx:1053-1055` (`%_RT_SAMPLE5`),
  enabled from `PostAA.cpp:430-439` (`r_FlaresEnableColorGrading`).

### C7. Existing pre-exposure, and where one could go

**There is no pre-exposure today, but the hook already exists and is wired.**

`CD3D9Renderer::m_fAdaptedSceneScaleLBuffer` (declared `XRenderD3D9/DriverD3D.h:699`, alongside
`m_fAdaptedSceneScale` `:698`, `m_fScotopicSceneScale` `:697`, `m_vSceneLuminanceInfo` `:695`) is
multiplied into light colours **at injection time**:

* `XRenderD3D9/GraphicsPipeline/TiledLightVolumes.cpp:824-828`
  `float intensityScale = rd->m_fAdaptedSceneScaleLBuffer;` then
  `lightShadeInfo.color = Vec4(renderLight.m_Color.r * intensityScale, …)` — **every
  deferred/tiled light**.
* `Common/RenderView.cpp:591` and `:599`
  `sunColor *= gcpRendD3D->m_fAdaptedSceneScaleLBuffer;  // Apply LBuffers range rescale` —
  **the sun**, in both the secondary-viewport and main-viewport branches.
* `XRenderD3D9/GraphicsPipeline/ClipVolumes.cpp:272`
  `Vec4(gEnv->p3DEngine->GetSkyColor() * gcpRendD3D->m_fAdaptedSceneScaleLBuffer, …)` — **sky /
  clip-volume ambient**.
* `XRenderD3D9/GraphicsPipeline/VolumetricFog.cpp:1043`
  `const float itensityScale = rd->m_fAdaptedSceneScaleLBuffer;` — **volumetric fog lights**.
* `XRenderD3D9/GraphicsPipeline/Fog.cpp:236-239` passes
  `Vec4(m_vSceneLuminanceInfo.x, m_fAdaptedSceneScale, 0, 0)` to the fog shader as `HDRParams`.

Every assignment to these variables in the tree sets them to **1.0** and nothing else:
`Common/RendererResources.cpp:593`, `XRenderD3D9/D3DHDRRender.cpp:219`,
`XRenderD3D9/D3DRendPipeline.cpp:607`, `XRenderD3D9/DriverD3D.cpp:78` and `:127`. The mechanism
is a live but permanently-neutral pre-exposure multiplier.

Of the four siblings, **only `m_fAdaptedSceneScaleLBuffer` is actually wired into shading** (the
five sites above). `m_fAdaptedSceneScale` has exactly one reader, `Fog.cpp:237`, which feeds the
dead `HDRParams2` constant (§G14); `m_vSceneLuminanceInfo` likewise has one reader, `Fog.cpp:236`,
into the same dead constant; and **`m_fScotopicSceneScale` has no readers at all**
(declared `XRenderD3D9/DriverD3D.h:697`, assigned only in the five initialisers above).

The **earliest point** at which exposure could be applied is therefore exactly those five sites,
before any light is written into `m_pTexHDRTarget`. The **next-earliest** single choke point is
the tiled-shading write itself (`TiledShading.cfi:1071`); after that, the
`$HDRTarget → $HDRTargetPrev` copy at `StandardGraphicsPipeline.cpp:188`.

Note that pre-exposure at those sites would **not** cover emissive materials, which bypass the
deferred path entirely (see §D4), nor the skybox (§D3), nor anything drawn into the forward
transparent lists.

Other "scene scale" constants:

* `RENDERER_LIGHT_UNIT_SCALE = 10000.0f` — `CryCommon/CryRenderer/IRenderer.h:778`. See §D.
* `C3DEngine::m_fLightsHDRDynamicPowerFactor` — `Cry3DEngine/3dEngine.cpp:236`, init `0.0f`.
* `C3DEngine::m_fHDRMultiplier` = `powf(HDRDynamicMultiplier, PARAM_HDR_DYNAMIC_POWER_FACTOR)`
  — `Cry3DEngine/TimeOfDay.cpp:1014`, with `HDRDynamicMultiplier = 2.0f`
  (`CryCommon/Cry3DEngine/I3DEngine.h:43`) and the TOD default power factor **0.0** under the
  "Deprecated" group (`Cry3DEngine/EnvironmentPreset.cpp:417`) ⇒ **1.0**, a no-op. It still gates
  the fog and night-sky multipliers (`Cry3DEngine/TimeOfDay.cpp:1057-1064`).
* **`r_HDRGammaMultiplier` does not exist** in this tree. The only gamma cvar path is the OS
  gamma ramp, `r_Gamma` (`Common/RendererCVars.cpp:2850-2854`, default 1.0), applied outside the
  render graph via `SetDeviceGammaRamp` (`XRenderD3D9/D3DSystem.cpp:468`, ramp built at
  `:477-529`, entry point `SetGammaDelta` at `:531`, driven per-frame from
  `XRenderD3D9/DriverD3D.cpp:1085-1086`).

### C8. Ordered list of passes after the tone-map (the "LDR" stage)

From `CStandardGraphicsPipeline::Execute()` — `StandardGraphicsPipeline.cpp:468-503`:

1. **Tone map** → `m_pTexDisplayTargetDst` (R10G10B10A2). `ExecuteHDRPostProcessing()` at `:472`,
   ending in `CToneMappingStage::Execute()` (`:266`).
2. **`CSceneForwardStage::ExecuteAfterPostProcessHDR()`** — `:475`, implemented
   `SceneForward.cpp:1137-1167`. Draws `EFSLIST_AFTER_HDRPOSTPROCESS` items straight into
   `m_pTexDisplayTargetDst` (`:1149`). Hardcoded (render-item-list driven).
3. **`CPostEffectStage::Execute()`** — `:487` (`XRenderD3D9/GraphicsPipeline/PostEffects.cpp`).
   If inactive, a straight blit
   `m_PostToFramePass->Execute(m_pTexDisplayTargetDst, pRenderView->GetRenderOutput()->GetColorTarget())`
   at `:489`. Inside, effects run **in `EPostEffectID` enum order** —
   `Common/PostProcess/PostProcess.h:12-64`:

   | Order | ID | Stage | Param-controlled? |
   |---|---|---|---|
   | 0 | `SunShafts` | HDR (already consumed by the tone-map) | `SunShafts_*` params |
   | 1 | `MotionBlur` | HDR (`CMotionBlurStage`) | `MotionBlur_*` (`Common/PostProcess/PostEffects.h:37-54`) |
   | 2 | `ColorGrading` | HDR (`CColorGradingStage`) | `Global_User_*` (`Common/PostProcess/PostProcess.cpp:385-394`) |
   | 3 | `DepthOfField` | HDR (`CDepthOfFieldStage`) | `Dof_*`, `Dof_User_*` (`Common/PostProcess/PostEffects.h:208-262`) |
   | 4 | `HUDSilhouettes` | LDR | params |
   | 5 | **`PostAA`** | **LDR — `CPostAAStage`** | `r_Antialiasing*` cvars only |
   | 6 | `UnderwaterGodRays` | LDR | params |
   | 7 | `VolumetricScattering` | LDR | params |
   | 8 | `Sharpening` | LDR (`Common/PostProcess/PostEffects.cpp:270-291`) | `FilterSharpening_Type/Amount` (`Common/PostProcess/PostEffects.h:595-596`) **plus** cvars `r_Sharpening` / `r_ChromaticAberration` (`Common/RendererCVars.cpp:1307-1317`) |
   | 9 | `Blurring` | LDR | params |
   | 10 | `UberGamePostProcess` | LDR | params |
   | 11-13 | `NightVision`, `SonarVision`, `ThermalVision` | LDR | params |
   | 14 | `FlashBang` | LDR | params |
   | 15 | `ImageGhosting` | LDR | params |
   | 16 | `NanoGlass` | LDR | params |
   | 17-21 | `RainDrops`, `WaterDroplets`, `WaterFlow`, `ScreenBlood`, `ScreenFrost` | LDR | params |
   | 22 | `KillCamera` | LDR | params |
   | 23 | `AlienInterference` | LDR | params |
   | 24 | `PostStereo` | LDR | params |
   | 25 | `HUD3D` | LDR (`XRenderD3D9/GraphicsPipeline/PostEffects.cpp:1445`) | params |
   | 26 | `ScreenFader` | LDR | params |
   | 27 | `Post3DRenderer` | LDR | params |
   | 28 | `HDRStreaks` | **parameter container only** — passes live in `CBloomStage` | `HDR_Streaks_*` (`Common/PostProcess/PostEffects.h:408-421`) |
   | 29 | `HDRHalation` | **parameter container only** — passes live in `CBloomStage` | `HDR_Halation_*` |

4. **Inside PostAA** (`PostAA.cpp:545-585`), sub-order:
   a. `ApplySMAA` (`:562-563`) — techniques `LumaEdgeDetectionSMAA`, `BlendWeightSMAA`
      (`PostAA.cpp:271`), `NeighborhoodBlendingSMAA` (`:306`); shader `PostAA.cfx:826`, `:836`,
      `:846`.
   b. `ApplyTemporalAA` (`:565-566`) — technique `PostAA` (`PostAA.cpp:344`, shader
      `PostAA.cfx:814`).
   c. `DoFinalComposition` (`:573`) — technique `PostAAComposites` (`PostAA.cpp:444`, shader
      `PostAA.cfx:1196-1203`). One pass, in order: lens-flare composite + chroma shift
      (`%_RT_SAMPLE1/3`), **sharpening** (`PostAA.cfx:1037`), lens distortion / letterbox /
      lateral CA (`PostAA.cpp:497-507`), **film grain** (`PostAA.cfx:905-923`), `saturate`,
      **viewfinder overlays / focus peaking** (`PostAA.cfx:1067-1122`, driven from
      `PostAA.cpp:509-538`), colour-chart re-grade for flares (`%_RT_SAMPLE5`,
      `PostAA.cfx:1053-1055`), and optional `LimitREC709_8Bit` (`PostAA.cfx:1188-1191`).
5. **`CSceneForwardStage::ExecuteAfterPostProcessLDR()`** — `:492`,
   `SceneForward.cpp:1169-1199`, draws `EFSLIST_AFTER_POSTPROCESS` into the final colour target
   (`:1181`). Hardcoded.
6. **Selection highlight / helpers** (editor only) — `:495-499`.
7. **Tone-map debug text** — `:502-503` (`ToneMapping.cpp:239-291`).

Hardcoded (not exposed through `PostEffects` params): the tone-map itself, dithering
(`r_HDRDithering`), vignetting amount (`r_HDRVignetteAmount`), the SMAA/TAA chain,
`r_ColorRangeCompression`, lens distortion / guides / peaking (all `r_Lens*` cvars, read
`PostAA.cpp:497-538`), and the two `ExecuteAfterPostProcess*` forward lists.

---

## D. Units and scale of light sources

### D9a. Point / projector / area / probe lights — **no physical unit at all**

Authored properties, `Code/CryPlugins/CryDefaultEntities/Module/DefaultComponents/Lights/ILightComponent.h`:

* `:74-76` `ColorF m_color = ColorF(1.f); Schematyc::Range<0,10000,0,100> m_diffuseMultiplier = 1.f;
  Schematyc::Range<0,10000> m_specularMultiplier = 1.f;`
* Reflected at `:182-183` with the labels `"Diffuse Multiplier"` / `"Specular Multiplier"` —
  **no unit string, default 1.0**.
* `:58` `Schematyc::Range<0,64000> m_attenuationBulbSize = SRenderLight().m_fAttenuationBulbSize;`
  (default **0.1 m**, `CryCommon/CryRenderer/IShader.h:2462`), described at `:158`
  `"…a value of 1 means that the light is at full intensity within a 1 meter ball before it
  begins to fall-off."`
* Area shape `:114-115` `m_width = 1.0f; m_height = 1.0f;` — **area size never normalises
  intensity anywhere**, so doubling the plate doubles emitted flux.
* `PointLightComponent.h:63`, `:75` — `m_radius` default `10.f`.

Component → `SRenderLight`, `PointLightComponent.cpp`:

```cpp
light.SetLightColor(m_color.m_color * m_color.m_diffuseMultiplier);   // :43
light.SetSpecularMult(m_color.m_specularMultiplier);                  // :44
light.m_fHDRDynamic = 0.f;                                            // :52
```

Identical in `ProjectorLightComponent.cpp:45-48` and `EnvironmentProbeComponent.h:407-410`. It is
a plain component-wise multiply — **no conversion**.

`m_fHDRDynamic` is dead: `CryCommon/CryRenderer/IShader.h:2411`
`float m_fHDRDynamic = 0; //!< <DEPRECATED> …`, and its only renderer consumer is commented out at
`Common/Renderer.cpp:2015-2020`.

Radius is *derived from* intensity — `CryCommon/CryRenderer/IShader.h:2133-2145`:

```cpp
float fIntensity = m_Color.Luminance() * GetIntensityScale();
m_fRadius = min(GetRadiationRadius(fIntensity, IlluminanceThreshold()), m_fClipRadius);
...
// Adjust light intensity so that the intended brightness is reached 1 meter from the light's surface
return sqr(1.0f + m_fAttenuationBulbSize);
```

with `#define ILLUMINANCE_THRESHOLD 0.004f` (`IShader.h:2063`, cvar
`e_LightIlluminanceThreshold` at `Cry3DEngine/cvars.cpp:888-889`) and
`GetRadiationRadius` at `IShader.h:2072-2077`. A sanity clamp at `IShader.h:2167` rejects any
channel > 1000.0f.

The renderer then re-applies the bulb normalisation — `TiledLightVolumes.cpp:895-903`:

```cpp
// Adjust light intensity so that the intended brightness is reached 1 meter from the light's surface
// Solve I * 1 / (1 + d/lightsize)^2 = 1
float intensityMul = 1.0f + 1.0f / lightShadeInfo.attenuationParams.x;
intensityMul *= intensityMul;
lightShadeInfo.color.x *= intensityMul;   // .y, .z likewise
```

(guarded by `if (!ambientLight)` at `:893`). With the default bulb 0.1 m, `intensityMul = 121`;
the shader divides it back out in `GetPhysicalLightAttenuation`
(`Engine/Shaders/HWScripts/CryFX/shadeLib.cfi:193-207`). Accumulation at
`TiledShading.cfi:1030-1034`; the forward path names the quantity explicitly at
`TiledShading.cfi:267` `lightParams.illuminance = Fwd_TiledLightsShadeInfo[…].color.rgb;`.

There is **no 1/π in the diffuse BRDF** (`shadeLib.cfi:857-880`).

**Is there any candela / lumen / watt conversion for these lights? No.** Sweeps for `candela`,
`lumen`, `lux`, `nit`, `cd/m`, `kcd`, `photometric`, `Watt`, `radiance`, `irradiance` across
`Code/`, `Engine/` and `Editor/` return, in the lighting domain, only:

| Hit | file:line |
|---|---|
| `//! Scale factor between photometric and internal light units.` | `CryCommon/CryRenderer/IRenderer.h:777` |
| `ColorF m_Emittance;  //!< RGB: Color, Alpha: Intensity (kcd/m2 or kilonits).` | `CryCommon/CryRenderer/IShader.h:407` |
| `"Sun intensity (lux)"` / `"Intensity (lux)"` | `Cry3DEngine/EnvironmentPreset.cpp:258`, `:312` |
| `"Emissive Intensity (kcd/m2)"` | `Code/Sandbox/EditorQt/Material/MaterialDialog.cpp:449`; `Code/Sandbox/Plugins/MaterialEditorPlugin/MaterialProperties.cpp:322`, `:335` |
| `"Emissive (kcd/m2)"` (particles) | `Cry3DEngine/ParticleSystem/Features/FeatureAppearance.cpp:351` |
| `"Specifies how much luminance (kcd/m2) the fog emits."` | `CryDefaultEntities/Module/DefaultComponents/Effects/FogComponent.h:58` |
| `Average Luminance (cd/m2)` debug HUD | `XRenderD3D9/GraphicsPipeline/ToneMapping.cpp:264` |

Local lights are the one authored light type with **no photometric unit whatever**.

### D9b. The sun

**`e_SunIntensity` does not exist in 5.7.1** — grep across the tree returns nothing.
(`e_Sun`, `Cry3DEngine/cvars.cpp:563`, is a boolean.) Sun intensity is a Time-of-Day variable:

`Cry3DEngine/EnvironmentPreset.cpp:257-259`:

```cpp
AddVar("Sun", "", "Sun color", PARAM_SUN_COLOR, TYPE_COLOR, 255/255, 248/255, 248/255);   // :257
AddVar("Sun", "Sun intensity (lux)", "Sun intensity", PARAM_SUN_INTENSITY, TYPE_FLOAT,
       119000.0f, 0.0f, 550000.0f);                                                       // :258
AddVar("Sun", "", "Sun specular multiplier", PARAM_SUN_SPECULAR_MULTIPLIER, TYPE_FLOAT,
       1.0f, 0.0f, 4.0f);                                                                 // :259
```

(For `TYPE_FLOAT` the three trailing values are default/min/max; signature
`Cry3DEngine/EnvironmentPreset.h:124`, impl `EnvironmentPreset.cpp:556-560`.)
**Shipped defaults: 119 000 lux, colour (1.000, 0.9725, 0.9725), spec mult 1.0.**

lux → engine units, `Cry3DEngine/TimeOfDay.cpp:463-474`:

```cpp
Vec3 ConvertIlluminanceToLightColor(float illuminance, Vec3 colorRGB)
{
	illuminance /= RENDERER_LIGHT_UNIT_SCALE;
	ColorF color(colorRGB);
	color.adjust_luminance(illuminance);
	// Divide by PI as this is not done in the BRDF at the moment
	Vec3 finalColor = color.toVec3() / gf_PI;
	return finalColor;
}
```

(`adjust_luminance` uses `(0.212671, 0.715160, 0.072169)` — `CryCommon/CryMath/Cry_Color.h:1046`,
comment: *"Color and luminance are expected to be linear."*)

Applied at `Cry3DEngine/TimeOfDay.cpp:1175-1177`:

```cpp
const float sunIntensityLux(GetValue(PARAM_SUN_INTENSITY).x * sunMultiplier);
const Vec3 sunEmission(ConvertIlluminanceToLightColor(sunIntensityLux, sunColor));
p3DEngine->SetSunColor(sunEmission);
```

`sunMultiplier` is the dawn/dusk fade only (`TimeOfDay.cpp:1052`, `:1127-1162`), 1.0 at midday.
Storage `Cry3DEngine/3dEngine.cpp:1483-1490`; read back `:1758-1761`.

**Default sun in engine units: 119 000 / 10 000 / π = 3.788.**

Sun → render light → GPU: `Cry3DEngine/LightEntity.cpp:155-160` (`DLF_DIRECTIONAL | DLF_SUN`,
radius 1e8, `SetLightColor(GetSunColor())`); `Common/RenderView.cpp:583-603` (`GetSunLightColor`,
with the `m_fAdaptedSceneScaleLBuffer` multiply at `:591`/`:599`); injected as an ordinary tile
light at `TiledLightVolumes.cpp:742-746` with
`attenuationParams = Vec2(TiledShading_SunSourceDiameter, …)` where
`constexpr float TiledShading_SunSourceDiameter = 94.0f;` —
`XRenderD3D9/GraphicsPipeline/TiledLightVolumes.h:14`. In `TiledShading.cfi:952-956` the sun takes
`attenuation = 1.0` and then flows through the identical `lightColor.rgb` multiply as point
lights. (Note the sun still receives `intensityMul = (1 + 1/94)^2 ≈ 1.021` from
`TiledLightVolumes.cpp:895-903`.)

> **π asymmetry.** The sun and skybox are divided by π (`TimeOfDay.cpp:471`); local lights are
> not, yet both feed the same shading term. Three sites manually undo it —
> `XRenderD3D9/D3DHWShader.cpp:1307-1310` and `:1332-1335`, and
> `XRenderD3D9/GraphicsPipeline/VolumetricFog.cpp:2071-2075` — all with the comment
> `// reconstruct vanilla sun color because it's divided by pi in ConvertIlluminanceToLightColor().`
> Gated by `r_VolumetricFogSunLightCorrection`, default **1** (`Common/RendererCVars.cpp:3265-3269`).
> A sun authored at *X* lux and a point light authored to deliver *X* lux at 1 m therefore differ
> by π — **1.65 stops**.

Legacy migration for pre-CE-3.8.2 TOD files: `Cry3DEngine/TimeOfDay.cpp:348-378`,
`sunIntensity = sunMult * sunColorLum * hdrMult * 10000.0f * gf_PI` with
`HDRDynamicMultiplier = 2.0f` (`CryCommon/Cry3DEngine/I3DEngine.h:43`). The only .tod shipped in
this tree (`Editor/asset_thumbnail.tod`) is in that legacy format.

### D9c. Sky — two independent, non-interoperable systems

**Skybox (photometric).** `Cry3DEngine/EnvironmentPreset.cpp:309-314`, notably
`:312 AddVar("Skybox", "Intensity (lux)", …, PARAM_SKYBOX_INTENSITY, TYPE_FLOAT, 19800.0f, 0.0f, 20000.0f);`
Applied at `Cry3DEngine/TimeOfDay.cpp:1187-1189` through the same
`ConvertIlluminanceToLightColor`. Then:

```cpp
// Translate to kilo-scale
m_SkyInfo.m_vSkyBoxEmittance *= (RENDERER_LIGHT_UNIT_SCALE / 1000.0f);   // Renderer.cpp:4006-4007  (×10)
...
m_SkyInfo.m_vSkyBoxEmittance += pShaderResources->GetFinalEmittance().toVec3();  // Renderer.cpp:4032
```

Uploaded at `XRenderD3D9/GraphicsPipeline/Sky.cpp:150-152`, consumed by
`Engine/Shaders/HWScripts/CryFX/Stars.cfx:234-239`. Net: `skyBoxExposure = lux / (1000·π)`;
default 19 800 lux → **6.303**.

> **Scale collision at `Common/Renderer.cpp:4032`.** The TOD term has just been scaled *up* ×10
> into "kilo-scale", while `GetFinalEmittance()` (`Common/Shaders/ShaderResources.h:104-108`)
> scales *down* ×0.1 into internal units. The two addends differ by **100×**. No comment
> reconciles this. Reported as observed, not as confirmed intent.

`m_fSkyBoxMultiplier` / `E3DPARAM_SKYBOX_MULTIPLIER` is dead: set at
`Cry3DEngine/TimeOfDay.cpp:1338-1340`, defaulted under the "Obsolete" group at
`Cry3DEngine/EnvironmentPreset.cpp:424`, uploaded as `SkyDome_SkyBoxParams.z`
(`Sky.cpp:146-148`), and **never read by any shader** (only struct copies in `SkyCommon.cfi`).
`SkyHDR.cfx:67-71` is a bare texture passthrough (`SkyHDR.cfx:8`
`// TODO: remove after old graphics pipeline is removed.`).

**Procedural (Nishita) sky — not photometric.** `Cry3DEngine/EnvironmentPreset.cpp:316-321`:
`PARAM_SKYLIGHT_SUN_INTENSITY` (TYPE_COLOR, 1,1,1) and
`PARAM_SKYLIGHT_SUN_INTENSITY_MULTIPLIER` (default **50.0**, 0…1000). Passed through at
`Cry3DEngine/TimeOfDay.cpp:1234-1239` → `Cry3DEngine/3dEngine.cpp:1685-1696` (pure store). The
code-side defaults differ (`Cry3DEngine/SkyLightManager.h:19-23`,
`Cry3DEngine/SkyLightNishita.cpp:110`, `:118`), and the editor's Mie/Rayleigh values are rescaled
by 1e-4 at `Cry3DEngine/SkyLightManager.cpp:133-134` with the comment
*"scale mie and rayleigh scattering for more convenient editing"*. Geometry units are documented
(`SkyLightNishita.cpp:15-20`, km / km⁻¹) but **`m_sunIntensity` has no documented physical unit**
and `RENDERER_LIGHT_UNIT_SCALE` appears in none of the SkyLight files. **This path is on an
arbitrary scale and cannot be reconciled with the photometric one from source.**

`e_SkyType` (`Cry3DEngine/cvars.cpp:859-860`, default 1) only picks the sky *material* spec
(`CryCommon/Cry3DEngine/I3DEngine.h:1038-1044`, `TimeOfDay.cpp:1199-1207`); it has no intensity
role. `e_SkyBox` (`cvars.cpp:104-105`, default 1) is on/off.

**Night sky.** Colours `Cry3DEngine/EnvironmentPreset.cpp:324-325`
(horizon (222,148,47)/255, zenith (17,38,78)/255); multipliers `:335-336`
(horizon **0.0001**, zenith **0.00002**, both range 0…0.1) and `:337` (moon **0.01**). Applied at
`Cry3DEngine/TimeOfDay.cpp:1060-1064` (each × `m_fHDRMultiplier`) and `:1241-1247`. These raw
multipliers *are* the night level, in engine units directly.

**Ambient.** There is **no TOD ambient parameter** in 5.7. `E3DPARAM_SKY_COLOR` (the outdoor
clip-volume ambient) is settable only from Lua —
`CryScriptSystem/ScriptBindings/ScriptBind_System.cpp:1624` — and defaults to black:
`Cry3DEngine/ObjMan.cpp:793` `m_vSkyColor.Set(0, 0, 0);`. Consumed at `ClipVolumes.cpp:272`.
**Default-scene ambient therefore comes entirely from environment probes**
(`TiledLightVolumes.cpp:832-880`).

### D9d. Emissive materials — the kcd/m² chain, traced

**UI.** `Code/Sandbox/EditorQt/Material/MaterialDialog.cpp:449-451`
(`AddVariable(tableLighting, emissiveIntensity, "Emissive Intensity (kcd/m2)"); …
emissiveIntensity->SetLimits(0, 200, 1, true, false);`), stored at `:733`
`sr.m_LMaterial.m_Emittance = ColorF(emissiveCol, emissiveIntensity);`.
New editor: `Code/Sandbox/Plugins/MaterialEditorPlugin/MaterialProperties.cpp:318-323` — note the
colour is sRGB-decoded (`col.srgb2rgb();`) but the **intensity is not**; slider 0…200 kcd/m²,
numerically unbounded above.

**Storage.** `CryCommon/CryRenderer/IShader.h:407`
`ColorF m_Emittance;  //!< RGB: Color, Alpha: Intensity (kcd/m2 or kilonits).`
Default `IShader.h:391` `m_Emittance(1, 1, 1, 0),` — intensity 0 = off; gate at `IShader.h:1366`.
.mtl round-trip `Cry3DEngine/MaterialHelpers.cpp:646-648`, `:672`; legacy `GlowAmount` migration
`MaterialHelpers.cpp:817-818` with
`const float legacyIntensityScale = 10.0f;  // Legacy scale factor 10000 divided by 1000 for kilonits`.

**To the constant buffer, unconverted.** `Common/Shaders/ShaderResources.cpp:264`
`pDst[REG_PM_EMISSIVE_COL] = lm.m_Emittance;` with
`#define REG_PM_EMISSIVE_COL (2 + EFTT_MAX * 2)` (`Common/Shaders/Shader.h:48`); uploaded at
`ShaderResources.cpp:785`, bound `:814` at `eConstantBufferShaderSlot_PerMaterial`. Declared in
HLSL at `Engine/Shaders/HWScripts/CryFX/FXConstantDefs.cfi:44` (`MatEmissiveColor`, register
`c30` per `:20`).

**The conversion constant — duplicated, CPU and GPU.**

CPU, `Code/CryEngine/RenderDll/Common/Shaders/ShaderResources.h:104-108`:

```cpp
virtual ColorF GetFinalEmittance() final
{
	const float kKiloScale = 1000.0f;
	return GetColorValue(EFTT_EMITTANCE) * GetStrengthValue(EFTT_EMITTANCE) * (kKiloScale / RENDERER_LIGHT_UNIT_SCALE);
}
```

GPU, `Engine/Shaders/HWScripts/CryFX/Illum.cfx:653` (identical literal at
`MultiLayeredMaterials.cfx:1117`):

```hlsl
half3 emittance = MatEmissiveColor.xyz * MatEmissiveColor.w * (1000.0 / 10000.0);
```

**The factor is 1000/10000 = 0.1**, i.e. `engine_value = kcd/m² × 0.1 = (cd/m²) / RENDERER_LIGHT_UNIT_SCALE`.
**No /π.** Critically, `GetFinalEmittance()` is never used for regular geometry — its only
callers are `Common/Renderer.cpp:4032` (skybox), `Common/RendElements/CREParticle.cpp:677`
(particles), `XRenderD3D9/GraphicsPipeline/PostEffects.cpp:1972` and
`Common/PostProcess/PostProcessHud3D.cpp:691` (HUD3D glow), and
`XRenderD3D9/D3D_SVO/VoxelSegment.cpp:1767` (SVOGI). For meshes the constant is a **magic literal
in HLSL**; if `RENDERER_LIGHT_UNIT_SCALE` ever changed, the shaders would silently desync.

Map / gamma: `Illum.cfx:87-96` (`EmittanceMapGamma`, UI 1.0…2.0, default 1.0) and
`Illum.cfx:599-611` (`GetEmittanceMask`, which reshapes with
`pow(max(GetLuminance(...), 1e-6), EmittanceMapGamma - 1)` and multiplies by alpha). Default
texture is white (`Common/Textures/TextureHelpers.cpp:42`).

Output: `Illum.cfx:653-665` — if `bEmissive && MatDifColor.w == 1` the shader **returns
`emittance` alone**; otherwise `Illum.cfx:695` `OUT.Color.rgb = diffuseAcc + specularAcc + emittance;`.
**Emissive is not in the G-buffer at all** — `CommonZPass.cfi`, `shadeLib.cfi` and
`DeferredShading.cfx` contain no emittance references. Emissive objects are re-queued into the
forward-opaque list (`Common/RenderView.cpp:1618`, `:1652-1654`) and drawn additively:
`XRenderD3D9/GraphicsPipeline/SceneForward.cpp:544-551`
(`GS_BLSRC_ONE | GS_BLDST_ONE | GS_NOCOLMASK_A`).

There is no symbol `m_fEmissiveIntensity` anywhere in the tree; intensity lives only as
`m_Emittance.a`.

### D9e. Fog / volumetric

**Fog volume emission** is the only photometric fog quantity:
`CryDefaultEntities/Module/DefaultComponents/Effects/FogComponent.h:57-58` (label
`"Specifies how much luminance (kcd/m2) the fog emits."`, `Range<0,100>`, default 0), converted at
`:148-153` with the same `kiloScale / RENDERER_LIGHT_UNIT_SCALE` idiom. Same idiom in
`CryCommon/CryEntitySystem/Examples/LoadFogVolume.cpp:15-26`,
`CryEntitySystem/ScriptBind_Entity.cpp:7723-7727`, `Cry3DEngine/ParticleEffect.cpp:561-562`,
`Cry3DEngine/ParticleSystem/Features/FeatureAppearance.cpp:302-303` and `:331` (UI label
`"Emissive (kcd/m2)"` at `:351`). Reaches the GPU unscaled at `VolumetricFog.cpp:1758` →
`Engine/Shaders/HWScripts/CryFX/VolumeLighting.cfi:898`.

**Fog colour / albedo are not in light units.** `Cry3DEngine/EnvironmentPreset.cpp:261-262`,
`:265-266`, `:271-272` — colours default (0,0,0) with multipliers default **0.0** (range 0…16), so
**legacy fog is fully off by default**. `XRenderD3D9/GraphicsPipeline/Fog.cpp` contains no
`RENDERER_LIGHT_UNIT_SCALE` and no `kiloScale`. VolFog2 albedo defaults are at
`EnvironmentPreset.cpp:288-307`, repacked without conversion at `TimeOfDay.cpp:1383-1398`; the
albedo multiplies the *sun colour* (`XRenderD3D9/D3DHWShader.cpp:1301-1310`), it is not itself a
light unit.

Density scaling is avowedly empirical: `D3DHWShader.cpp:1384`
`globalDensity *= 0.01f;   // multiply by 1/100 to scale value editor value back to a reasonable range`;
`VolumetricFog.cpp:1724` `* 0.1f// scale density to volumetric fog.`; `:1735` `* 0.015625f`.
Legacy per-volume HDR knob still live at `Cry3DEngine/FogVolumeRenderNode.cpp:325`.

### D9f. Is there one consistent engine luminance unit?

**Nominally yes: `1.0 engine unit = 10 000 cd/m² (luminance) or 10 000 lux (illuminance)`.**

* `CryCommon/CryRenderer/IRenderer.h:777-778`
  `//! Scale factor between photometric and internal light units.` /
  `const float RENDERER_LIGHT_UNIT_SCALE = 10000.0f;`
* `XRenderD3D9/GraphicsPipeline/ToneMapping.cpp:264-267` prints
  `"Average Luminance (cd/m2)"` as `fLuminance * RENDERER_LIGHT_UNIT_SCALE` and
  `"Estimated Illuminance (lux)"` likewise.
* `CryCommon/CryRenderer/IShader.h:407` `(kcd/m2 or kilonits)`.
* The tone-mapper is a genuine ISO-100 photographic model — `HDRPostProcess.cfx:801-816`
  (§C5), with the comments *"Compute EV with ISO 100 and standard camera settings"* (`:803`) and
  *"Compute maximum luminance based on Saturation Based Film Sensitivity (ISO 100, lens factor
  q=0.65)"* (`:812`).

**Six things break the single-unit story in practice:**

1. Point / projector / area lights carry **no unit at all** (§D9a).
2. The sun and skybox are divided by π; local lights are not (`TimeOfDay.cpp:471`), and three
   sites manually undo it.
3. The Nishita procedural sky is on an **entirely separate arbitrary scale** (§D9c).
4. Skybox emittance and material emittance are summed at scales **100× apart**
   (`Common/Renderer.cpp:4032`).
5. The kcd→engine factor is duplicated as a **literal `(1000.0 / 10000.0)` in HLSL**
   (`Illum.cfx:653`, `MultiLayeredMaterials.cfx:1117`) rather than shared with
   `LIGHT_UNIT_SCALE` (which already exists at `HDRPostProcess.cfx:799` but is not shared).
6. Fog density scaling (`×0.01`, `×0.1`, `×0.015625`) is explicitly "reasonable range" tuning,
   not unit conversion.

### D10. Dynamic range of shipped defaults

All values in engine units (× 10 000 for cd/m² or lux).

| Source | Authored default | Engine units | Photometric |
|---|---|---|---|
| **Sun** | 119 000 lux, colour (1, .9725, .9725) — `EnvironmentPreset.cpp:258`, `:257` | 119000/10000/π = **3.788** | 119 000 lux |
| Sun max slider | 550 000 lux — `EnvironmentPreset.cpp:258` | 17.51 | |
| **Skybox** | 19 800 lux — `EnvironmentPreset.cpp:312` | 0.630, ×10 at `Renderer.cpp:4007` → **6.303** as the texture multiplier | 19 800 lux |
| **Point light (default)** | colour (1,1,1) × diffMult 1.0, bulb 0.1 m — `ILightComponent.h:74-76`, `:58` | **1.0** at 1 m from the bulb surface (`TiledLightVolumes.cpp:895-903` ×121; `shadeLib.cfi:199-204` ÷121) | 10 000 lux @ 1 m |
| Point light max slider | 10 000 — `ILightComponent.h:75` | 10 000 | 10⁸ lux |
| **Ambient (global)** | `m_vSkyColor(0,0,0)` — `Cry3DEngine/ObjMan.cpp:793` | **0.0** (probes only) | — |
| **Emissive material** | intensity 0, slider 0…200 kcd/m² — `IShader.h:391`, `MaterialDialog.cpp:451` | 0 … **20.0** (×0.1) | 0 … 200 000 cd/m² |
| **Fog emission** | 0, `Range<0,100>` kcd/m² — `FogComponent.h:58` | 0 … 10.0 | 0 … 100 000 cd/m² |
| **Legacy fog colour** | colour 0, multiplier 0 — `EnvironmentPreset.cpp:261-262` | **0.0 (off)** | — |
| **Night sky horizon** | (222,148,47)/255 × 0.0001 — `EnvironmentPreset.cpp:324`, `:335` | ≈ **6.1e-5** | ≈ 0.61 cd/m² |
| **Night sky zenith** | (17,38,78)/255 × 0.00002 — `EnvironmentPreset.cpp:325`, `:336` | ≈ **2.9e-6** | ≈ 0.029 cd/m² |
| **Light cutoff** | `ILLUMINANCE_THRESHOLD 0.004f` — `IShader.h:2063`, `Cry3DEngine/cvars.cpp:888` | 0.004 | 40 lux |

Implied ranges:

* Sun ÷ default point light = 3.788 → **1.92 stops** (in engine units). Compared
  *photometrically* (119 000 lux vs 10 000 lux @ 1 m) it is **3.57 stops** — the 1.65-stop gap is
  exactly the π.
* Sun ÷ night-sky zenith ≈ 1.3 × 10⁶ → **≈ 20.3 stops** of authored day↔night range.
* Sun ÷ light cutoff ≈ 947 → **≈ 9.9 stops** before a light is culled.
* Emissive headroom above the sun: 20.0 / 3.788 → **+2.4 stops**.

Sanity against the exposure window (EV 4.5…17.0, §C5): the default sun scene sits at
`log2(119000 · 100 / 330) ≈ 15.1 EV`, comfortably inside; a point-light-only interior at
10 000 lux sits at ≈ 11.6 EV.

---

## E. Capture and output

### E11. The frame-capture path

**Cvars** — all registered in CrySystem, `Code/CryEngine/CrySystem/SystemInit.cpp:5072-5077`:
`capture_frames` (`:5072`), `capture_folder` (`:5073`, default `"CaptureOutput"`),
`capture_file_format` (`:5074`, default `"jpg"`), `capture_frame_once` (`:5075`),
`capture_file_name` (`:5076`), `capture_file_prefix` (`:5077`).

There is **no `capture_buffer` cvar**. CryMovie's capture-key buffer enum has one member —
`CryCommon/CryMovie/AnimKey.h:687` `eCaptureBuffer_Color,`. Renderer-side cached pointers at
`Common/RendererCVars.h:692-697`, cached by `CacheCaptureCVars`
(`Common/RendererCVars.cpp:3397`). Track View drives the cvars from
`Code/CryEngine/CryMovie/Movie.cpp:1440-1461`.

**Writer — one function, three formats, all 8-bit.** `CD3D9Renderer::RT_StoreTextureToFile` —
`XRenderD3D9/DriverD3D.cpp:1185`:

* `:1199` `byte* pDest = new byte[w * h * 3]; // 3 eight bit channels`
* `:1206` `::WriteTGA(pDest, w, h, szFilePath, 3*8, 3*8)`
* `:1209` `::WriteJPG(pDest, w, h, szFilePath, 3*8, 90)`
* `:1212` `::WritePNG(pDest, w, h, szFilePath)`

The format enum `SCaptureFormatInfo::ECaptureFileFormat`
(`CryCommon/CryMovie/AnimKey.h:656-659`, extensions `:666-670`) offers only `tga` / `jpg` / `png`.
Low-level writers: `Common/Textures/Image/TgaImage.cpp:113`,
`Common/Textures/Image/JpgImage.cpp:411`, `Common/Textures/Image/PngImage.cpp:30`,
`Common/Textures/Image/DDSImage.cpp:617` (`WriteDDS`, reachable only via
`Common/Renderer.cpp:1240`, which forces an 8-bit source at `:1262`), and
`Common/Textures/Image/TifImage.cpp:9` (`WriteTIF`).

**There is no BMP, Radiance `.hdr`, or OpenEXR writer anywhere.** `OpenEXR`, `tinyexr`,
`stbi_write*` and `.exr` return zero hits across `Code/CryEngine`, `Code/Sandbox`,
`Code/CryPlugins` and `Engine/Shaders`. The `"hdr"` hits in the renderer (e.g.
`Common/Renderer.cpp:1401`) are *input* texture-extension checks.

**Which buffer:** the presented swap-chain back buffer — **after** tone-map, **after** the sRGB
encode, **after** PostAA, **after** UI/HUD/aux geometry.

* `CD3D9Renderer::CaptureFrameBuffer()` — `DriverD3D.cpp:1224`; source at `:1267`
  `RT_StoreTextureToFile(path, GetActiveDisplayContext()->GetPresentedBackBuffer())`.
* `CD3D9Renderer::RT_ScreenShot()` — `DriverD3D.cpp:3694`; source `:3704`, written `:3810`.
* `m_pBackBufferPresented` is assigned in `PrePresent()` — `Common/RenderDisplayContext.cpp:613`,
  called from `DriverD3D.cpp:3345` / `:3430`.
* Capture is deliberately one frame late — `DriverD3D.cpp:3336-3338`
  `// Capture previously presented back-buffer to not cause syncing CPU with GPU…`.

**The readback itself forces 8 bits**, so repointing the source at a float texture would not help:
`CD3D9Renderer::RT_ReadTexture` — `DriverD3D.cpp:3860`, with `:3867`
`ETEX_Format dstTexFormat = dstFormat == EReadTextureFormat::BGR8 ? eTF_B8G8R8A8 : eTF_R8G8B8A8;`
and a stretch-blit into that temp at `:3869-3874`.

**The one float path that exists** is environment-probe cubemap generation, not frame capture:

* `CTexture::RenderEnvironmentCMHDR` — `XRenderD3D9/D3DTexture.cpp:800`; render target
  `eTF_R16G16B16A16F` at `:810`; half-float readback at `:906-908`.
* **Tone-mapping is bypassed:** `D3DTexture.cpp:850` sets `SHDF_CUBEMAPGEN`, and
  `StandardGraphicsPipeline.cpp:467` `if (!(m_renderingFlags & SHDF_CUBEMAPGEN))` guards the whole
  HDR-post + PostAA block. So this is genuinely linear scene light.
* Written as **float TIFF**:
  `Code/CryPlugins/CryDefaultEntities/Module/DefaultComponents/Lights/EnvironmentProbeComponent.h:229`
  `WriteTIFToDisk(..., 2, 4, true, "HDRCubemap_highQ", outputPath)` → `Common/Renderer.cpp:1457`,
  `:1462` → `Common/Textures/Image/TifImage.cpp:33`
  `TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_IEEEFP);`.

`r_GetScreenShot`'s help text mentions *"together with .HDR if enabled"*
(`Common/RendererCVars.cpp:2877`) but **nothing branches on the value** —
`DriverD3D.cpp:3472-3476` simply calls `ScreenShot()` and resets it. That companion file does not
exist in 5.7.1.

Variant paths:

* **Stereo**: `DriverD3D.cpp:3806` → `CD3DStereoRenderer::TakeScreenshot`
  (`XRenderD3D9/D3DStereo.cpp:979`), which uses `GetCurrentBackBuffer()` (`:993-994`) rather than
  the presented one, and the same 8-bit writer (`:997-998`). (`DriverD3D.cpp:3730` still carries
  the stale comment `// CaptureFrameBufferToFile must be fixed for 64-bit stereo screenshots`;
  that function no longer exists.)
* **High-res panorama / terrain map** (`e_ScreenShot*`, Windows only):
  `Cry3DEngine/3DEngineRender.cpp:568`; 8-bit RGB buffer `:516`; source
  `ReadFrameBuffer(..., false, dstFormat)` (`:3479`; `false` = *current*, not presented, back
  buffer — see `DriverD3D.cpp:3849`); writers `3DEngineRender.cpp:165` (`WriteDDS` as **BC3**),
  `:167` (TGA 24-bit), `:169` (JPG).
* **Omni / 360 in-pipeline** (`COmniCameraStage`) writes no file; the cube array inherits the
  colour target's format — `XRenderD3D9/GraphicsPipeline/OmniCamera.cpp:24`.
* **`ICaptureFrameListener` fast path**: interface `CryCommon/CryRenderer/IRenderer.h:82`,
  `CaptureFrameBufferFast(unsigned char* pDstRGB8, …)` declared `IRenderer.h:1504`, implemented
  `DriverD3D.cpp:3962` (source `GetPresentedBackBuffer()` `:3971`, BGRA→RGB8 `:4029-4031`).
  Only in-tree consumer: Statoscope (`CrySystem/Statoscope.h:652`).

### E12. Existing OCIO / ACES / Rec.2020 / wide-gamut code

A case-insensitive sweep of `Code/CryEngine`, `Code/Sandbox`, `Code/CryPlugins`,
`Code/CryExtensions`, `Code/CryManaged`, `Editor/` and `Engine/Shaders/`:

| Term | Result |
|---|---|
| `OCIO`, `AP0`, `AP1`, `HDR10`, `scRGB`, `Dolby`, `D65`, `gamut`, `nits`, `PaperWhite`, `ST.2084`, `HLG`, `r_ColorSpace` | **zero hits** |
| `ACES` | **one hit, name only** — `Engine/Shaders/HWScripts/CryFX/MobileComposition.cfx:196` `// Tonemap (ACES Filmic Curve, fitted by K. Narkowicz)`, followed at `:197` by the 5-constant fit `saturate((col*(2.51*col+0.03)) / (col*(2.43*col+0.59)+0.14))`. **Mobile pipeline only, and not an ACES transform** — no RRT/ODT, no AP0/AP1, no primaries change. |
| `BT.2020` / `Rec2020` | cvar help text only, inside the `#if 0` block — `Common/RendererCVars.cpp:1184-1187` |
| `BT.709` | `Common/RendererCVars.cpp:1168`, `:1177` (also `#if 0`); plus the comment at `CryCommon/CryMath/Cry_Color.h:1028` |
| `2084` / `PQ` | all matches are `priority_queue`, `ControllerPQLog` (`CryAnimation/ControllerPQLog.cpp:52`), `CPolymorphicQueue`. No PQ transfer function. |
| `MaxLuminance` | only the auto-exposure comment `XRenderD3D9/DriverD3D.h:694` |
| HDR metadata | two TODOs acknowledging the gap — `DriverD3D.cpp:1323` `// TODO: add HDR meta-data coding to upscaling`, `:1340` `// TODO: add HDR meta-data coding to back-buffer copy` |
| `ColorSpace` | DX12 shim passthrough (§A2); `Vulkan/API/VKSwapChain.cpp:146`; disabled `#define TERRAIN_USE_CIE_COLORSPACE 0` at `CryCommon/CryCore/Project/ProjectDefines.h:45`; the Substance importer's sRGB/Linear tag at `Code/Sandbox/Plugins/EditorSubstance/EditorSubstanceManager.h:55-58`; and the comments naming the LDR targets at `GraphicsPipeline/Common/GraphicsPipeline.h:92-93` `// display-colorspace target` |
| `chromatic` | optical chromatic aberration only (`Common/PostProcess/PostEffects.h:170` `fAxialChromatic`) — not colorimetry |

**Dead wide-gamut helpers** in `Engine/Shaders/HWScripts/CryFX/CommonMath.cfi`:
`LinearToREC2020` (`:208-214`), `REC2020ToLinear` (`:216-220`),
`Convert_REC709toREC2020` (`:222-229`), `LimitREC2020_10Bit` (`:237-241`),
`LimitREC2020_12Bit` (`:243-247`). **None is called anywhere.** Moreover
`Convert_REC709toREC2020` is *syntactically broken and would not compile if invoked* —
`CommonMath.cfi:224-228` is a comma-operator expression with a stray closing paren, a missing
`float3(` constructor and no matrix multiply. **It is the only primaries-conversion code in the
shader tree and it is non-functional.**

The live Rec.709 helpers are `LinearToREC709` / `REC709ToLinear` (`CommonMath.cfi:195-205`), used
only on the Durango branch of `PostAA.cfx:789-790`, `:801` (the `#else` uses
`SRGBToLinear`/`LinearToSRGB`), and `LimitREC709_8Bit` (`CommonMath.cfi:231-235`) at
`PostAA.cfx:1188-1190` behind `r_ColorRangeCompression` — a 16–235 legal-range squeeze, not a
gamut operation.

---

## F. Colour-space assumptions

### F13a. sRGB decode of textures — decided offline, executed in hardware

**The colour space is a property of the DDS, not of the shader slot.** The Resource Compiler
stamps it per texture preset — `Code/Tools/RC/rc.ini`:

```
79:  [Albedo]                 85:  colorspace=sRGB,auto
131: [Reflectance]            136: colorspace=sRGB,auto
160: [Normals]                166: colorspace=linear,linear
172: [NormalsWithSmoothness]  181: colorspace=linear,linear
217: [Displacement]           224: colorspace=linear,linear
230: [Terrain_Albedo]         235: colorspace=linear,linear   <-- terrain albedo is LINEAR
348: [ColorChart]             354: colorspace=linear,linear
377: [LensOptics]             383: colorspace=sRGB,auto
424: [Opacity]                429: colorspace=linear,linear
```

Parsed at `Code/Tools/RC/ResourceCompilerImage/ImageProperties.h:321`. The `auto` output space,
when it resolves to sRGB, stamps the image flag —
`Code/Tools/RC/ResourceCompilerImage/Converters/Gamma.cpp:444`
`get()->AddImageFlags(CImageExtensionHelper::EIF_SRGBRead);` (inverse at `:393`) — which selects
the DXGI `_SRGB` variant on write, `Code/Tools/RC/ResourceCompilerImage/PixelFormats.cpp:561-573`
(R8G8B8A8, BC1/BC2/BC3/BC7).

Runtime: flag → texture → SRV format:

* `CryCommon/Cry3DEngine/ImageExtensionHelper.h:196`
  `const static uint32 EIF_SRGBRead = 0x800; //!< … this texture requires SRGBRead (it's not stored in linear).`
* `Common/Textures/Image/DDSImage.cpp:510-511` → `m_Flags |= FIM_SRGB_READ;`
* `Common/Textures/Texture.cpp:507` `m_bIsSRGB = (td->m_nFlags & FIM_SRGB_READ) != 0;`
  (streaming path `Common/Textures/TextureStreaming.cpp:751`, hardware gate `:818`).
  Storage/accessors `Common/Textures/Texture.h:724`, `:996-997`.
* Device texture creation — `XRenderD3D9/DeviceManager/DeviceResources.cpp:321-333`:

```cpp
bIsSRGB &= (pLayout.m_pPixelFormat->Options & FMTSUPPORT_SRGB) && (pLayout.m_eFlags & (FT_USAGE_MSAA | FT_USAGE_RENDERTARGET | FT_USAGE_DEPTHSTENCIL)) == 0;
if (bIsSRGB || (pLayout.m_eFlags & FT_USAGE_ALLOWREADSRGB))
    nFormatSRGB = DeviceFormats::ConvertToSRGB(D3DFmt);
if (bIsSRGB)
    D3DFmt = nFormatSRGB;
// must use typeless format to allow runtime casting
if (pLayout.m_eFlags & FT_USAGE_ALLOWREADSRGB)
    D3DFmt = DeviceFormats::ConvertToTypeless(D3DFmt);
```

  Note **render targets can never be sRGB-typed** here; they only get an *additional*
  sRGB-readable view via `FT_USAGE_ALLOWREADSRGB`.
* Default SRV `DeviceResources.cpp:70`; actual D3D SRV desc
  `XRenderD3D9/DeviceManager/D3D11/DeviceResources_D3D11.inl:39-44` (same in
  `D3D12/DeviceResources_D3D12.inl:38-42`, `Vulkan/DeviceResources_Vulkan.inl:56-58`).
* Format tables: `XRenderD3D9/DeviceManager/DeviceFormats.cpp:884` `IsSRGBReadable()` — only
  `R8G8B8A8_UNORM`, `B8G8R8A8_UNORM`, `B8G8R8X8_UNORM`, `BC1/BC2/BC3/BC7_UNORM` (+ ETC2/ASTC on
  Vulkan); `:1542` `ConvertToSRGB()`; note the pass-through comment
  `// AntonK: we don't need sRGB space for fp formats, because there is enough precision` for
  `R16G16B16A16_FLOAT`.

**Shader-side slot declarations are vestigial.** `Engine/Shaders/HWScripts/CryFX/FXSamplerDefs.cfi:5-19`
declares `sRGBLookup = true` on diffuse (`:6`), detail (`:11`) and subsurface (`:15`) and leaves
normals/specular/smoothness/height/decal/opacity/translucency/emittance linear. The annotation is
parsed at `Common/Shaders/ShaderFXParseBin.cpp:1950` and copied around
(`Common/Shaders/ShaderComponents.cpp:628`, `:646`, `:815`;
`XRenderD3D9/D3DHWShaderCompiling.cpp:4084`, `:4106`) — but the only binder that consumed it is
now a stub: `Common/PostProcess/PostProcessUtils.cpp:190-193`
(`void SPostEffectsUtils::SetTexture(…, bool bSRGBLookup, …) { ASSERT_LEGACY_PIPELINE; }`), and
`Common/CommonRender.h:369` marks the state field `// TODO: deprecate, use format`.
**The DDS's own `_SRGB` format is the only live mechanism.**

Render targets that request an sRGB-readable view: `$SceneNormalsMap`, `$SceneDiffuse`,
`$SceneSpecular` — `GraphicsPipeline/Common/GraphicsPipeline.cpp:141-143`
(`eTF_R8G8B8A8 … FT_USAGE_ALLOWREADSRGB`); plus Flash/Scaleform RTs at
`Common/Textures/Texture.cpp:3238`, `:3285`.

**Shader-side manual sRGB decode** exists only in post: `CommonMath.cfi:172-176` `SRGBToLinear()`,
`:178-194` `SRGBToLinearApproximation()` (two overloads, Chilliant cubic). Users:
`PostAA.cfx:330-353` (SMAA luma edge detection, on the already-encoded display target),
`PostAA.cfx:789-793` (`REC709ToLinear` on Durango / `SRGBToLinear` elsewhere, inside
`NeighborhoodBlendingSMAA`), `MobileComposition.cfx:200`
(`OUT.Color.xyz = sqrt(OUT.Color.xyz);  // LinearToSRGB(...)`). CPU-side:
`Common/Textures/Texture.cpp:3645-3653` calls `ColorF::srgb2rgb()`
(`CryCommon/CryMath/Cry_Color.h:303`). No live `pow(x, 2.2)` decode exists — the only hits are
commented out (`CommonSVO.cfi:1024`, `Total_Illumination.cfx:720`).

### F13b. Rec.709 luminance coefficients — every consumer

**The canonical helper**, `Engine/Shaders/HWScripts/CryFX/CommonMath.cfi:128-136`:

```hlsl
half3 GetLuminanceWeights() { return half3( 0.2126h, 0.7152h, 0.0722h ); }
half  GetLuminance( half3 color ) { return dot( color, GetLuminanceWeights() ); }
```

**Vector `(0.2126, 0.7152, 0.0722)` — Rec.709 Y, applied to linear values in nearly all call
sites.** Callers:

| file:line | pass / effect | operand space |
|---|---|---|
| `Common.cfi:464` | `EncodeGBuffer` reflectance-mono | linear |
| `CommonZPass.cfi:446` | ZPass G-buffer fill, mono reflectance | linear |
| `DeferredShading.cfx:299` | deferred decal specular | linear |
| `DeferredShading.cfx:1021` | energy conservation | linear |
| `DeferredShading.cfx:1140` | debug G-buffer view | linear |
| `ForwardShading.cfi:337` | forward energy conservation | linear |
| `TiledShading.cfi:111`, `:117`, `:1052` | sky-irradiance specular tint, SSDO ratio, energy conservation | linear |
| `Illum.cfx:604-605`, `MultiLayeredMaterials.cfx:1057-1058` | `EmittanceMapGamma` reshaping | linear |
| `Illum.cfx:654`, `MultiLayeredMaterials.cfx:1118` | `bEmissive = GetLuminance(emittance) > 0` | linear |
| `MultiLayeredMaterials.cfx:851` | thin-film conductor eta | linear |
| `Particles.cfi:982` | particle energy conservation | linear |
| `WaterVolume.cfx:1339` | energy conservation | linear |
| `shadeLib.cfi:884` | transmittance weight | linear |
| `Total_Illumination.cfx:1600`, `:1620` | SVOGI reflectance gating | linear |
| `VolumeLighting.cfi:2200`, `:2223`, `:2444`, `:2453` | volumetric-fog temporal reprojection clamp | linear |
| `Clouds.cfx:2804-2805`, `:2815` | cloud TAA reduced-range tonemap `c/(1+L)` and inverse | linear |
| **`PostEffects.cfx:305-363`** | `DownsampleStable` firefly suppression and its inverse | **linear HDR** |
| **`HDRPostProcess.cfx:743`, `:746`, `:750`** | `HDRSampleLumInitial` — **auto-exposure metering** | **linear HDR** |
| **`HDRPostProcess.cfx:833`** | `FilmMapping` HDR saturation pivot | **linear HDR, pre-tonemap** |
| **`DepthOfField.cfx:435`, `:756`** | bokeh highlight excess extraction, hue-preserving rescale | **linear HDR** |
| **`DepthOfField.cfx:1105-1109`** | `CompositeDof` sprite hand-over | **linear HDR** |
| `PostEffectsGame.cfx:1035` | `ApplyPhotoFilter` in the chart pass | **chart / display-encoded** |
| `PostAA.cfx:329` | `LumaEdgeDetectionSMAA_PS` weights → `SRGBToLinearApproximation` | sRGB-encoded, linearised |

**Non-709 vectors:**

| file:line | vector | purpose |
|---|---|---|
| `CommonMath.cfi:144-146` | `(0.299, 0.587, 0.114)` + Cb/Cr rows | `EncodeColorYCC` — **Rec.601** Y'CbCr, applied to `sqrt(col)` |
| `CommonMath.cfi:158-160` | `1.402`, `(1,-0.3441,-0.7141)`, `1.772` | `DecodeColorYCC`, squares the result |
| `PostAA.cfx:1081` | `float3(0.299, 0.587, 0.114)` | focus-peaking edge detector (local mod), on final display-encoded colour |
| `Scaleform3.cfx:395-398` | `1.164 / 1.596 / -0.392 / -0.813 / 2.017` | `YUV2RGB`, BT.601 limited range, video glyphs |

`EncodeColorYCC`/`DecodeColorYCC` callers: `Common.cfi:434` (Reflectance→G-buffer C), `:442`
(Transmittance), `:461` (Albedo, checkerboarded), `:483`, `:490`; `MobileComposition.cfx:81`.
**This is the G-buffer albedo/reflectance packing — a Rec.601 YCC on sqrt-encoded linear values.**

*(False positives: the long `float3(...)` tables in `CommonSVO.cfi:1411-3080` are cone-trace
directions and `Reflection.cfi:193` is a quaternion constant.)*

**C++ side:**

| file:line | vector | caller |
|---|---|---|
| `CryCommon/CryMath/Cry_Color.h:52-55` | **`(0.30, 0.59, 0.11)`** — NTSC-ish, *not* 709 | `ColorF::Luminance()`; used by `Cry3DEngine/LightEntity.cpp:1362`, `:1999`, `:2035` (shadow sizing, light culling), `Cry3DEngine/SVO/SceneTree.cpp:2504`, `SVO/VoxelSegment.cpp:1767`, **`CryCommon/CryRenderer/IShader.h:2133`** (`fIntensity = m_Color.Luminance() * GetIntensityScale()` — the light-radius derivation), `XRenderD3D9/GraphicsPipeline/PostEffects.cpp:1972`, `Common/PostProcess/PostProcessHud3D.cpp:691`, `Cry3DEngine/ParticleSystem/ParticleAttributes.cpp:42-43` |
| `Cry_Color.h:1032` | `(0.2125, 0.7154, 0.0721)` | `adjust_saturation()` |
| `Cry_Color.h:1046` | `(0.212671, 0.715160, 0.072169)` | `adjust_luminance()` — used by `ConvertIlluminanceToLightColor` (§D9b) |
| `Cry3DEngine/TimeOfDay.cpp:373` | `(0.2126, 0.7152, 0.0722)` | legacy-preset sun-intensity upgrade |
| `Code/Tools/RC/ResourceCompilerImage/ImageProperties.h:764`/`:773`/`:777` | `(1/3,1/3,1/3)` default, `(0.3086,0.6094,0.0820)` "luminance", `(0.2126,0.7152,0.0722)` "ciexyz" | RC compression weights |
| `Code/Tools/RC/ResourceCompilerImage/Converters/ColorSpaces/RGBL.h:20` | `(0.30, 0.59, 0.11)` | RGBL conversion |
| `Common/PostProcess/PostProcessUtils.cpp:416` and `XRenderD3D9/PostProcessFilters.cpp:114` | `(0.3086, 0.6094, 0.0820)` | **the colour-grading saturation matrix**, both the ToD/user one and the per-chart one |

### F13c. Transfer functions, and where the display encode happens

Helpers, all in `Engine/Shaders/HWScripts/CryFX/CommonMath.cfi`:

```
:166 LinearToSRGB           :172 SRGBToLinear        :178/:186 SRGBToLinearApproximation
:196 LinearToREC709         :202 REC709ToLinear
:210 LinearToREC2020        :216 REC2020ToLinear     :222 Convert_REC709toREC2020 (BROKEN, unused)
:231 LimitREC709_8Bit       :237 LimitREC2020_10Bit  :243 LimitREC2020_12Bit
```

Note that `LinearToSRGB` / `SRGBToLinear` / `LinearToREC709` / `REC709ToLinear` / `LinearToREC2020`
/ `REC2020ToLinear` all begin with `col = saturate(col);` (`:168`, `:174`, `:180`, `:188`, `:197`,
`:203`, `:211`, `:217`) — none of them is usable on out-of-range scene values.

**The final encode to display happens in the tone-mapping pixel shader, not in hardware** —
`HDRPostProcess.cfx:843-844` inside `FilmMapping()`, reached via `HDRToneMapSample` (`:869`) ←
`HDRFinalScenePS` (`:960`) ← `technique HDRFinalPass` (`:1750`), dispatched from
`ToneMapping.cpp:94-96`. The swapchain deliberately stays non-sRGB
(`Common/SwapChain.cpp:40`, `:57` — the `_SRGB` is commented out), with the note
`// TODO: Activate once sRGB encoding is gone from the shader`.

Gamma ramp: `r_Gamma` (`Common/RendererCVars.cpp:2850-2854`, default 1.0), `r_Brightness`
(`:2855`, default 0.5), `r_Contrast` (`:2860`, default 0.5). Ramp built at
`XRenderD3D9/D3DSystem.cpp:477-529` and applied via `SetDeviceGammaRamp` at `:468`; note the
comment at `:459` that on a desktop window the ramp **affects all monitors**. There is no
`HDRGammaMultiplier` or `ApplyGamma` symbol in this tree.

C++ transfer helpers: `Common/Renderer.cpp:3017-3025` (file-static `GammaToLinear`/`LinearToGamma`
for the DXT helpers), `CryCommon/CryMath/Cry_Color.h:286-318` (`rgb2srgb`/`srgb2rgb`),
`Code/Tools/RC/ResourceCompilerImage/Converters/Gamma.cpp:104-115` (LUT-backed),
`Code/Sandbox/Plugins/MFCToolsPlugin/Util/MFCUtil.cpp:211`, `:225` (colour pickers).

### F13d. Colour matrices in shaders

| file:line | code | purpose |
|---|---|---|
| `CommonMath.cfi:138-149` / `:151-163` | `EncodeColorYCC` / `DecodeColorYCC` — Rec.601 on `sqrt(col)` | G-buffer albedo/reflectance/transmittance packing |
| `Common.cfi:434`, `:442`, `:461`, `:483`, `:490` | callers | `EncodeGBuffer` / `DecodeGBuffer` |
| `MultiLayeredMaterials.cfx:290-296` | `XYZtoRGB` — **CIE XYZ → RGB, equal-energy illuminant**: `(2.3706743,-0.5138850,0.0052982)` / `(-0.9000405,1.4253036,-0.0146949)` / `(-0.4706338,0.0885814,1.0093968)`; called `:615-616` | thin-film interference: spectral integral → XYZ → RGB. **The only working colour-matrix code in the tree.** |
| `PostEffectsGame.cfx:1060-1078` | `RGBtoCMYK` / `CMYKtoRGB` | `SelectiveColor()` (`:1082-1089`) in the chart bake |
| `PostEffectsGame.cfx:1000`, `:1049-1055` | `float4 mColorGradingMatrix[3]`, `AdjustColor()` | composed saturation × brightness × contrast × CMYK × hue matrix |
| `PostEffectsGame.cfx:1211-1213` | `ColorMatrixRow0/1/2` | declared, unused in that file |
| `PostEffects.cfx:20` | `float4x4 mColorMatrix;` | **declared, never referenced** |
| `Scaleform3.cfx:389-401` | `YUV2RGB` | video glyph techniques `:431`, `:440` |
| `HDRPostProcess.cfx:833-835` | saturation + colour balance | **linear HDR, before the film curve** |

**No RGB↔HSV code exists in the shader tree.**

The C++ matrix composition: `Common/PostProcess/PostProcessUtils.cpp:370-481`
`SPostEffectsUtils::GetColorMatrix()` — saturation (`:416`), brightness (`:435`), contrast
(`:444`), CMYK offset (`:456`), hue rotation about normalised (1,1,1) (`:465-472`), composed at
`:475`. `XRenderD3D9/PostProcessFilters.cpp:83-190` `CColorGrading::UpdateParams()` builds a
second matrix (`:112-152`) and multiplies in the ToD/user one at `:178-179`, packing three `Vec4`
rows at `:181-190`.

### F13e. Where a 709 → AP1 conversion would be safe, and where it would break

Placing the conversion at the post-chain entry (i.e. on `m_pTexHDRTarget` before any post pass)
leaves everything upstream untouched — the G-buffer YCC packing (`CommonMath.cfi:138-163`,
Rec.601 on sqrt values, already not a colorimetric luminance), the shading-time energy
conservation terms, and `ColorF::Luminance()` on the CPU. Those are safe.

It **breaks** every downstream Rec.709-Y consumer listed in §F13b that operates on linear HDR:

* `HDRPostProcess.cfx:743-753` — auto-exposure metering, which feeds `ComputeExposure`
  (`:801-816`). An EV shift is guaranteed unless the weights are swapped for AP1's
  (≈ 0.2722, 0.6741, 0.0537).
* `HDRPostProcess.cfx:833` — the HDR saturation pivot.
* `DepthOfField.cfx:435`, `:756`, `:1105-1109` — bokeh highlight thresholding decides *which*
  highlights become sprites.
* `PostEffects.cfx:305-363` — firefly suppression would clamp differently.
* `HDRPostProcess.cfx:168-181` — the streak threshold uses `max(r,g,b)`, which is
  primaries-dependent too.
* All of `Clouds.cfx:2804-2815`, `VolumeLighting.cfi:2200-2453` if they run after the conversion
  point (they run *before* it, so they are safe as long as the conversion is placed after the
  volumetric composite).

---

## G. Volumetric fog and SVOGI as HDR contributors

### G14. Volumetric fog

**Stage:** `CVolumetricFogStage` — `XRenderD3D9/GraphicsPipeline/VolumetricFog.cpp`. Executed from
`StandardGraphicsPipeline.cpp:416-417`, i.e. **before** the transparent passes and long before the
HDR post chain; the result is applied through the fog pass (`StandardGraphicsPipeline.cpp:419-420`).

**It is off by default:** `Cry3DEngine/cvars.cpp:100-101`
`REGISTER_CVAR(e_VolumetricFog, 0, VF_REQUIRE_APP_RESTART, "Activates volumetric fog");` — and the
switch requires an application restart. The legacy fog path is likewise inert at defaults
(colour 0, multiplier 0, §D9e), so **a stock scene has no fog contribution at all**.

**Volume formats** — `VolumetricFog.cpp:246-248` (declaration) and `:329-333` (resize):

| Volume | Line(s) | Format | Holds |
|---|---|---|---|
| `m_pVolFogBufDensityColor` | `:252`, `:442` | **`eTF_R11G11B10F`** | fog albedo × density — **no sign, 6/6/5 mantissa** |
| `m_pVolFogBufDensity` | `:256`, `:446` | `eTF_R16F` | density scalar |
| `m_pVolFogBufEmissive` | `:260`, `:450` | **`eTF_R11G11B10F`** | **the kcd/m² fog emission lands here** |
| `m_pInscatteringVolume` | `:453` | `GetHDRFormat(false,false)` = R16G16B16A16F | in-scattering |
| `m_pFogInscatteringVolume[0..1]` | `:458` | same | **temporal reprojection history** |
| `m_pFogDensityVolume[0..1]` | `:471` | `eTF_R16F` | history density (only when the inscattering format has no alpha, `:466`) |
| `CRendererResources::s_ptexVolumetricFog` | `:531` | `eTF_R16G16B16A16F` | the final applied volume |

So **two of the three injection volumes are R11G11B10F** — fog albedo and fog emission both lose
sign and precision before any lighting is done.

**A fixed-range encoding on in-scattering.** `Engine/Shaders/HWScripts/CryFX/VolumeLighting.cfi:19`:

```hlsl
#define VOLUMETRIC_FOG_RANGE_SHIFT_INSCATTER			(16.0f)
```

applied at `:114-117` `vfEncodeInscattering(rawVal) { return rawVal.xyz * 16.0f; }` (used at
`:2037` before the UAV write at `:2042`/`:2044`) and undone at `:119-122`
`vfDecodeInscattering` (used at `:2102`, `:2175`, `:2286`, `:2430-2431`). **This is a hard
assumption about the numeric range of engine light units** — a ×16 shift chosen to place fog
in-scattering in the useful part of the float range. A global pre-exposure or a unit rescale
invalidates it.

**Every intensity multiplier / clamp on the fog colour path:**

| # | file:line | What | Affects |
|---|---|---|---|
| 1 | `VolumetricFog.cpp:1043` | `const float itensityScale = rd->m_fAdaptedSceneScaleLBuffer;` — the pre-exposure hook (§C7), hard-wired 1.0 | **colour** (all fog lights) |
| 2 | `VolumetricFog.cpp:2070-2075` | `sunColor *= gf_PI;` under `r_VolumetricFogSunLightCorrection` (default **1**, `Common/RendererCVars.cpp:3265-3269`), comment `// reconstruct vanilla sun color because it's divided by pi in ConvertIlluminanceToLightColor().` | **colour** — the π asymmetry of §D9b, undone here |
| 3 | `VolumetricFog.cpp:1724` | `const float globalDensity = fvol.m_globalDensity * 0.1f;// scale density to volumetric fog.` | density (indirectly colour) |
| 4 | `VolumetricFog.cpp:1735` | `Vec3 cHeightFallOffDirScaledVec(fvol.m_heightFallOffDirScaled * 0.015625f);  // scale fall off ramp to volumetric fog.` | density |
| 5 | `VolumetricFog.cpp:1752-1753` | `const float normalizeFactor = (1.0f / (1.0f + 0.5f));` on noise scale | density |
| 6 | `VolumetricFog.cpp:1758` | `injectInfo.emission = fvol.m_emission;` — passed through unscaled (already converted on the CPU, §D9e) | **colour** |
| 7 | `VolumeLighting.cfi:661` | `float fogDensityAtWorldPos = saturate(fogDensityAtCamera * fogDensityDifference);// limit maximum fog density.` | density (mask) |
| 8 | `VolumeLighting.cfi:883` | `fogInt = saturate(densityNoise * fv.globalDensity.x * (fogInt - fv.densityOffset.x));` | density (mask) |
| 9 | `VolumeLighting.cfi:897-898` | `densityColor += fv.fogColor.xyz * fogInt; emissive += fv.emission.xyz * fogInt;` — the accumulation, **unclamped** but written into R11G11B10F at `:993` (`VolumetricFogEmissiveOutput[…] = emissive.rgb;`, UAV declared `:678`) | **colour** |
| 9b | `VolumeLighting.cfi:2034` | `inscatter += VolumetricFogEmissiveInput[DispatchThreadID.xyz].xyz;` (SRV `:1427`) — emission joins in-scattering **before** the ×16 encode at `:2037` | **colour** |
| 10 | `VolumeLighting.cfi:2112` | `float muE = max(0.000000001f, extinctionCoefficient * density.x);` | divisor guard |
| 11 | `VolumeLighting.cfi:2298`, `:2440` | `prev.xyz = isfinite(prev.xyz) ? prev.xyz : float3(0,0,0);` — NaN/Inf rejection in the temporal filter | colour |
| 12 | **`VolumeLighting.cfi:2444-2459`** | the temporal filter's **luminance-similarity history rejection** — see below | **colour, scale-dependent** |

Item 12 is the one that matters most for a rescale. `VolumeLighting.cfi:2444-2459`:

```hlsl
float pl = GetLuminance(prev.xyz);                                              // :2444
float cpl = clamp(pl, minl, maxl);                                              // :2445
const float ratio = 0.1f;// from 0.1 to 0.3f is good due to less ghosting.      // :2446
float diff = pl - cpl;                                                          // :2448
float w = diff > 0.0f ? -24.0f : 48.0f;                                         // :2449
float similarityFactor = saturate(exp2(w * diff));                              // :2450
float cl = GetLuminance(current.xyz);                                           // :2453
similarityFactor = min(similarityFactor, lerp(0.6f, 1.0f, saturate(exp2(-8.0f * abs(pl - cl))))); // :2454
blendFactor *= lerp(similarityFactor, 1.0f, ratio);                             // :2459
```

`minl` / `maxl` are the Rec.709 luminance bounds over the 5×5×5 voxel neighbourhood
(`VolumeLighting.cfi:2335-2391`, seeded with `vfEncodeInscattering(65504.0f)` at `:2335` — the
fp16 max), decoded back at `:2430-2431`. **The exponents `-24.0f`, `48.0f` and `-8.0f` operate on
an absolute luminance *difference*, not a ratio**, so they encode a fixed expectation about how
large a "large" fog luminance is in engine units. Multiplying all lights by a pre-exposure factor
changes how aggressively the fog temporal filter rejects history — brighter → total rejection
(flicker), darker → no rejection (ghosting). It also uses `GetLuminance` (Rec.709), so a
709→AP1 change shifts it too.

**Legacy (non-volumetric) fog.** Colour is not in light units at all (§D9e): TOD fog colour
defaults (0,0,0) with multiplier **0.0** (`Cry3DEngine/EnvironmentPreset.cpp:261-262`), so legacy
fog is off by default. Density scaling `XRenderD3D9/D3DHWShader.cpp:1144` and `:1385`
`globalDensity *= 0.01f;   // multiply by 1/100 to scale value editor value back to a reasonable range`;
the radial gradient uses magic `14.0f` / `1/21` at `D3DHWShader.cpp:1195-1197`. The fog stage
passes `Vec4(m_vSceneLuminanceInfo.x, m_fAdaptedSceneScale, 0, 0)` as `HDRParams2`
(`XRenderD3D9/GraphicsPipeline/Fog.cpp:236-239`) — **both hard-wired to 1.0** (§C7). In fact that
constant is entirely dead: `HDRParams2` occurs exactly once in the whole tree, at
`Fog.cpp:238`, and **no shader declares or reads it** (grep over `Engine/Shaders/` returns
nothing).

**The apply pass adds no colour clamp.** `HDRPostProcess.cfx:1562-1599` `FogPassPS`:
`localFogColor.a = saturate(localFogColor.a)` at `:1582` and `:1589`/`:1593` are **alpha only**;
the colour goes out through `HDROutput(OUT, localFogColor, 1)` at `:1596`, and `HDROutput` is a
pure passthrough — `Engine/Shaders/HWScripts/CryFX/ShadeLib.cfi:1353-1356` `{ OUT.Color = Color; }`.

The TOD **"Final density clamp"** (`Cry3DEngine/EnvironmentPreset.cpp:277` legacy, `:307`
volumetric, both default **1.0**, range 0…1) becomes `pFogParams.w = 1.0f - clamp_tpl(clampTransmittance, 0, 1)`
(`XRenderD3D9/D3DHWShader.cpp:1358`, `:1390`) → `params.clampTransmittance = vfHeightDensityParams.w`
(`VolumetricFog.cfi:390`) → `VolumetricFog.cfi:702-710`
`volumetricFog.xyz = volumetricFog.xyz * (1.0f - params.clampTransmittance);`. **At the default
1.0 it resolves to a no-op**; lower values scale the fog colour down and floor the transmittance.

**Units relative to lights and sun:** fog *emission* is on the photometric scale (kcd/m² ×0.1,
§D9e); fog *lights* inherit whatever the tiled light list carries, including the same missing-unit
problem as local lights (§D9a); the fog *sun* is explicitly π-corrected back to "vanilla"
(`VolumetricFog.cpp:2070-2075`) while the deferred sun is not — so **fog and deferred lighting do
not agree on the sun's magnitude by a factor of π**.

### G15. SVOGI / total illumination

**It is off by default and off the default render path.** `CSvoRenderer::IsActive()` —
`XRenderD3D9/D3D_SVO.cpp:1655-1658` `return CSvoRenderer::s_pInstance && CSvoRenderer::s_pInstance->e_svoTI_Apply;`.
`e_svoTI_Apply` defaults to **0** (`Cry3DEngine/SVO/SceneTreeCVars.inl:211`) and is driven from the
level's Total Illumination settings, whose `active` default is `false`
(`Cry3DEngine/TimeOfDayConstants.cpp:186`, applied at `Cry3DEngine/SVO/SceneTree.cpp:2281`).
`e_svoTI_Active` is likewise 0 (`SceneTreeCVars.inl:66`), as are `e_svoEnabled`
(`SceneTreeCVars.inl:34`). **There is no `e_GI` cvar in this tree.**

**Screen-space targets are all fp16.** `CSvoRenderer::CheckAllocateRT` allocates every RT as
`eTF_R16G16B16A16F` — diffuse/specular radiance `D3D_SVO.cpp:1069`, `:1076`; ALD (light direction)
`:1067`, `:1074`; `SVO_NID` `:1085`; air min/max `:1086-1087`; shadow `:1091-1093`; the sixteen
de-mosaic targets `:1097-1118`; and the final outputs `tsDiff.pRT_FIN_OUT_0/1` (`:1106-1107`) and
`tsSpec.pRT_FIN_OUT_0/1` (`:1120-1121`). **No R11G11B10F anywhere in `CSvoRenderer`.** The four
RSM maps are the exception: `SVO_SUN_RSM_COLOR` (`D3D_SVO.cpp:1935`), `SVO_SUN_RSM_NORML`
(`:1958`) and the projector pools (`:1943`, `:1966`) are **`eTF_R8G8B8A8`**.

**The voxel pools are 8-bit.** `Cry3DEngine/SVO/SceneTree.cpp:939`
`m_voxTexFormat = eTF_R8G8B8A8; // eTF_BC3` (also `:36`). Every brick pool — opacity, albedo,
direct light, bounces 2/3/4, normals, ALDI cache, RT-tris — is created with that format
(`Cry3DEngine/SVO/VoxelSegment.cpp:1076`, `:1086`, `:1094`, `:1102`, `:1110`, `:1118`, `:1127`,
`:1134`, `:1151`, `:1166`). The only float pool is the node/tree structure at
`VoxelSegment.cpp:1156` (`eTF_R32G32B32A32F`) — geometry bounds, not radiance. CPU-side bricks are
`ColorB` (`VoxelSegment.h:39`). In the default `e_svoTI_IntegrationMode = 0` only the opacity
subset exists at all (`VoxelSegment.cpp:3553`).

**Where radiance is quantised — four separate places:**

1. **CPU voxelisation → 8-bit, `[0,1]`.** `VoxelSegment.cpp:1877-1880`:
   ```cpp
   colOut.r = SATURATEB((int)(vColFin.r * 255.f));   // albedo
   colOut.g = SATURATEB((int)(vColFin.g * 255.f));
   colOut.b = SATURATEB((int)(vColFin.b * 255.f));
   colOut.a = SATURATEB((int)(emiFin * 255.f));      // emissive LUMINANCE
   ```
   The emissive term is collapsed to a **scalar** first — `VoxelSegment.cpp:1767`
   `EmiOutSubSub = +rMI.pMat->…->GetFinalEmittance().Luminance();` — so the SVO has **no coloured
   emitters**, and an emissive material above 1.0 in engine units (i.e. above 10 000 cd/m²,
   which is only 10 kcd/m² — well inside the 0…200 authoring slider of §D9d) **saturates to 255
   here** and survives only as `e_svoTI_EmissiveMultiplier` × 1.0.
2. **Disk/stream codec → 4 bits per channel with gamma 2.0.**
   `VoxelSegment.cpp:37` `#define SVO_PACK_TO_16_BIT     true`; save
   `VoxelSegment.cpp:3432-3438` (`powf(v/255, 1/2)`, then `>> 4` and nibble-packed); load
   `VoxelSegment.cpp:399-404` (`<< 4`, then `powf(v/255, 2)`). **16 distinct albedo levels survive
   a disk round-trip.**
3. **The GPU radiance codec — the hard ceiling.**
   `Engine/Shaders/HWScripts/CryFX/CommonSVO.cfi:142-152`:
   ```hlsl
   float4 EncodeHDR(float3 Color)
   {
       float fMax = max(1.f / 4.f, max(max(Color.r, Color.g), Color.b));
       return float4(Color.xyz / fMax, fMax / 4.f);
   }
   float3 DecodeHDR(float4 Color) { Color.rgb = Color.rgb * (Color.a * 4.f); return Color.rgb; }
   ```
   packed to 8-bit with `saturate` at `CommonSVO.cfi:294-297` (`FlOAT4_TO_UINT`) and unpacked at
   `:284`. Because `.a = fMax/4` is stored in a `[0,1]` 8-bit channel, **the maximum representable
   in-SVO radiance is exactly 4.0** and the minimum scale is 0.25. Anything brighter clips *and*
   shifts hue — the brightest channel is divided out first, so an over-4.0 pixel converges on its
   own normalised chromaticity. Writes: `Total_Illumination.cfx:2209-2212` (injection),
   `:2502-2505` (propagation); read back at `CommonSVO.cfi:896-900`.
4. **Screen-space output clamps.** `Total_Illumination.cfx:1234-1238`
   `clamp(lerp(…prev…, OUT.Diffuse, fBlendMin), -8, 8)` on all four cone-trace MRTs, and
   `Total_Illumination.cfx:2765` `OUT.Diffuse = clamp(lerp(valPrev, OUT.Diffuse, fBlend), 0, 8);`
   on the final upscale. So despite fp16 targets, **GI radiance reaching `ApplyGI` is limited to
   8.0** — about 2× the default sun (§D10).

**Light injection scaling.** Lights are collected with **no multiplier at all** —
`Cry3DEngine/SVO/SceneTree.cpp:2485-2487` `lightTI.vCol = rLight.m_Color.toVec4();` (dynamic) /
`m_BaseColor` (static), uploaded verbatim at `D3D_SVO.cpp:944` into `SVO_LightCol0/1`
(`:926-930`). The sun is an ordinary `DLF_SUN` entry (`SceneTree.cpp:2492-2494`) and additionally
feeds the RSM: `D3D_SVO.cpp:1844`
`Vec4 vData(gEnv->p3DEngine->GetSunColor(), e_svoTI_InjectionMultiplier);` → `SVO_RsmSunCol`,
consumed at `CommonSVO.cfi:1028` `vRGBD.xyz = vSunLight * SVO_RsmSunCol.xyz * SVO_RsmSunCol.w;`
and `Total_Illumination.cfx:2283`. **`GetSunColor()` is the π-divided TOD sun of §D9b, with no
correction here** — unlike volumetric fog (§G14), SVOGI does *not* undo the π.

Shader-side scaling chain in `ComputeDirectStaticLighting` (`Total_Illumination.cfx`):

```hlsl
vRGB.xyz *= SvoParamsInject.x;                          // :2143  e_svoTI_InjectionMultiplier
vRGB.xyz += pixel.w * SvoParamsMisc.x;                  // :2146  8-bit emissive × EmissiveMultiplier
vRGB.xyz += max(0, SvoParamsCommon.z * vSkyColorTop.z); // :2149  DiffuseBias — an ADDITIVE constant
pixel.xyz *= vRGB.xyz;                                  // :2204  × 8-bit voxel albedo
pixel = EncodeHDR(pixel);                               // :2209  → clipped at 4.0
```

Propagation (`ComputePropagateLighting`): saturation lerp `:2454`, albedo multiply `:2472`, then

```hlsl
vCollectedLight.xyz = pow(vCollectedLight.xyz, SvoParamsInject.y); // :2474
```

where `SvoParamsInject.y = 1.f / max(e_svoTI_PropagationBooster, 0.001f)` (`D3D_SVO.cpp:1435`,
default booster **1.5** → exponent ≈ 0.667). **A power law is not scale-invariant.**

The traced result is scaled once, at `CommonSVO.cfi:1358-1359`:
`float fAmplifier = IsDiffuseMode() ? SvoParamsDiffuse.w : SvoParamsSpecular.w; vRgbOut.xyz *= fAmplifier;`

**Sky.** Guarded by `if (GetCVars()->e_svoTI_UseTODSkyColor)` (`SceneTree.cpp:1696`):
`:1702` builds `vSkyColorTop` from **`PARAM_FOG_COLOR2` × `PARAM_FOG_COLOR2_MULTIPLIER`** (and
`vSkyColorBottom` from `PARAM_FOG_COLOR` × its multiplier, `:1705`), desaturated toward grey by
the same cvar at `:1708-1710`; on the `else` branch the sky becomes flat white (`:1714`).
**Note that those TOD fog colours default to (0,0,0) with multiplier 0.0**
(`Cry3DEngine/EnvironmentPreset.cpp:261-262`, `:265-266`, §D9e), so with stock TOD settings the
SVOGI "sky" is *black* whenever `e_svoTI_UseTODSkyColor` is non-zero (its TOD default is **0.5**,
`TimeOfDayConstants.cpp:189`) and *white* only when it is exactly 0. Shader
`Total_Illumination.cfx:339-349`. **The sign of `e_svoTI_SkyColorMultiplier` is
a boolean, not an intensity** — `SceneTree.cpp:2304-2305` negates it to encode "use light probes",
read back as `D3D_SVO.h:87` `bool GetUseLightProbes() const { return e_svoTI_SkyColorMultiplier >= 0; }`
and branched on at `Total_Illumination.cfx:343-345`.

**Every `e_svoTI_*` cvar that touches intensity or colour** (cvar defaults from
`Cry3DEngine/SVO/SceneTreeCVars.inl`; many are overwritten each frame from the level's TOD
Total Illumination block, whose defaults are in `Cry3DEngine/TimeOfDayConstants.cpp`, applied by
`SceneTree.cpp:2275-2360`):

| CVar | cvar default | TOD default | Meaning |
|---|---|---|---|
| `e_svoTI_Active` | 0 (`SceneTreeCVars.inl:66`) | — | master gate |
| `e_svoTI_Apply` | 0 (`:211`) | `active = false` (`TimeOfDayConstants.cpp:186`) | **the real gate** (`D3D_SVO.cpp:1657`) |
| `e_svoTI_IntegrationMode` | 0 (`:68`) | 0 (`TimeOfDayConstants.cpp:222`) | 0 = AO/diffuse only (no RGB voxel pool), 1 = GI replaces diffuse, 2 = full GI |
| `e_svoTI_InjectionMultiplier` | 0 (`:85`) | **1.0**, 0–32 (`:187`, `:202`) | global scale on all injected light (`SvoParamsInject.x`) |
| `e_svoTI_SkyColorMultiplier` | 0 (`:87`) | **1.0**, 0–32 (`:188`, `:203`) | sky amount; **sign encodes UseLightProbes** |
| `e_svoTI_UseTODSkyColor` | 0 (`:89`) | **0.5**, 0–1 (`:189`) | chroma blend toward TOD fog colour |
| `e_svoTI_DiffuseAmplifier` | 0 (`:95`) | **1.0**, 0–10 (`:225`, `:266`) | diffuse trace output gain (`SvoParamsDiffuse.w`) |
| `e_svoTI_SpecularAmplifier` | 0 (`:111`) | **1.0**, 0–10 (`:190`, `:205`) | specular trace output gain |
| `e_svoTI_Saturation` | 0 (`:99`) | **0.8**, 0–4 (`:228`, `:269`) | desaturates propagated light (`Total_Illumination.cfx:2454`) |
| `e_svoTI_PropagationBooster` | 0 (`:101`) | **1.5**, 0–4 (`:229`, `:270`) | `pow(radiance, 1/booster)` (`D3D_SVO.cpp:1435`) |
| `e_svoTI_DiffuseBias` | 0 (`:103`) | **0.05**, −4…4 (`:191`, `:206`) | **additive** ambient (`Total_Illumination.cfx:2149`, `:2745-2748`) |
| `e_svoTI_TranslucentBrightness` | 0 (`:151`) | **2.5**, 0–8 (`:251`, `:292`) | `SvoParamsInject.w` |
| `e_svoTI_EmissiveMultiplier` | **4.0** (`:48`) | — | scales the 8-bit voxel emissive (`SvoParamsMisc.x`) |
| `e_svoTI_PointLightsMultiplier` | **1.0** (`:47`) | — | point-light bounce (`Total_Illumination.cfx:1323`) |
| `e_svoTI_PointLightsBias` | **0.2** (`:105`) | 0.2 (`:252`) | non-shadowed injection (`SvoParamsMisc4.z`) |
| `e_svoTI_MinReflectance` | **0.2** (`:52`) | — | reflectance floor / stand-in RSM albedo (`CommonSVO.cfi:1021`, `:1026`) |
| `e_svoTI_VoxelOpacityMultiplier` | **1** (`:209`) | — | `saturate(vRGBD.a * …)` (`CommonSVO.cfi:937`) |
| `e_svoTI_SkyLightBottomMultiplier` | **0** (`:210`) | — | sky from below (`Total_Illumination.cfx:753`) |
| `e_svoTI_HighGlossOcclusion` | 0 (`:262`) | 0, −100…1 (`:253`, `:294`) | env-probe specular correction (`ApplyGI` `fParms.x`) |
| `e_svoTI_NumberOfBounces` | 0 (`:97`) | **1**, 0–3 (`:227`, `:268`) | **0 forces both amplifiers to 0** (`D3D_SVO.cpp:1427`, `:1447`) |
| `e_svoTI_SSAOAmount` | 0 (`:135`) | **0.7**, 0–1 (`:193`, `:211`) | SSAO scale when GI on |
| `e_svoTI_SSDepthTrace` | 0 (`:143`) | 0, 0–1.4 (`:240`, `:281`) | screen-space depth trace mix (`SvoParamsDiffuse.z`) |
| `e_svoTI_Diffuse_Cache` | 0 (`:213`) | — | pre-bake into SVO (allocates the ALDI pool, `VoxelSegment.cpp:1132`) |
| `e_svoTI_Troposphere_Brightness` | 0 (`:222`) | **1.0** (`:245`) | atmosphere gain (`SvoParamsSpecular.z`) |
| `e_svoTI_MinVoxelOpacity` | **0.1** (`:51`) | — | voxelisation threshold (`VoxelSegment.cpp:2281`) |
| `e_svoTI_RsmUseColors` | 1 HQ (`:241`) / 0 (`:243`) | — | render RSM albedo+normals; −1 disables RSM (`D3D_SVO.cpp:1932`) |

**Where GI meets the deferred result** — `Engine/Shaders/HWScripts/CryFX/TiledShading.cfi:105-125`:

```hlsl
if(nIntegrMode == 0)      // AO only
    specularAcc *= lerp(vSkyLightIrradiance.xyz, 1.f, surfGloss * GetLuminance(surfSpecCol)); // :111
    diffuseAcc  *= vSkyLightIrradiance.xyz;                                                    // :112
else if(nIntegrMode == 1)
    specularAcc *= lerp(min( 2.f, GetLuminance(diffuseIrradiance)
                  / (GetLuminance(diffuseAcc + diffuseForwAcc) + 0.001)), 1.f, …) * fParms.z;   // :117
    diffuseAcc = diffuseIrradiance;                                                            // :118
else if(nIntegrMode == 2) // full GI
    diffuseAcc  = TexGiDiffuse[pixelCoord];                                                    // :122
    specularAcc = TexGiSpecular[pixelCoord];                                                   // :123
```

`TexGiDiffuse` / `TexGiSpecular` are bound from `CSvoRenderer::GetDiffuseFinRT()` /
`GetSpecularFinRT()` (`XRenderD3D9/GraphicsPipeline/TiledShading.cpp:108-110`, defaulting to
`s_ptexBlack` at `:101-102`, bound to slots 10/11 at `:135-136`; forward path uses slots 46/47,
`SceneForward.cpp:816-817`). Those are the fp16 `pRT_FIN_OUT_0` targets
(`D3D_SVO.cpp:1106`, `:1120`), read with an unfiltered integer load. Mode selection arrives via
`SvoParamsSkyColor.y` (`D3D_SVO.cpp:1456-1475`; `-1` when inactive).

One division hazard: `Total_Illumination.cfx:2735`
`float4 vFinalDiffuse = tex2DlodPC(sceneDiffuseFin, …) / SvoParamsDiffuse.w * SvoParamsSpecular.w;`
divides by `e_svoTI_DiffuseAmplifier`, whose UI minimum is **0.0**
(`Cry3DEngine/TimeOfDayConstants.cpp:266`).

**What caps dynamic range, and what breaks under a light-unit rescale:**

| Rank | Item | Why |
|---|---|---|
| 1 | **The voxel radiance codec** (`CommonSVO.cfi:142-146`, `:291-298`) | Hard ceiling **4.0**, floor 0.25, 8-bit mantissa + 8-bit shared exponent. A pre-exposure *k* > 1 clips *and* hue-shifts every bounce; *k* < 1 collapses values below the 0.25 floor where the codec degenerates to plain 8-bit LDR. **Must be redesigned before any unit rescale.** |
| 2 | **`pow(radiance, 1/PropagationBooster)`** (`Total_Illumination.cfx:2474`) | `pow(k·L, e) = k^e · pow(L, e)` — bounce gain changes by `k^(e−1)`. Same class: the disk codec's `powf(x, 1/2)` (`VoxelSegment.cpp:3432`) and `CommonSVO.cfi:995` `pow(vAlbe, .75)`. |
| 3 | **The `[-8,8]` / `[0,8]` screen-space clamps** (`Total_Illumination.cfx:1234-1238`, `:2765`) | Absolute, not exposure-relative. |
| 4 | **`e_svoTI_DiffuseBias`** (`Total_Illumination.cfx:2149`, `:2745-2748`) | An **additive** term in light units — does not scale with a pre-exposure multiplier, so it becomes either invisible or an overwhelming grey lift. (`e_svoTI_MinReflectance` is in *reflectance* units and is safe.) |
| 5 | **Absolute magic constants** — `VOX_AIR_ALBEDO_COLOR 0.01f` (`Total_Illumination.cfx:15`, used `:2199`, `:2466`), the fog density `0.001f * VOX_TI_ATMO_DENSITY` (`CommonSVO.cfi:925`) | tuned against the current unit scale |
| 6 | **`min(2.f, …)` in `ApplyGI` mode 1** (`TiledShading.cfi:117`) | a *ratio*, so scale-invariant **only if GI and deferred diffuse are rescaled identically** — which fails precisely because of item 3 |
| 7 | **Epsilons** `+0.001` (`TiledShading.cfi:117`), `Total_Illumination.cfx:2653`, `:2671` | stop being negligible under small *k* |
| 8 | **Sign/packing conventions** — `e_svoTI_SkyColorMultiplier`'s sign is a boolean (`SceneTree.cpp:2304-2305`, `D3D_SVO.h:87`); `lightTI.vCol.w` is a shadow flag (`SceneTree.cpp:2489`) then a light index (`D3D_SVO.cpp:1907`) | a naive `vCol *= k` would corrupt both |
| 9 | **RSM colour maps are `eTF_R8G8B8A8`** (`D3D_SVO.cpp:1935`, `:1943`, `:1958`, `:1966`) | fine for albedo, but there is no HDR headroom in the RSM itself |

Already safe: the fp16 screen-space chain has ample headroom (only the explicit clamps limit it),
and the multiplicative amplifiers are pure scalars — though their *usable range* shifts with any
rescale because they feed items 1 and 2.

### G16. Other lighting-side contributors

#### Sun shafts

Params (`Common/PostProcess/PostEffects.h`): `SunShafts_Amount` **0.25** (`:541`),
`SunShafts_RaysAmount` **0.25** (`:542`), `SunShafts_RaysAttenuation` **5.0** (`:543`),
`SunShafts_RaysSunColInfluence` **1.0** (`:544`), `SunShafts_RaysCustomColor` `(1,1,1,1)` (`:545`).
`r_sunshafts` default **2** (`Common/RendererCVars.cpp:2131`, `#define SUNSHAFTS_DEFAULT_VAL 2` at
`Common/Renderer.h:117`). Gen-pass step sizes are hardcoded at `SunShafts.cpp:121` and `:149`.

**The composition constant throws the sun's magnitude away.** `ToneMapping.cpp:137-140`:

```cpp
Vec3 sunColor = gEnv->p3DEngine->GetSunColor();
sunColor.Normalize();                                                    // :138
sunColor.SetLerp(Vec3(sunShaftParams[0].x, …), sunColor, sunShaftParams[1].w);
shaftsSunCol = Vec4(sunColor * sunShaftParams[1].z, 1);                   // :140
```

Only the sun's *hue* survives; shaft brightness is `SunShafts_RaysAmount` alone
(`PostEffects.h:565`).

**Target format (confirmed):** `SunShafts.cpp:38` returns
`m_pTexDisplayTargetScaled[GetDownscaledTargetsIndex()]`, allocated at
`GraphicsPipeline.cpp:289-291` with `nLDRPFormat` (`:283`) = **`eTF_R10G10B10A2` UNORM**; the
ping-pong temp (`SunShafts.cpp:43`) is the same (`GraphicsPipeline.cpp:297-298`).

Clamps in `Engine/Shaders/HWScripts/CryFX/Sunshafts.cfx`:

| Line | Code | Kind |
|---|---|---|
| `:141` | `OUT.Color = half4(sceneDepth, sceneDepth, sceneDepth, 1 - sceneDepth.x);` | depth seeds the colour channel |
| `:144-147` | `half3 sceneCol = …; // comes straight from hdr scaled target` … `OUT.Color.xyz *= dot(sceneCol, 0.33 * 4);` | **unbounded HDR luminance (≈1.32·(R+G+B)) written into a UNORM target — silently clipped at 1.0.** The primary flaw. |
| `:164` | `float sunDist = saturate(fSign) * saturate(1 - saturate(length(…)*params.y));` | mask/weight |
| `:196-198` | `accum /= 8.0;` then `OUT.Color = accum * 2 * float4(sunDist.xxx, 1);` | ×2 per gen pass, run twice → ×4, each write re-clipped by UNORM |
| `:199` | `OUT.Color.w += 1.0 - saturate(saturate(fSign * 0.1 + 0.9));` | alpha |

There is **no explicit `saturate` on shaft colour anywhere** — the clamping is entirely implicit in
the R10G10B10A2 format. `SunShafts.cpp:61` clamps `RaysAttenuation` to `[0,10]` (a falloff, not
colour). Composition into the tone-mapped image is at `HDRPostProcess.cfx:964`, i.e. **after** the
`saturate` at `:871` — sun shafts are entirely display-referred.

**Under a rescale:** shafts are almost fully immune, and that is the defect. `dot(sceneCol, 1.32)`
is the only place scene luminance enters, and it saturates for any pixel whose R+G+B exceeds ≈0.76
— with real engine values the mask is already clipped everywhere bright, so scaling lights *up*
changes nothing while scaling *down* would abruptly make shafts luminance-dependent again. The
shaft colour is `Normalize()`d so it never tracks sun intensity at all.

#### Screen-space reflections

Cvars (`Common/RendererCVars.cpp`): `r_SSReflections` **0** (`:1789`), `r_SSReflHalfRes` **1**
(`:1791`), `r_SSReflDistance` **0.25** (`:1793`), `r_SSReflSamples` **28** (`:1797`). Uploaded as
`g_mSSRParams` at `ScreenSpaceReflections.cpp:77-81`. **There is no brightness multiplier in the
SSR path.**

Formats: the raytrace/blur/compose chain uses `m_pTexHDRTargetMasked` (`GraphicsPipeline.cpp:241`)
and `m_pTexHDRTargetMaskedScaled[][]` (`:229-238`), all `nHDRAFormat` — and because
`withAlpha == true` the R11G11B10F branch of `GetHDRFormat` can never be taken, so these are
**always `eTF_R16G16B16A16F`**. But the **colour source is `m_pTexHDRTargetPrev[eye]`**
(`ScreenSpaceReflections.cpp:62`), which is **R11G11B10F** (`GraphicsPipeline.cpp:239-240`).

**There is no temporal accumulation.** The stage is raytrace (`:50-88`), copy (`:91-94`), a
three-level downsample/blur (`:97-104`) and composition (`:106-132`). No history buffer, no
`1/(1+luma)` blend. The only temporal element is *reprojection into the previous frame's colour*,
`Reflection.cfi:565-581`.

**What `m_pTexHDRMeasuredLuminance` is for:** bound at `ScreenSpaceReflections.cpp:63` →
`SSRRay_HDRLum : register(t5)` (`DeferredShading.cfx:352`), and used once:

```hlsl
const float fLum = GetTexture2DLod(SSRRay_HDRLum, …).x * 100; // Limit brightness to reduce aliasing of specular highlights   // DeferredShading.cfx:392
…
params.maxLum = fLum;                                                                                                          // :411
```

becoming a hard clamp on the reflected colour at `Reflection.cfi:675` (and `:338` in `SSRaycast`):

```hlsl
color.rgb = min( isfinite( color.rgb ) ? color.rgb : 0, params.maxLum.xxx );
```

i.e. **the reflection ceiling is 100 × the scene's geometric-mean luminance** (the `.x` channel of
the auto-exposure result, §C5). In secondary viewports the clamp collapses to **1.0** —
`DeferredShading.cfx:394` `const float fLum = 1.0f; // We don't have auto exposure running in secondary viewports`.

Other clamps are weights: `Reflection.cfi:225`/`:365` (`dirAtten`), `:299`/`:589` (edge weights),
`DeferredShading.cfx:439` (alpha), `:474` (mip blend). Consumption at `TiledShading.cfi:924-925`
is a plain `lerp`.

**Under a rescale:** SSR is the best-behaved contributor — its one colour clamp is
exposure-relative and rescales with the lights. Two caveats: the secondary-viewport
`fLum = 1.0f` branch (`DeferredShading.cfx:394`) is unit-referred and breaks outright; and the
colour source is R11G11B10F, so a large upward rescale clips *reflected* colour even though the
fp16 SSR targets would cope.

#### Environment probes / cubemap capture

Authoring: `EnvironmentProbeComponent.h:109-115` (`m_diffuseMultiplier` / `m_specularMultiplier`,
`Schematyc::Range<0,100>`, default **1.0**), applied at `:407-408` exactly like a point light
(§D9a), with `light.m_fHDRDynamic = 0.f` at `:410`.

Capture → disk → runtime chain, **fp16 all the way to the compressor**:

1. `XRenderD3D9/D3DTexture.cpp:810` — capture target `eTF_R16G16B16A16F`;
   `CTexture::RenderEnvironmentCMHDR` at `:800`, half-float readback `:906-916`.
2. `EnvironmentProbeComponent.h:181`, `:213`, `:217`, `:219` — 16× SSAA downsample, still
   `CryHalf4`.
3. `EnvironmentProbeComponent.h:229` — `WriteTIFToDisk(…, 2, 4, true, "HDRCubemap_highQ", …)`,
   float TIFF.
4. RC presets — `Code/Tools/RC/rc.ini:62-63` map `HDRCubemap_highQ` →
   `[EnvironmentProbeHDR]` (`:283-304`, `pixelformat=BC6UH`, `maxtexturesize=256`,
   `colorspace=linear,linear`) and `HDRDiffuseCubemap_highQ` →
   `[EnvironmentProbeHDR_Irradiance]` (`:308-326`, `BC6UH`, 32×32). The comments at `:282` and
   `:307` say "tiled shading requires cubemap to be 256x256 / 32x32 BC6UH".
   **BC6H *unsigned* — not DXT, not RGBM.**
5. Runtime atlases — `TiledLightVolumes.cpp:76-82`:
   `eTF_BC6UH` on desktop, `eTF_R9G9B9E5` on Android; spec array `:87`, diffuse array `:102`.
6. **Decode at sample time is a no-op** — `Engine/Shaders/HWScripts/CryFX/ShadeLib.cfi:1305-1308`
   `half4 DecodeHDRCubemap(half4 color) { return color; }`. Used at `TiledShading.cfi:212`,
   `:222`, `:766`, `:770`, `:780`. No RGBM/RGBE decode remains — probes are natively HDR.

**`m_fProbeAttenuation` does not exist in this tree.** `SortPriority`
(`EnvironmentProbeComponent.h:84`, `:424`) is purely an ordering key
(`Common/RenderView.cpp:2427-2428`) deciding which probe consumes the `probeWeightSum` budget
first. Note `TiledLightVolumes.cpp:842` packs `renderLight.m_Color.a` as the probe strength — and
`SetLightColor(m_color * m_diffuseMultiplier)` scales alpha too.

**No clamps on probe colour at all** — `TiledShading.cfi:773` and `:781` are pure
multiply-accumulate; everything saturating nearby (`:746`, `:756`, `:772`, `:161-163`) is a weight.

**Under a rescale:** the runtime path rescales cleanly, but **BC6UH is unsigned** with a 65504
ceiling, and **baked probes are stored on disk** — rescaling light units silently diverges every
existing `.dds` probe from live lights by exactly the rescale factor until a full rebake. There is
no version stamp or compensating multiplier on the stored cubemap. Also note
`m_fAdaptedSceneScaleLBuffer` (`TiledLightVolumes.cpp:824`) scales the probe *tint* but not the
cubemap contents, so using it as the pre-exposure hook would **double-apply to probes** unless the
bake compensates.

#### Particles

The same `kiloScale / RENDERER_LIGHT_UNIT_SCALE` = **0.1** conversion as materials (§D9d), in two
more places: `Cry3DEngine/ParticleSystem/Features/FeatureAppearance.cpp:303` (applied `:331`
`pParams->m_shaderData.m_emissiveLighting = m_emissive * toLightUnitScale;`, with an inverse
round-trip for legacy asset conversion at `:367`) and `Cry3DEngine/ParticleEffect.cpp:561-565`.
`GetFinalEmittance()` (`Common/Shaders/ShaderResources.h:104-108`) is consumed at
`Common/RendElements/CREParticle.cpp:677` → `:679` `m_glowParams` → `:825` → `ParticleVT.cfi:13`.

Shader: `Particles.cfi:913-915` → `LightVolumes.cfi:117-121`
`return cLight * diffuseTerm + emissiveTerm;` — **the emissive term is added unclamped and is not
divided by π** (the same asymmetry as §D9b). Glow multiply at `Particles.cfi:990`.

**A dead, pre-wired global brightness lever:**
`Engine/Shaders/HWScripts/CryFX/FXConstantDefs.cfi:106` `#define PS_HDR_RANGE_ADAPT_MAX 1.0`,
applied at `Particles.cfi:1009` `cFinal.rgb *= PS_HDR_RANGE_ADAPT_MAX; // Re-scale hdr range for consoles`
and ~18 other forward/transparent sites (`FogVolume.cfx:179`, `:314`; `DistanceClouds.cfx:259`,
`:334`, `:377`; `Water.cfx:1053`, `:1095`, `:1201`; `WaterFogVolume.cfx:201`, `:265`, `:405`,
`:513`; `DeferredCaustics.cfx:138`; `ParticleImposter.cfx:200`;
`CommonEffectLayerPass.cfi:238`). Currently a no-op at 1.0.

Targets are fp16: full-res `m_pTexHDRTarget`, half-res `m_pTexHDRTargetScaled[subRes][0]`
(`SceneForward.cpp:1086`, `GraphicsPipeline.cpp:224-226`, `nHDRFormat`). Half-res selection
`CREParticle.cpp:418-421`, routed to `EFSLIST_HALFRES_PARTICLES` at `:447-448`; cvars
`r_ParticlesHalfRes` **0** (`Common/RendererCVars.cpp:1408`), `r_ParticlesHalfResBlendMode` **0**
(`:1412`), `r_ParticlesHalfResAmount` **0** (`:1416`, clamped to `{1,2}` at
`StandardGraphicsPipeline.cpp:447`). Upscale blend state at
`XRenderD3D9/GraphicsPipeline/Common/UtilityPasses.cpp:299`; premultiply at
`Particles.cfi:996-998`.

Colour clamps: **`Particles.cfi:722`** `cBaseColor.xyz = saturate(…)` in the `%COLOR_LOOKUP` path
(hard `[0,1]` on colour) and **`:982`** `cFinal.rgb *= saturate(1 - GetLuminance(MatSpecColor));`
— an energy-conservation factor that **zeroes the diffuse** whenever `MatSpecColor` luminance
exceeds 1. Everything else (`:890-891`, `:1281-1282`, `:957`, `:978`, `LightVolumes.cfi:93`) is
alpha or a weight. Note also that per-particle vertex colour is **8-bit packed** —
`ParticleVT.cfi:52-56` `uint Color;` — applied as a `[0,1]` tint on the HDR path at
`Particles.cfi:993`.

#### Volumetric clouds

Off by default: `r_VolumetricClouds` **0** (`Common/RendererCVars.cpp:3271`). There are **no
`e_VolumetricClouds*` cvars**; brightness comes from TOD —
`Cry3DEngine/TimeOfDay.cpp:1287-1296` (`PARAM_CLOUDSHADING_SUNLIGHT_MULTIPLIER` ×
`GetSunColor()`) → `XRenderD3D9/D3DHWShader.cpp:1570-1571` → `VolumetricClouds.cpp:1471`.
Scattering/albedo terms uploaded at `VolumetricClouds.cpp:1501-1519`.

Formats (`XRenderD3D9/GraphicsPipeline/VolumetricClouds.cpp`): history ping-pong
`m_pDownscaledMax/MinTex` `eTF_R16G16B16A16F` (`:566-567`), temp `:575`, `:577`, stereo `:581`,
depth `eTF_R32F` (`:573`), density 3D `eTF_R16F` (`:610`), **cloud shadow 3D `eTF_R11G11B10F`**
(`:612`) and the cloud shadow map `eTF_R11G11B10F` (`:516`). Composited into `m_pTexHDRTarget` at
`:874` with `GS_BLSRC_ONE | GS_BLDST_SRCALPHA` (`:877-878`).

**The `c/(1+L)` tone-mapped accumulation exists but is compiled out.**
`Engine/Shaders/HWScripts/CryFX/Clouds.cfx:2798-2817` contains the pair, but `:15-16`:

```hlsl
//#define ENABLE_REDUCED_COLOR_RANGE
#define REDUCED_COLOR_RANGE_EXP
```

`ENABLE_REDUCED_COLOR_RANGE` is **commented out**, so the temporal blend at `:2809` is a plain
linear `lerp` on raw HDR. (Were it re-enabled, `REDUCED_COLOR_RANGE_EXP` is defined, so it would
take the `exp2/-log2` branch at `:2800-2801`/`:2813`, not the `c/(1+L)` one — and the `#else`
inverse at `:2815` divides by `1.0f - L` with `range = 1.0f` at `:2803`, which produces negatives
and a pole for any L ≥ 1. **Dormant scene-referred landmine.**)

The live temporal clamp is a neighbourhood clip on colour — `Clouds.cfx:2784-2786` — plus NaN
rejection at `:2789`. Both scale-invariant. The only other colour-relevant clamp is `:3019`.

**Under a rescale:** clouds are clean today (fp16, linear lerp, sun-covariant colour). Risks: the
R11G11B10F shadow textures, and the dormant reduced-range block.

#### Skybox at draw time

`StandardGraphicsPipeline.cpp:408` `GetStage<CSkyStage>()->Execute(m_pipelineResources.m_pTexHDRTarget, pZTexture);`
→ `Sky.cpp:271`, `:338` `m_skyPass.SetRenderTarget(0, pColorTex);` with `:340`
`SetState(GS_DEPTHFUNC_EQUAL)` (opaque overwrite, no blend). Target is
**`eTF_R16G16B16A16F`**. Sky-dome scattering LUTs are fp16 too (`Sky.cpp:41-45`).

Constant upload — `Sky.cpp:143-156`:

```cpp
const float skyBoxMultiplier = …m_SkyInfo.m_fSkyBoxMultiplier; // Deprecated: E3DPARAM_SKYBOX_MULTIPLIER  // :146
const Vec4 skyBoxParams(skyBoxAngle, skyBoxScaling, skyBoxMultiplier, 0.f);                                // :147
m_skyPass.SetConstant(skyBoxParamName, skyBoxParams, eHWSC_Pixel);                                         // :148
const Vec3& skyBoxExposure = …m_SkyInfo.m_vSkyBoxEmittance;                                                // :151
m_skyPass.SetConstant(skyBoxExposureName, Vec4(skyBoxExposure, 1.0f), eHWSC_Pixel);                        // :152
```

declared at `Engine/Shaders/HWScripts/CryFX/SkyCommon.cfi:29-31`. Consumption —
`Stars.cfx:235-239` uses `SkyDome_SkyBoxParams.x` and `.y` (angle, stretch) and
`SkyDome_SkyBoxExposure.rgb`. **`SkyDome_SkyBoxParams.z` — the deprecated
`E3DPARAM_SKYBOX_MULTIPLIER` — is uploaded but read by no shader**, confirming §D9c.

Procedural sky at `Stars.cfx:202`, `:211`, `:220-229`; stars at `:84-87` and `:129-131`, with
intensity from `Sky.cpp:357` (`E3DPARAM_NIGHSKY_STAR_INTENSITY`), gated `:359`, drawn additively
`:380`.

**There are no clamps on the sky colour path.** The only `saturate`s in `Stars.cfx` are a UV
(`:57`) and a gradient blend factor (`:209`). `SkyHDR.cfx:70` is a pass-through. **The sky is the
one contributor that writes unclamped scene-referred radiance into fp16.**

**Under a rescale, the sky bites hardest.** `Common/Renderer.cpp:4007`
`m_SkyInfo.m_vSkyBoxEmittance *= (RENDERER_LIGHT_UNIT_SCALE / 1000.0f);` is a **direct function of
the constant being changed**, and it runs in the *opposite direction* to `GetFinalEmittance()`
(`ShaderResources.h:107`, ÷10 000) which is added into the same sum at `Renderer.cpp:4032`. Any
change to `RENDERER_LIGHT_UNIT_SCALE` diverges the two terms by the **square** of the factor —
they must be fixed together or not at all. Downstream, the unclamped sky is exactly what feeds
auto-exposure through the hardcoded reflectance assumption at `HDRPostProcess.cfx:745-747`
(`baseColorLum = 0.2` for zero-albedo pixels), another unit-referred constant.

#### Cross-cutting summary

| Contributor | Writes into | Worst fixed-range encoding | Scale-covariant? |
|---|---|---|---|
| Sun shafts | `m_pTexDisplayTargetScaled[]` | **R10G10B10A2 UNORM `[0,1]`**, composited post-`saturate` | **No** — `sunColor.Normalize()` discards magnitude |
| SSR | `m_pTexHDRTargetMasked*` fp16 | source read is R11G11B10F; `min(color, 100×avgLum)` | **Yes**, except `fLum = 1.0f` in secondary viewports |
| Probes | BC6H **unsigned** cube arrays | BC6UH (no negatives, ≤65504), baked to disk | Runtime yes; **baked assets no** — need rebake |
| Particles | HDR fp16 (full + half res) | 8-bit vertex colour; `saturate` at `Particles.cfi:722`, `:982` | Partly — the ×0.1 factor is hardcoded in four places |
| Clouds | HDR fp16; R11G11B10F shadows | reduced-range block present but `#define`-disabled | **Yes** (today) |
| Sky | `m_pTexHDRTarget` fp16, **no clamps** | none | **No** — `Renderer.cpp:4007` vs `:4032` scale oppositely |

**Three brightness levers already plumbed and currently inert:**
`m_fAdaptedSceneScaleLBuffer` (§C7, reaches sun / tiled lights / probes / clip volumes /
volumetric fog); `PS_HDR_RANGE_ADAPT_MAX` (`FXConstantDefs.cfi:106`, reaches ~20
forward/transparent shader sites); and `SkyDome_SkyBoxParams.z` (`Sky.cpp:146-148`, uploaded with
no consumer — the lowest-risk place to inject a sky-only correction).

---

## H. TAA and high-intensity flicker

### H17. What the temporal resolve actually does

**TAA runs on tone-mapped, sRGB-encoded, `[0,1]` display-referred data — neither pre-exposure nor
raw HDR.** `CPostAAStage::Execute()` (`PostAA.cpp:545-585`) sets
`pCurrRT = m_pTexDisplayTargetDst` (`:552`) — R10G10B10A2 UNORM, the tone-mapper's output
(`ToneMapping.cpp:96`) — and passes it to `ApplyTemporalAA` at `:566`, which binds it as
`SetTexture(0, pCurrRT, …)` (`PostAA.cpp:353`) and the history as
`SetTexture(1, pPrevRT, …)` (`:354`). The history buffers are
`eTF_R16G16B16A16` — **UNORM**, not float (`PostAA.cpp:627`, allocated `:641-642`).

**Fetches.** Current frame and its neighbours use `Load()` (unfiltered, integer coords):
`PostAA.cfx:170` `half3 cM  = PostAA_LDRNatTarg.Load(int3(IN.WPos.xy, 0));` and `:172-175` for the
**four diagonal** neighbours `cTL/cTR/cBL/cBR`. History is fetched **bilinearly**:
`PostAA.cfx:188` `half4 cHistory = GetTexture2D(PostAA_PrvNatTarg, PostAA_CPSS, tc + v);` with
`PostAA_CPSS` = register `s0` = `EDefaultSamplerStates::LinearClamp` (`PostAA.cpp:358`). In TSAA
the history is instead reconstructed with a Catmull-Rom bicubic —
`PostAA.cfx:201` → `FilterHistory` at `:70-99`.

**History clamping / clipping — three different schemes:**

* **SMAA_1TX (the default mode)** — `PostAA.cfx:249-262`:
  ```hlsl
  const half3 cMin = min(min(min(min(cTL, cTR), cBL), cBR), cM);          // :252
  const half3 cMax = max(max(max(max(cTL, cTR), cBL), cBR), cM);          // :253
  cHistory.rgb = clamp(cHistory.rgb, cMin, cMax); // Limit acc buffer color range to current frame  // :255
  float3 cHiFreq = sqrt(abs(cBlur.rgb - cM.rgb));                          // :258
  float weight = saturate(rcp(lerp(fMaxFramesL, fMaxFramesH, cHiFreq)));   // :259
  OUT.Color.rgb = lerp(cHistory.rgb, cM, weight);                          // :261
  ```
  A hard per-channel AABB clamp, **no variance, no clipping toward the current colour**.
* **SMAA_2TX** — `PostAA.cfx:269-293`: the same 5-tap min/max AABB, but *clipped* rather than
  clamped via `ClipHistory` (`:272`), plus a hardcoded subpixel-change escape
  `if (neighborDiff < 0.02) clipLength = 0;` (`:284`).
* **TSAA** — `PostAA.cfx:205-245`: a **variance** AABB from the full 9-tap neighbourhood,
  `mean ± 1σ` (`:205-209`), `ClipHistory` (`:211`), a neighbour-difference escape against
  `cbPostAA.params.x` (`:232`) and an accumulated `.w` "blend" channel (`:238-242`).

`ClipHistory` — `PostAA.cfx:56-68` — is the standard AABB ray-clip:

```hlsl
float3 rayDir = cM - cHistory;  float3 rayOrg = cHistory - boxCenter;
return saturate(IntersectAABB(rayDir, rayOrg, boxExtents));   // :67
```

**There is no luminance weighting and no tone-mapped resolve.** No `GetLuminance` appears anywhere
in the TAA pixel shader (`PostAA.cfx:123-298`); the only `GetLuminanceWeights()` use in the file is
the *SMAA edge detector* at `:329`. There is **no Karis-style `1/(1+luma)` weighting** and no
inverse — the only `c/(1+L)` pair in the tree is in the bloom downsample
(`PostEffects.cfx:305-364`) and in the volumetric-cloud accumulation. The resolve is a straight
per-channel `lerp` in already-tone-mapped sRGB space.

**Assumed range: `[0,1]`.** The history target is UNORM (`PostAA.cpp:627`); the 1TX pre-sharpen at
`PostAA.cfx:178` `cM = saturate(lerp(cBlur, cM, cbPostAA.params.x));` saturates; the composite
saturates at `:1064` and `:1185`.

**Where a small bright light source flickers — three concrete mechanisms:**

1. **The 1TX / 2TX neighbourhood is diagonals-only.** Only `cTL/cTR/cBL/cBR` are fetched
   (`PostAA.cfx:172-175`); the edge-adjacent taps `cLL/cRR/cTT/cBB` are fetched **only** in the
   TSAA branch (`:196-199`). So in the default SMAA_1TX mode the AABB at `:252-253` is built from
   the centre plus the four *diagonal* pixels. A 1–2 px specular highlight or emissive that moves
   one pixel **horizontally or vertically** is therefore invisible to the neighbourhood: `cMax`
   collapses to the dark background and the hard clamp at `:255` slams the history down to it.
   Next frame the highlight is back at the centre and `cMax` jumps. That is a pop, once per pixel
   of travel.
2. **The blend weight is driven by the red channel only.** At `PostAA.cfx:258-259`, `cHiFreq` is a
   `float3` but `weight` is declared `float`, so the `float3` result of
   `saturate(rcp(lerp(...)))` is truncated to `.x`. A saturated blue or green highlight (large
   `cHiFreq.b`/`.g`, small `.r`) gets the *low-frequency* weight — maximum history retention —
   while its neighbourhood AABB is swinging. Defaults are
   `r_AntialiasingTAAFalloffLowFreq` **2.0** and `r_AntialiasingTAAFalloffHiFreq` **6.0**
   (`Common/RendererCVars.cpp:1494-1502`), packed at `PostAA.cpp:376`, so the weight ranges from
   1/2 to 1/6 — i.e. between 50 % and 83 % history.
3. **The highlight is already clipped before TAA sees it.** The tone-map does
   `saturate(compressedCol / compressedCol.w)` (`HDRPostProcess.cfx:841`) and then the sRGB encode
   (`:844`), and writes to a UNORM target. Any highlight above the film curve's white point
   arrives at TAA as a flat 1.0, so **TAA cannot use sub-pixel intensity information to stabilise
   it** — the only signal left is coverage. Conversely the *scene-referred* flicker of a 1 px
   emissive at, say, 20.0 engine units is never temporally filtered at all: **nothing in the
   pipeline temporally filters the HDR target.** The only firefly suppression is the bloom/exposure
   downsample (`PostEffects.cfx:305-364`), which is spatial, quarter-resolution, and does not feed
   the main image.

**The default mode is not even jittered.** `eAT_REQUIRES_SUBPIXELSHIFT_MASK = (eAT_SMAA_2TX_MASK | eAT_TSAA_MASK)`
— `Common/Renderer.h:41` — **excludes `eAT_SMAA_1TX`**, which is `eAT_DEFAULT_AA`
(`Common/Renderer.h:30`). `CPostAAStage::CalculateJitterOffsets` (`PostAA.cpp:109-183`) returns
with `m_vProjMatrixSubPixoffset = Vec2(0,0)` (`:111`) unless that mask matches (`:119`). So in the
shipped configuration TAA is a pure reprojection blur with no sub-pixel sampling — it cannot
resolve a sub-pixel highlight at all, only smear it.

**And in the editor the mode comes from a different cvar.** (Corrected 2026-12: this section
used to say the editor has no temporal pass at all. That describes the default of
`r_AntialiasingModeEditor` only; the cvar is not limited to 0/1 and the editor is routinely run
with SMAA 2TX or TSAA.) `PostAA.cpp:556-560`:

```cpp
// TODO: Support temporal AA in the editor
uint32 aaMode = CRenderer::FX_GetAntialiasingType();
if (aaMode && gcpRendD3D->IsEditorMode())
    aaMode = 1U << (eAT_SMAA_1X * CRenderer::CV_r_AntialiasingModeEditor);
```

with `eAT_SMAA_1X == 1` (`Common/Renderer.h:23`), so the line is `1 << r_AntialiasingModeEditor`
and `CalculateJitterOffsets` applies the same override (`PostAA.cpp:116-117`):

| `r_AntialiasingModeEditor` | Editor mode | Projection jitter | History |
| --- | --- | --- | --- |
| 0 | none | no | no |
| 1 (default, `Common/RendererCVars.cpp`) | SMAA 1X | no | no |
| 2 | SMAA 1TX | no | yes |
| 3 | SMAA 2TX | yes | yes |
| 4 | TSAA | yes | yes |

`IsEditorMode()` is `gEnv->IsEditor()`, so all of Sandbox, Ctrl+G game mode included, reads this
cvar; the launcher reads `r_AntialiasingMode`. The history format and the mip bias follow
`r_AntialiasingMode` alone, so TSAA in the editor needs both cvars at 4. At the default the
editor is purely spatial SMAA, and only then does the following hold: any
flicker behaviour observed in the editor viewport is therefore *not* the shipped game-mode
behaviour, and vice versa.

TSAA's own thresholds are display-referred absolute colour differences:
`r_AntialiasingTSAASubpixelDetection` default **0.02** (`Common/RendererCVars.cpp:1507-1508`,
*"higher: less flickering but more ghosting"*) and `r_AntialiasingTSAASmoothness` default **40.0**
(`:1510-1511`), packed at `PostAA.cpp:377-378`; the 2TX branch hardcodes the same `0.02` at
`PostAA.cfx:284`. These stay meaningful only while TAA runs on `[0,1]` data.

**Motion vectors and reprojection do not touch the colour range.** The reprojection matrix is
applied to a *depth* sample (`PostAA.cfx:149-152`), and the depth is **dilated** by a `max` over
the four diagonal neighbours before reprojection —
`PostAA.cfx:141-147` `depth = max(max(max(max(depth1, depth2), depth3), depth4), depth);` (active
under `%_RT_SAMPLE3 || !%_RT_SAMPLE2`, i.e. TSAA and 2TX but **not** the default 1TX). Object
velocity comes from `PostAA_VelObj` (`:159`, the `$VelocityObjects` target,
`eTF_R16G16F` — `GraphicsPipeline.cpp:144`) and is decoded at `:161` `v = DecodeMotionVector(vObj);`.
Nothing in that path reads or writes colour, so dilation cannot itself clip or expand range — but
because the dilation picks the *nearest* depth of a 3×3 block, a thin bright highlight can be
reprojected with a neighbour's velocity, sampling the history at the wrong place. Combined with
mechanism 1 that is the classic specular-crawl signature.

---

## Implications for a scene-referred ccam path

### (a) The minimal set of places a ccam-only branch must touch

1. **Pre-exposure injection — five existing sites, all currently multiplying by a hard-wired 1.0.**
   `TiledLightVolumes.cpp:824-828`, `Common/RenderView.cpp:591` and `:599`,
   `ClipVolumes.cpp:272`, `VolumetricFog.cpp:1043`. Driving
   `CD3D9Renderer::m_fAdaptedSceneScaleLBuffer` (`XRenderD3D9/DriverD3D.h:699`) from the ccam's
   `ComputeManualEV100()` is the cheapest possible pre-exposure, and it needs **no new shader
   code**. Caveats: it does *not* cover emissive materials (which bypass deferred entirely, §D9d),
   the skybox (`Common/Renderer.cpp:4006-4032`), or forward transparents — those would need their
   own multiply, or the exposure has to move to the tiled-shading write
   (`TiledShading.cfi:1071`) plus the sky and forward paths.
2. **The tone-map shader** — `HDRPostProcess.cfx`, `FilmMapping()` at `:818-846` and
   `HDRToneMapSample` at `:867-872`. A ccam branch needs a new static flag alongside the existing
   `%_RT_SAMPLE1..6` to replace `:838-844` (`max(cColor,0)` → Hable → `saturate` → sRGB) with a
   baked ODT LUT sample, and to bypass `ComputeExposure` (`:801-816`) when the plugin supplies
   exposure. Flags are assembled at `ToneMapping.cpp:78-91`; there are six `SAMPLE` bits in use,
   so a seventh is available.
3. **The exposure constant path** — `ToneMapping.cpp:114-131`. Today the only exposure input is
   `HDREyeAdaptation` (`hdrSetupParams[3]` or `[4]`) plus the 1×1 luminance texture at slot 1;
   a ccam exposure scalar would ride in as a new constant or reuse `HDREyeAdaptation.x == .y`.
4. **`r_HDREyeAdaptationMode`** — default **2** (`Common/RendererCVars.cpp:1290`) routes to the
   legacy Krawczyk branch and makes the plugin's existing `E3DPARAM_HDR_EYEADAPTATION_PARAMS`
   writes inert. The ccam path must either force mode 1 or bypass both branches.
5. **The ODT LUT** — the existing colour-chart hook (`HDRPostProcess.cfx:966-969` →
   `PostEffectsLib.cfi:183-208`) is 16³ / 256×16 / R8G8B8A8 / `saturate`-domain and sits *after*
   the sRGB encode. It is usable as an unchanged display-referred grade, but **not** as a
   scene-referred ODT. A ccam ODT needs a new sampler and a new lookup helper (log-domain input,
   ≥ 33³, ≥ fp16), or a shaper LUT in front of the existing one.
6. **Sun shafts** — `SunShafts.cpp:36-43` must stop writing into `m_pTexDisplayTargetScaled[]`
   (R10G10B10A2 UNORM) if shafts are to stay scene-referred, and the composite at
   `HDRPostProcess.cfx:964` must move before the ODT rather than after it. Note also
   `ToneMapping.cpp:138` `sunColor.Normalize();` — shaft brightness is decoupled from the sun
   entirely, so a ccam exposure will not move it. That is a separate, pre-existing bug.
6b. **`Renderer.cpp:4007` and `ShaderResources.h:107`** must be changed together if
   `RENDERER_LIGHT_UNIT_SCALE` is ever touched — they apply reciprocal powers of the same
   constant to two terms that are summed at `Renderer.cpp:4032`. Changing it alone diverges the
   TOD skybox from material emittance by the **square** of the factor (§G16, §D9c).
7. **The 709→AP1 conversion point and its dependants** — §F13e. At minimum
   `GetLuminanceWeights()` (`CommonMath.cfi:128-131`) needs a ccam-conditional AP1 variant for the
   four linear-HDR consumers: auto-exposure metering (`HDRPostProcess.cfx:743-753`), the HDR
   saturation pivot (`:833`), the DOF highlight extraction (`DepthOfField.cfx:435/756/1105`), and
   the firefly filter (`PostEffects.cfx:305-363`).
8. **Nothing else, if the ccam path stays on the default feature set.** Volumetric fog is off by
   default (`Cry3DEngine/cvars.cpp:100`), legacy fog is off by default
   (`Cry3DEngine/EnvironmentPreset.cpp:261-262`), and SVOGI is off by default
   (`Cry3DEngine/SVO/SceneTreeCVars.inl:211` → `D3D_SVO.cpp:1657`). Both subsystems carry
   scale-dependent machinery that a pre-exposure would break (§G14 item 12, §G15 items 1–5), so
   **the cheapest correct scope for a first ccam pass is to require them off** rather than to fix
   them. If either is wanted later, §G14/§G15 list exactly what must change.
9. **TAA needs no change while the ODT stays where the tone-map is.** PostAA runs entirely after
   the ODT on `[0,1]` sRGB data (§B4, §H17), so a ccam exposure/ODT swap is invisible to it. It
   only becomes a problem if the post chain is moved to scene-referred, at which point the UNORM
   history buffer (`PostAA.cpp:627`), the `saturate` at `PostAA.cfx:178`, `:1064`, `:1185`, and the
   absolute `0.02` thresholds (`PostAA.cfx:284`, `Common/RendererCVars.cpp:1507`) all become
   invalid at once.

### (b) Formats that must change

| Target | Today | Why it must change | Where |
|---|---|---|---|
| `m_pTexHDRTargetPrev[0..1]` | **R11G11B10F** | no sign bit; AP1 conversion produces negatives for saturated 709 colours; also the motion-blur and SSR input | `GraphicsPipeline.cpp:239-240` (change `nHDRQFormat` → `nHDRFormat`, or set `r_HDRTexFormat 2`) |
| `m_pTexSceneTargetR11G11B10F[0..1]` | **R11G11B10F** | motion-blur input copy and lens-optics output | `GraphicsPipeline.cpp:243-244` |
| `m_pTexHDRFinalBloom` | **R11G11B10F** | the bloom result itself | `GraphicsPipeline.cpp:246` |
| `m_pTexWaterVolumeRefl[0..1]` | **R11G11B10F** | scene colour | `GraphicsPipeline.cpp:300-301` |
| `m_pTexDisplayTargetSrc/Dst` | **R10G10B10A2 UNORM** | the tone-map output; any scene-referred post beyond the ODT is impossible while this clamps to `[0,1]` | `GraphicsPipeline.cpp:294-295` (`nLDRPFormat`) |
| `m_pTexDisplayTargetScaled[0..2]` / `…Temp[0..1]` | **R10G10B10A2 UNORM** | the sun-shafts working set | `GraphicsPipeline.cpp:289-291`, `:297-298` |
| PostAA `$PrevBackBuffer0/1` | **R16G16B16A16 UNORM** | only if post-AA is to run scene-referred | `PostAA.cpp:627-629`, `:641-642`, `:647-649` |
| Colour chart | 256×16 **R8G8B8A8**, `[0,1]` domain | inadequate as an ODT (8-bit, 16³, clamped) | `ColorGrading.cpp:9`, `IColorGradingCtrl.h:22-24`, `PostEffectsLib.cfi:191` |
| Swapchain | `DXGI_FORMAT_R8G8B8A8_UNORM` | only if HDR output is wanted; the plumbing for `R16G16B16A16_FLOAT` exists at `SwapChain.cpp:59` but the whole cvar is `#if 0`-ed | `SwapChain.cpp:38-72`, `Common/RendererCVars.cpp:1161-1190`, `Common/RenderDisplayContext.h:98`, `:103` |

Only if fog / SVOGI are in scope (both off by default — see (a) item 8):

| Target | Today | Why | Where |
|---|---|---|---|
| `m_pVolFogBufDensityColor` | **R11G11B10F** | fog albedo × density | `VolumetricFog.cpp:246`, `:330` |
| `m_pVolFogBufEmissive` | **R11G11B10F** | the kcd/m² fog emission | `VolumetricFog.cpp:248`, `:332` |
| SVO brick pools (all) | **R8G8B8A8** + the 4.0-ceiling RGBM codec | caps every bounce at 4.0 with 8-bit mantissa | `SceneTree.cpp:939`; `CommonSVO.cfi:142-146`, `:291-298` |
| SVO RSM colour/normal maps | **R8G8B8A8** | no HDR headroom in the sun RSM | `D3D_SVO.cpp:1935`, `:1943`, `:1958`, `:1966` |
| Cloud shadow 3D + shadow map | **R11G11B10F** | only if radiance is ever put in them | `VolumetricClouds.cpp:516`, `:612` |

Formats that are **already adequate** and need no change: the SSR chain (always fp16 —
`nHDRAFormat` cannot degrade, `GraphicsPipeline.cpp:229-241`), the cloud history targets
(`VolumetricClouds.cpp:566-581`), the sky path (`Sky.cpp:41-45`, writing unclamped into the fp16
HDR target), and the probe atlases (BC6UH, `TiledLightVolumes.cpp:80`) — though BC6H is
*unsigned*, so AP1-converted probe content with negative channels would clip, and **every baked
probe must be re-baked after any unit rescale** (§G16).

The cheapest global lever is **`r_HDRTexFormat 2`** (`Common/RendererCVars.cpp:1192-1198`), which
makes `GetHDRFormat(false, true)` return fp16 and so upgrades `HDRTargetPrev`,
`SceneTargetR11G11B10F`, `HDRFinalBloom` and `WaterVolumeRefl` in one move. It does **not** touch
the `nLDRPFormat` targets, the PostAA history, the fog volumes (which hardcode `eTF_R11G11B10F`
rather than going through `GetHDRFormat`), or anything in SVOGI.

### (c) Unknowns

1. **What the ccam's exposure should multiply.** Pre-exposing lights (§C7) misses emissive
   materials, the skybox and forward transparents. Whether to instead pre-expose at the
   tiled-shading write plus three extra sites, or to keep exposure entirely at the tone-map, is a
   design decision this audit cannot settle.
2. **How to reconcile the π asymmetry** (§D9b) with an AP1 scene-referred convention. Both
   options (fold 1/π into the diffuse BRDF, or drop it from `ConvertIlluminanceToLightColor` and
   remove the three manual undos) change the look of every existing scene.
3. **The 100× scale collision at `Common/Renderer.cpp:4032`** — whether it is a bug or an
   intentional compensation could not be determined from the source; no comment addresses it.
4. **The Nishita procedural sky's unit** (§D9c) is undocumented and does not reference
   `RENDERER_LIGHT_UNIT_SCALE`. It cannot be placed on the photometric scale from source alone;
   it would need empirical calibration.
5. *(Resolved during the audit — kept here for the record.)* **Two static flags are free for the
   tone-map technique.** The engine defines exactly seven, `HWSR_SAMPLE0..HWSR_SAMPLE6`
   (`Common/Shaders/Shader.h:570-576`). `CToneMappingStage::Execute` sets SAMPLE1–SAMPLE6
   (`ToneMapping.cpp:79-91`), but `HDRFinalScenePS` only *reads* SAMPLE1 (`HDRPostProcess.cfx:967`),
   SAMPLE3 (`:954`), SAMPLE5 (`:963`) and SAMPLE6 (`:971`), plus SAMPLE4 inside `FilmMapping`
   (`:824`). **SAMPLE2 is set by C++ and read nowhere** — the local vignette rework replaced the
   gate with the `HDRVignetteParams.x` constant (`HDRPostProcess.cfx:927-934`), so the
   `if (bVignettingEnabled)` at `ToneMapping.cpp:84-85` is dead. **SAMPLE0** is used by other
   techniques in the same shader (`:142`, `:774`, `:1461`) but not by `HDRFinalPass`, so it is
   free here too. A ccam ODT branch therefore has SAMPLE0 available immediately, and SAMPLE2
   after removing the dead set.
6. **Whether the RC can produce a float/high-bit-depth LUT texture** for a scene-referred ODT.
   `rc.ini:348-354` `[ColorChart] colorspace=linear,linear` implies raw data, but no float DDS
   chart preset exists in the shipped `rc.ini`; whether one can be added was not investigated.
7. **The `r_HDRSwapChain` `#if 0` block's assumptions.** The TODO
   (`Common/RendererCVars.cpp:1161`, `Common/SwapChain.cpp:40`) says the shader-side sRGB encode
   must go first, but whether the rest of `CSwapChainBackedRenderDisplayContext` (back-buffer
   proxies, `ResolveHighDynamicRangeDisplay`, the DX12 shim's `SetColorSpace1`) is actually
   complete enough to be re-enabled was not verified — nothing exercises it today.
8. **Whether any existing content depends on the `[0,1]` clamp** at `HDRPostProcess.cfx:841/871`
   — e.g. UI drawn through `EFSLIST_AFTER_HDRPOSTPROCESS` (`SceneForward.cpp:1137-1167`) into the
   now-unclamped display target.
9. **Whether the volumetric-fog `×16` range shift** (`VolumeLighting.cfi:19`) was chosen for fp16
   headroom, for the R11G11B10F volumes, or empirically — no comment explains it, so the correct
   value under a rescaled unit system cannot be derived from source.
10. **What the SVO radiance codec should be replaced with.** The 4.0 ceiling
    (`CommonSVO.cfi:142-146`) is baked into an 8-bit pool format (`SceneTree.cpp:939`); whether a
    wider codec, an `R11G11B10F` pool, or an exposure-tracking exponent is the right answer is a
    design decision, and the memory cost of the pools was not measured here.
11. **Whether SMAA_1TX's diagonals-only neighbourhood** (§H17 mechanism 1) is deliberate or a
    long-standing oversight — the edge-adjacent taps are fetched in the TSAA branch only
    (`PostAA.cfx:196-199`), and no comment addresses it. Likewise the `float3 → float` truncation
    of the blend weight at `PostAA.cfx:258-259`.
12. **Whether re-baking every environment probe is acceptable** if the ccam path rescales light
    units. Baked probes are BC6UH on disk with no compensating multiplier
    (`Code/Tools/RC/rc.ini:287`, `:312`; `TiledLightVolumes.cpp:80`), and
    `m_fAdaptedSceneScaleLBuffer` scales the probe *tint* but not the cubemap contents
    (`TiledLightVolumes.cpp:824`, `:842`) — so using it as the pre-exposure hook double-applies to
    probes. Whether to exclude probes from the hook or to compensate in the bake was not resolved.
13. **Whether `PS_HDR_RANGE_ADAPT_MAX`** (`FXConstantDefs.cfi:106`, currently 1.0) is a safe
    shader-side lever for the ~20 forward/transparent sites it already reaches. It is plumbed but
    has never been exercised at a non-unity value in this tree, so its correctness is untested.
14. **Whether the editor's AA mode** (`PostAA.cpp:559-560`, taken from
    `r_AntialiasingModeEditor`: SMAA 1X at the default 1, SMAA 2TX at 3, TSAA at 4) matters for
    ccam work, which is largely editor-driven: temporal behaviour tuned in the viewport matches
    game mode only when both AA cvars name the same mode.
