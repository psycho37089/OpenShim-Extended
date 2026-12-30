// ogre_frustum_fast.cpp
// BZR Open Shim - Ogre frustum AABB test fast path (perf item 1).
//
// Stock (Ogre 1.10.12, TimeDateStamp 0x5866BF6A, OgreMain base 0x10000000):
//   bool Frustum::isVisible(const AxisAlignedBox& bound, FrustumPlane* culledBy)
//   at 0x1018C540 (thiscall, ret 8). Body:
//     e = bound.mExtent [bound+0x18]: 0 (null) -> false, 2 (infinite) -> true
//     call [this->vtable + 0x114] (Frustum::updateFrustumPlanes, thiscall no args)
//     centre = (max + min) * 0.5 per axis, halfSize = getHalfSize() 0x10026FDA
//     for plane 0..5 (Plane at this+0x118 + plane*16: normal x,y,z, d):
//       plane 1 (FRUSTUM_PLANE_FAR) skipped when mFarDist [this+0xFC] == 0 or NaN
//       Plane::getSide(centre, halfSize) 0x102F02A0 ->
//         Plane::distance 0x102F01A0 (dot + d, returned through the FPU as double)
//         R = (|ny*hy| + |nx*hx|) + |nz*hz| ; dist < -R -> NEGATIVE_SIDE
//       NEGATIVE_SIDE -> *culledBy = plane, return false
//     return true
//
// Fast path: same semantics and the same float operation order (bit-identical
// results), but the 6 x (getSide + distance) call/return pairs and the FPU
// round-trips are inlined SSE scalar math, and centre/halfSize are computed
// without the getHalfSize call. Single inline detour, whole body replaced
// (patchLen 6 = push ebp; mov ebp,esp; sub esp,18h); the trampoline is unused.
//
// Kill switch: OPENSHIM_DISABLE_OGRE_FRUSTUM_FAST=1.
#include "ogre_frustum_fast.h"

#include "bzr_options_ui.h"
#include "shim_log.h"

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <cmath>

namespace BZROpenShim
{
    namespace
    {
        constexpr char kComponent[] = "ogre-scene";

        constexpr uint32_t kIsVisibleRva = 0x18C540;  // 0x1018C540 - image base 0x10000000
        // push ebp; mov ebp,esp; sub esp,18h; push esi; mov esi,[ebp+8]; push edi;
        // mov edi,ecx; mov eax,[esi+18h]
        static const uint8_t kPrologue[16] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x18, 0x56, 0x8B,
                                               0x75, 0x08, 0x57, 0x8B, 0xF9, 0x8B, 0x46, 0x18 };
        constexpr size_t kPatchLen = 6;  // whole instructions up to 0x1018C546

        constexpr uint32_t kBoxExtentOffset = 0x18;         // AxisAlignedBox::mExtent
        constexpr uint32_t kFrustumPlanesOffset = 0x118;    // Plane mFrustumPlanes[6], stride 16
        constexpr uint32_t kFarDistOffset = 0xFC;           // Frustum::mFarDist
        constexpr uint32_t kUpdateFrustumPlanesSlot = 0x114;  // vtable byte offset

        using FnUpdateFrustumPlanes = void(__thiscall*)(void* self);

        bool g_Installed = false;
        uint64_t g_Calls = 0;

        // Frustum::isVisible(const AxisAlignedBox&, FrustumPlane*) — thiscall, ret 8:
        // ecx = this (Frustum/Camera), [esp+4] = &bound, [esp+8] = culledBy.
        bool __fastcall FastIsVisible(void* self, void* /*edx*/, const void* bound, int* culledBy)
        {
            ++g_Calls;
            const uint8_t* const b = static_cast<const uint8_t*>(bound);
            uint32_t extent = 0;
            std::memcpy(&extent, b + kBoxExtentOffset, sizeof(extent));
            if (extent == 0)
                return false;
            if (extent == 2)
                return true;

            const uint8_t* const s = static_cast<const uint8_t*>(self);
            // Lazy plane update first, exactly as the stock body does.
            uintptr_t vtable = 0;
            std::memcpy(&vtable, s, sizeof(vtable));
            FnUpdateFrustumPlanes update = nullptr;
            std::memcpy(&update, reinterpret_cast<const void*>(vtable + kUpdateFrustumPlanesSlot), sizeof(update));
            if (update != nullptr)
                update(self);

            float mn[3];
            float mx[3];
            std::memcpy(mn, b, sizeof(mn));
            std::memcpy(mx, b + 12, sizeof(mx));
            const float cx = (mx[0] + mn[0]) * 0.5f;
            const float cy = (mx[1] + mn[1]) * 0.5f;
            const float cz = (mx[2] + mn[2]) * 0.5f;
            const float hx = (mx[0] - mn[0]) * 0.5f;
            const float hy = (mx[1] - mn[1]) * 0.5f;
            const float hz = (mx[2] - mn[2]) * 0.5f;
            float farDist = 0.0f;
            std::memcpy(&farDist, s + kFarDistOffset, sizeof(farDist));

            for (int i = 0; i < 6; ++i)
            {
                if (i == 1 && (farDist == 0.0f || farDist != farDist))
                    continue;  // infinite far plane: plane 1 is not tested
                float p[4];
                std::memcpy(p, s + kFrustumPlanesOffset + static_cast<uint32_t>(i) * 16u, sizeof(p));
                // Same order as Plane::distance: ((ny*cy + nx*cx) + nz*cz) + d.
                float dist = p[1] * cy;
                dist = dist + p[0] * cx;
                dist = dist + p[2] * cz;
                dist = dist + p[3];
                // Same order as Plane::getSide: (|ny*hy| + |nx*hx|) + |nz*hz|.
                float e = std::fabs(p[1] * hy);
                e = e + std::fabs(p[0] * hx);
                e = e + std::fabs(p[2] * hz);
                if (dist < -e)
                {
                    if (culledBy != nullptr)
                        *culledBy = i;
                    return false;
                }
            }
            return true;
        }
    }

    uint64_t OgreFrustumFastCallCount()
    {
        return g_Calls;
    }

    void InstallOgreFrustumFastIfPossible()
    {
        if (g_Installed)
            return;
        if (EnvFlagEnabled("OPENSHIM_DISABLE_OGRE_FRUSTUM_FAST"))
        {
            g_Installed = true;
            LogShimA(LogLevel::Info, kComponent, "[OGRE SHAVE] frustum fast path disabled by environment");
            return;
        }
        HMODULE ogre = GetModuleHandleW(L"OgreMain.dll");
        if (!ogre)
            return;  // OgreMain not loaded yet; retried by the deferred hooks
        const uintptr_t target = reinterpret_cast<uintptr_t>(ogre) + kIsVisibleRva;
        if (!ExpectedBytesMatchAt(target, kPrologue, sizeof(kPrologue)))
        {
            g_Installed = true;
            LogShimA(LogLevel::Warn, kComponent,
                     "[OGRE SHAVE] frustum fast path: Frustum::isVisible prologue does not match at 0x%08X; left stock",
                     static_cast<uint32_t>(target));
            return;
        }
        static InlineDetour32 detour = {};
        if (!InstallInlineDetour32(detour, target, reinterpret_cast<void*>(&FastIsVisible), kPatchLen, kPrologue,
                                   kPatchLen))
        {
            g_Installed = true;
            LogShimA(LogLevel::Warn, kComponent,
                     "[OGRE SHAVE] frustum fast path: detour failed at 0x%08X; left stock",
                     static_cast<uint32_t>(target));
            return;
        }
        g_Installed = true;
        LogShimA(LogLevel::Info, kComponent,
                 "[OGRE SHAVE] frustum fast path installed at 0x%08X (Frustum::isVisible AABB test inlined)", 
                 static_cast<uint32_t>(target));
    }
}
