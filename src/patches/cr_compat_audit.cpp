// cr_compat_audit.cpp
// BZR Open Shim - boot-time audit: are Campaign Reimagined's remaster
// requirements (terrain, liquid and weather effects) satisfied under the
// renderer the player chose?
//
// CR's own page says: "The remastered art loads inside Campaign Reimagined and
// its co-op maps. Terrain, liquid and weather effects need DX11 with the
// Enhanced renderer profile." OpenShim's Renderer = Vulkan (DXVK) is NOT a
// second graphics API: the startup seam maps it to the game's DirectX 11
// render system and DXVK (d3d11.dll/dxgi.dll beside the exe) translates the
// D3D11 calls to Vulkan. So the requirement holds under Vulkan (DXVK) exactly
// as on system Direct3D 11 - provided the effective profile is Enhanced, the
// HD terrain payload is present and the CR content folder is mounted.
//
// This module logs one [CRCOMPAT] audit block when the backend observation has
// settled, and names every CR-required piece that is off (with the Options
// row that turns it on), so a Vulkan session can be checked from
// logs\openshim.log without a capture.
//
// No kill switch: logging only, once per process.

#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "openshim_assets.h"
#include "global_cr_assets.h"
#include "render_profile_runtime.h"
#include "patcher.h"
#include "shim_log.h"

#include <windows.h>

#include <filesystem>
#include <string>
#include <wchar.h>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            bool g_AuditLogged = false;

            const char* ProfileAbiName(uint32_t abi)
            {
                switch (abi)
                {
                case RenderProfiles::Abi::kProfileRetro: return "Retro";
                case RenderProfiles::Abi::kProfileRedux: return "Redux";
                case RenderProfiles::Abi::kProfileEnhanced: return "Enhanced";
                default: return "Unknown";
                }
            }

            const char* RenderSystemName(int rs)
            {
                switch (rs)
                {
                case 1: return "Direct3D11";
                case 2: return "Direct3D9";
                case 3: return "OpenGL";
                case 4: return "other";
                default: return "unknown";
                }
            }

            // The loaded d3d11.dll: the game-folder copy is the DXVK pair, a
            // System32 copy is the native Direct3D 11 runtime.
            struct D3d11Module
            {
                std::wstring path;
                bool inGameDir = false;
            };

            D3d11Module DescribeD3d11Module()
            {
                D3d11Module info;
                HMODULE module = GetModuleHandleW(L"d3d11.dll");
                if (!module)
                    return info;
                wchar_t buffer[MAX_PATH * 2] = {};
                const DWORD length = GetModuleFileNameW(module, buffer, static_cast<DWORD>(sizeof(buffer) / sizeof(buffer[0])));
                if (length == 0 || length >= sizeof(buffer) / sizeof(buffer[0]))
                    return info;
                info.path.assign(buffer, buffer + length);
                const std::filesystem::path gameDir = GetMainModuleDirectory();
                if (!gameDir.empty())
                {
                    std::error_code error;
                    const std::filesystem::path moduleDir =
                        std::filesystem::path(info.path).parent_path().lexically_normal();
                    const std::filesystem::path gameNorm = gameDir.lexically_normal();
                    info.inGameDir = _wcsicmp(moduleDir.c_str(), gameNorm.c_str()) == 0;
                }
                return info;
            }

            bool IniBool(const char* section, const char* key, bool fallback)
            {
                bool value = fallback;
                if (TryGetUserConfigBool(section, key, value))
                    return value;
                return fallback;
            }
        }

        // Called from the retry pass and from the per-frame deferred scene
        // mutations; logs exactly once, when the render system and the backend
        // observation have settled.
        void ReportCrCompatAuditIfReady()
        {
            if (g_AuditLogged)
                return;
            const int renderSystem = RenderProfiles::IdentifyActiveRenderSystem();
            if (renderSystem != 1 && renderSystem != 2)
                return;  // 0 = Ogre not up yet, 3/4 = not the two known systems, -1 = retry
            if (renderSystem == 1 &&
                RenderProfiles::Exports::GetActiveBackend() !=
                    static_cast<uint32_t>(RenderProfiles::ActiveBackend::DX11))
            {
                return;  // DX11 render system up, backend observation not published yet
            }
            g_AuditLogged = true;

            std::string rendererOption;
            TryGetUserConfigString("Graphics", "Renderer", rendererOption);
            if (rendererOption.empty())
                rendererOption = "Auto";
            std::string renderProfileOption;
            TryGetUserConfigString("Graphics", "RenderProfile", renderProfileOption);
            if (renderProfileOption.empty())
                renderProfileOption = "Redux";

            const uint32_t userProfile = RenderProfiles::Exports::GetUserRenderProfile();
            const uint32_t effectiveProfile = RenderProfiles::Exports::GetEffectiveRenderProfile();
            const D3d11Module d3d11 = DescribeD3d11Module();
            const Assets::AssetCapabilities caps = Assets::GetAssetCapabilities();
            const bool hdTerrain = IniBool("Terrain", "TerrainHdEnabled", false);
            const bool tessellation = IniBool("Terrain", "TerrainMicroRelief", false);
            const bool globalCrAssets = IsGlobalCrAssetsEnabled();
            const std::string crRoot = CrRootDirNarrow();
            const bool crScripts = AreSkirmishScriptsServed();

            const bool dx11Path = renderSystem == 1;
            const bool dxvk = dx11Path && d3d11.inGameDir;
            const char* apiName = dx11Path ? (dxvk ? "Vulkan (DXVK)" : "Direct3D 11 (system)") : "Direct3D 9";

            Log(L"[CRCOMPAT] audit: renderer.option=%hs renderer.profile.option=%hs api=%hs renderSystem=%hs "
                L"profile.user=%hs profile.effective=%hs enhancedResources=%hs hdTerrain=%hs(asset=%hs) "
                L"terrainTessellation=%hs globalCrAssets=%hs crScripts=%hs crRoot=\"%hs\"\n",
                rendererOption.c_str(), renderProfileOption.c_str(), apiName, RenderSystemName(renderSystem),
                ProfileAbiName(userProfile), ProfileAbiName(effectiveProfile), caps.enhancedResources ? "yes" : "no",
                hdTerrain ? "on" : "off", caps.terrainHd ? "yes" : "no", tessellation ? "on" : "off",
                globalCrAssets ? "on" : "off", crScripts ? "on" : "off", crRoot.c_str());

            // ---- verdict: CR's own requirement (DX11 + Enhanced profile) ----
            if (!dx11Path)
            {
                Log(L"[CRCOMPAT] warn: CR remaster terrain/liquid/weather need the DirectX 11 render system; the "
                    L"active render system is %hs. Pick Renderer = DirectX 11 or Vulkan (DXVK) on Options > OpenShim "
                    L"> Video.\n",
                    RenderSystemName(renderSystem));
            }
            else if (effectiveProfile != RenderProfiles::Abi::kProfileEnhanced)
            {
                Log(L"[CRCOMPAT] warn: CR remaster terrain/liquid/weather need Render Profile = Enhanced (effective "
                    L"is %hs). Set Render Profile = Enhanced on Options > OpenShim > Video.\n",
                    ProfileAbiName(effectiveProfile));
            }
            else
            {
                Log(L"[CRCOMPAT] ok: CR remaster requirements met - %hs serves the DirectX 11 render system and the "
                    L"Enhanced render profile is active%s.\n",
                    apiName,
                    dxvk ? L" (DXVK translates the game's DirectX 11 calls to Vulkan; it counts as DX11 for the "
                           L"Enhanced profile and the DX11 rows)"
                         : L"");
            }

            // ---- notes: CR-recommended pieces of the Enhanced visual set ----
            if (!hdTerrain)
                Log(L"[CRCOMPAT] note: HD Terrain Tiles is Off - CR's HD ground tiles (cr_terrain_hd.json) stay "
                    L"unused. Turn on HD Terrain Tiles on Options > OpenShim > Video.\n");
            else if (!caps.terrainHd)
                Log(L"[CRCOMPAT] note: HD Terrain Tiles is On but no HD terrain payload was detected "
                    L"(problem=%hs).\n",
                    caps.problem.empty() ? "none" : caps.problem.c_str());
            if (!tessellation)
                Log(L"[CRCOMPAT] note: Terrain Tessellation is Off - CR recommends enabling it on a strong GPU "
                    L"(Options > OpenShim > Experimental > Terrain Tessellation; restart).\n");
            if (!caps.enhancedResources)
                Log(L"[CRCOMPAT] note: the Enhanced renderer resource set was not detected - the Enhanced profile "
                    L"cannot engage without it.\n");
            if (!globalCrAssets)
                Log(L"[CRCOMPAT] note: Global CR Assets is Off - the remaster art loads only inside CR Campaign "
                    L"Reimagined and its co-op maps (turn on Global CR Assets to load it everywhere).\n");
            if (!crRoot.empty())
            {
                const std::filesystem::path manifest =
                    std::filesystem::path(crRoot) / "cr_terrain_hd.json";
                std::error_code error;
                const bool manifestPresent = std::filesystem::exists(manifest, error) && !error;
                Log(L"[CRCOMPAT] CR content: root=\"%hs\" hdTerrainManifest=%hs\n", crRoot.c_str(),
                    manifestPresent ? "present" : "missing");
            }
        }
    }
}
