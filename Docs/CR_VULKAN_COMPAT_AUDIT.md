# Campaign Reimagined under Renderer = Vulkan (DXVK): compatibility audit

Scope: the Campaign Reimagined workshop item (Open Community Patch + Campaign
Reimagined, content `3686673790`) run with OpenShim `[Graphics] Renderer =
Vulkan`. Question: do the CR remaster features that CR's own page marks as
needing "DX11 with the Enhanced renderer profile" work under the Vulkan option,
and are all CR options available?

## 1. What "Vulkan" is in OpenShim

`Renderer = Vulkan` is **not** a second graphics API in the shim. The startup
backend seam (`src/engine/startup_backend_seam.cpp`) parses `vulkan`/`dxvk` into
`RendererBackend::DX11` plus a token, then renames the DXVK pair
(`d3d11.dll`/`dxgi.dll`, shipped as `*.dxvk-off`) into the game folder
(`ReconcileDxvkFiles`, `openshim\vulkan.managed` marker). The game therefore
runs its **DirectX 11 render system** (`RenderSystem_Direct3D11.dll`, Ogre
`Direct3D11 Rendering Subsystem`) exactly as with `Renderer = DX11`, and DXVK
(DXVK 3.2.1 x86 on this install, up to D3D11 feature level 12_1, tessellation
and compute shaders supported) translates the D3D11 calls to Vulkan.

Consequences the audit leans on:

- The render system Ogre reports is `Direct3D11 Rendering Subsystem`.
  `RenderProfiles::IdentifyActiveRenderSystem()` returns 1 (DX11).
- The render-profile resolver resolves `RenderProfile = Enhanced` to
  `profile.effective = Enhanced` with every Enhanced capability set, because the
  capability mask is computed from the detected backend (DX11), not from the
  Renderer string.
- Every "DX11 only" / "DX11 Enhanced only" row is available: the options-UI
  gate `ShimSettingUnavailableReason` only stands rows down on
  `IdentifyActiveRenderSystem() == 2` (Direct3D 9) or when the Enhanced
  renderer resource set is missing. The `DX11` rows do not read the Renderer
  option text.
- DXVK provides the D3D11 interfaces the Enhanced pipeline uses: SM4 programs
  compiled by `D3DCompile` (the shim's `openshim\renderer\enhanced` HLSL and
  CR's `CR_*-sm4.hlsl`), hull/domain tessellation (Terrain Tessellation, with
  the `cs_5_0` relief bake), FP16 HDR render targets, depth-as-SRV (SSAO /
  refraction / scene depth), MRT, MSAA, BC7/DDS textures.

## 2. What Campaign Reimagined does and how it decides

CR's Lua (`CRSkirmish.lua`, `aiCore.lua`, `aiNative.lua`, `CRSurfaceEffects.lua`,
`CRWorldArt.lua`, `CRWeather*.lua`, `CRFoliageWind.lua`, `Environment.lua`,
`PersistentConfig.lua`, ...) runs inside the game's Lua with the **EXU** helper
(`exu.dll` in the CR content folder, which binds to OpenShim's SDK exports).

- **Profile detection**: CR asks `exu.GetEffectiveRenderProfile` (OpenShim
  export `OpenShimGetEffectiveRenderProfile`). With `RenderProfile = Enhanced`
  under `Renderer = Vulkan` this returns Enhanced (3) - the "Enhanced feature"
  branches in `CRSurfaceEffects.lua` (reactive surfaces, rain/wetness passes),
  `CRWorldArt.lua` (pass colours / IBL), the weather systems and the
  PersistentConfig "Lighting Mode" mapping all take the Enhanced path.
- **Shaders**: CR ships SM4 (DX11) and SM3 (DX9) programs side by side
  (`*-sm4.hlsl` are `ps_4_0`/`vs_4_0` only: no SM5-only constructs, only
  `clip`/`discard`). The Ogre D3D11 program manager skips the `vs_3_0`/`ps_3_0`
  entries at parse time ("Invalid target for D3D11 shader ... - 'vs_3_0'",
  expected in DX11 on every renderer) and loads the SM4 ones. Ogre's DX11
  material compatibility layer logs `[DX11COMPAT] ... unsupported custom
  programs ... action=skip` for CR materials - that means it leaves those
  materials alone (they use their own CR shaders); it is not an error.
- **Terrain HD**: CR ships `cr_terrain_hd.json` (schema
  `bzr-openshim-terrain-hd-v2`, 9 per-world detail-atlas materials: MN, VE, MA,
  IO, EU, TI, AC, GA, EL). OpenShim's terrain-HD loader resolves it
  automatically (`[TERRAIN-HD] manifest resolved ... cr_terrain_hd.json`,
  `manifest loaded ... materials=9`, `initialized ... native=1`) whenever
  `[Terrain] TerrainHdEnabled = 1`.
- **Weather / liquid / sky**: `CRWeather.lua` + per-world presets
  (`CRMoonWeather`, `CRTitanWeather`, `CRVenusWeather`, `CRMarsWeather`,
  `CRIoWeather`, `CRStorm18`, ...) drive Ogre particle templates and material
  pass parameters; skies are CR SM4 programs (`CR_skydome`, `CR_marssky`, ...).
  All are backend-agnostic Ogre/D3D11 work.
- **HUD / overlays**: EXU overlays with `CR_UI`, `CR_OverlayFont`,
  `CR_Intel_*` materials (SM4 / shader-backed atlas) - ordinary D3D11 draws.
- **exu.dll start-up note**: `ExtraUtilities: refusing to patch because
  expected bytes do not match at 00601C92 (len=6)` is the turbo site OpenShim
  already hooks (`global_turbo.cpp`); EXU stands down for that one patch by
  design. Not a Vulkan issue.

## 3. Live evidence: session 1.1.0.173, Renderer = Vulkan, RenderProfile = Enhanced

From `logs\openshim.log` and `logs\BZOgreLogfile.log` (2026-12-25 00:01 local):

```
[RENDER] transport: Ogre.cfg 'Render System=' 'Direct3D11 Rendering Subsystem' -> 'Direct3D11 Rendering Subsystem'
[RENDER] backend.boot: requested=DX11 source=persistent transport=written
[RENDER] backend.requested=DX11 backend.effective=DX11
[RENDER] profile.user=Enhanced profile.content=Inherit profile.effective=Enhanced profile.source=user
[RENDER] enhanced.supported=yes resources.compatible=yes capabilities=0x000001FF
[RENDER] enhanced.sharpening=yes enhanced.linearLighting=yes enhanced.pssm=yes enhanced.lightSelection=yes
[assets] ... enhancedResources=1 terrainHd=1
[terrain-hd] manifest loaded ...\3686673790\cr_terrain_hd.json materials=9
[terrain-hd] initialized ... native=1 proxy=0 stockFallback=enabled
[terrain-proxy] active render system Direct3D11 confirmed; terrain proxy enabled
[global-cr-assets] GlobalCrAssets=off, skirmish scripts=on (root=...\3686673790 ...)
```

DXVK active: `Battlezone98Redux_dxgi.log` -> `DXVK: 3.2.1`, device `AMD Radeon
RX 6900 XT (AMD proprietary driver 2.0.353)`; `openshim\vulkan.managed` fresh.

Same lines on a system-DX11 boot read identically except `api` = system
Direct3D 11; DXVK is a drop-in for the renderer side.

## 4. Gaps found and fixed (1.1.0.174)

1. `ogre_render_profile.cpp` `ParseBackendText` did not know `vulkan`/`dxvk`
   (the startup seam does). The plugin-side requested-backend state now maps
   them to DX11 like the seam, so every reader of that state agrees.
2. Options wording: the Renderer row description said the Enhanced profile and
   the DX11 rows "need DirectX 11" and left Vulkan's standing implicit; the
   Render Profile row said nothing about it. Both now state that Vulkan (DXVK)
   serves the DirectX 11 render system, so the Enhanced profile and the DX11
   rows apply there too (and therefore CR's terrain/liquid/weather effects).
3. New boot audit (`src/patches/cr_compat_audit.cpp`): one `[CRCOMPAT]` block
   per boot, logged once the render system and backend observation settle:
   - `[CRCOMPAT] audit: renderer.option=... api=Vulkan (DXVK)|Direct3D 11
     (system)|Direct3D 9 renderSystem=... profile.user=... profile.effective=...
     enhancedResources=yes|no hdTerrain=on|off(asset=yes|no)
     terrainTessellation=on|off globalCrAssets=on|off crScripts=on|off
     crRoot="..."`
   - verdict: `[CRCOMPAT] ok:` when the DirectX 11 render system serves the
     process and the effective profile is Enhanced - with a parenthetical for
     DXVK ("counts as DX11 for the Enhanced profile and the DX11 rows");
     otherwise a warn naming the Options row to change.
   - notes for CR-recommended pieces that are off: HD Terrain Tiles,
     Terrain Tessellation (row lives on Options > OpenShim > Experimental),
     Enhanced renderer resources missing, Global CR Assets off (remaster art
     then loads only inside CR maps).
   - `[CRCOMPAT] CR content: root="..." hdTerrainManifest=present|missing`.

## 5. Checklist for "every CR option working under Vulkan" (this install)

| Piece | Where | State after audit |
|---|---|---|
| Renderer | Options > OpenShim > Video > Renderer | `Vulkan` (DXVK active) - fine |
| Render Profile | Options > OpenShim > Video > Render Profile | `Enhanced` - fine (effective=Enhanced) |
| HD Terrain Tiles | Options > OpenShim > Video | On (`TerrainHdEnabled=1`) - fine |
| Terrain Tessellation | Options > OpenShim > Experimental | **Off** in the ini; CR recommends it on a strong GPU - turn on, restart |
| Global CR Assets | Options > OpenShim > Effects | Off by design (CR page: remaster art loads inside CR maps); turn on to load it everywhere |
| DX11 FXAA / Refraction / SSAO / Cinematic Look / HDR & Bloom / Local Lights | Options > OpenShim > Video / Screen FX | Optional OpenShim extras, off by default; all available under Vulkan |

## 6. Known caveat that is NOT a CR compatibility issue

The DXVK/Vulkan **shell** crash (heap corruption / 0xC0000005 raised on the AMD
Vulkan driver thread inside the menu shell, ~85% of launches, missions stable;
see `references/dxvk-vulkan.md` in the skill) is independent of CR and of the
Enhanced pipeline; a crashed boot is relaunched. CR missions under Vulkan are
stable.
