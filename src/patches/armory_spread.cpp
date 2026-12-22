// armory_spread.cpp
// BZR Open Shim - [SinglePlayer] ArmorySpread (default 0): a unit's pod
// order goes to the nearest armory of its team, not the team's original one.
//
// Stock (GOG 2.2.301): a unit's Get Repair / Get Reload (modes 5/6) runs
// UnitProcess::ChangesState, which takes the team's armory slot
// (Team::GetSlot(team, 3) - ONE object) and sends it
// SetCommand(CMD_GET_REPAIR|CMD_GET_RELOAD, unit) - the pod order. Verified
// in the 1.5 decompilation (00469853 UnitProcess_ChangesState lines 72-98;
// the same shape in the tug process) and in the shipped Redux code: four E8
// calls to GameObject::SetCommand 0x004DBD60 behind `push [x+0x34];
// push 0x0A|0x0B; mov ecx,<slot armory>`. With several armories per team
// only the slot holder - the first one built - ever receives pod orders
// (live report 2026-12-22: "multiple armories and not all of them are
// replenishing like the first one made").
//
// Spread: the four stock SetCommand calls are redirected (RedirectCallTarget,
// each site verified to still target 0x004DBD60) into a wrapper that swaps
// `this` (the slot armory) for the nearest `armory`-labelled building of the
// unit's team when that is clearly closer (policy). Everything else - the
// CanSendRepair/Reload gates, the pod cost, the launch - stays stock on the
// chosen armory. The stock SetCommand entry is never detoured here, so this
// chains freely with the mru non-combat gates. Player and AI teams alike;
// SP only; kill switch OPENSHIM_DISABLE_ARMORY_SPREAD.
//
// Rules: include/armory_spread_policy.h (unit-tested).
#include "armory_spread.h"

#include "armory_spread_policy.h"
#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "shim_log.h"

#include <Windows.h>

#include <cfloat>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            namespace Policy = ArmorySpreadPolicy;

        constexpr char kComponent[] = "armoryspread";
        constexpr char kOptionName[] = "ArmorySpread";
        constexpr char kKillSwitch[] = "OPENSHIM_DISABLE_ARMORY_SPREAD";

        // GameObject / BZR layout (GOG 2.2.301); mirrors
        // daywrecker_defence.cpp and engine_flames.cpp.
        constexpr size_t kObj76FlagsOffset = 0x14;
        constexpr uint32_t kObj76DeadFlag = 0x200;
        constexpr size_t kGameObjectClassLabelOffset = 0x18;
        constexpr size_t kMaxObjects = 4096;

        using FnSetCommandObj = void(__thiscall*)(void* self, int what, void* who);

        // Per-file local helpers (the shim house style; mirrors
        // daywrecker_defence.cpp).
        LONG g_LogBudget = 60;

        void LogBudgeted(const wchar_t* fmt, ...)
        {
            static DWORD s_LastRefill = 0;
            const DWORD now = GetTickCount();
            if (now - s_LastRefill > 10000)
            {
                s_LastRefill = now;
                g_LogBudget = 60;
            }
            if (InterlockedDecrement(&g_LogBudget) < 0)
                return;
            wchar_t buffer[320];
            va_list args;
            va_start(args, fmt);
            _vsnwprintf_s(buffer, _TRUNCATE, fmt, args);
            va_end(args);
            LogShimW(LogLevel::Info, kComponent, L"%ls", buffer);
        }

        bool ReadU32(const void* base, size_t offset, uint32_t& out)
        {
            if (reinterpret_cast<uintptr_t>(base) < 0x10000)
                return false;
            __try
            {
                out = *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(base) + offset);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void* ReadPtr(const void* base, size_t offset)
        {
            uint32_t v = 0;
            return ReadU32(base, offset, v) ? reinterpret_cast<void*>(static_cast<uintptr_t>(v)) : nullptr;
        }

        FnSetCommandObj g_OrigSetCommandObj = nullptr;
        uint32_t g_ObjectListGlobal = 0;
        bool g_Enabled = false;
        int g_Installed = 0;

        size_t SnapshotObjects(void** out, size_t capacity)
        {
            if (!g_ObjectListGlobal)
                return 0;
            size_t count = 0;
            __try
            {
                const uint8_t* vec = *reinterpret_cast<uint8_t* const*>(g_ObjectListGlobal);
                if (!vec)
                    return 0;
                void* const* first = *reinterpret_cast<void* const* const*>(vec);
                void* const* last = *reinterpret_cast<void* const* const*>(vec + 4);
                if (!first || last < first)
                    return 0;
                const size_t available = static_cast<size_t>(last - first);
                if (available > kMaxObjects)
                    return 0;
                for (size_t i = 0; i < available && count < capacity; ++i)
                {
                    if (first[i])
                        out[count++] = first[i];
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return 0;
            }
            return count;
        }

        bool LabelOf(void* obj, char* out, size_t outSize)
        {
            if (out && outSize)
                out[0] = '\0';
            if (!obj || !out || outSize == 0)
                return false;
            __try
            {
                void* classSub = reinterpret_cast<uint8_t*>(obj) + kGameObjectClassSubObjOffset;
                auto** vtbl = *reinterpret_cast<void***>(classSub);
                if (!vtbl)
                    return false;
                using ClassGetter = void*(__thiscall*)(void*);
                void* klass = reinterpret_cast<ClassGetter>(vtbl[0])(classSub);
                if (!klass)
                    return false;
                const char* label = *reinterpret_cast<const char* const*>(
                    reinterpret_cast<uint8_t*>(klass) + kGameObjectClassLabelOffset);
                if (!label)
                    return false;
                strcpy_s(out, outSize, label);
                return out[0] != '\0';
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool IsDead(void* obj)
        {
            void* obj76 = ReadPtr(obj, kGameObjectObjOffset);
            uint32_t flags = 0;
            return !ReadU32(obj76, kObj76FlagsOffset, flags) || (flags & kObj76DeadFlag);
        }

        uint32_t HandleOf(void* obj)
        {
            int handle = 0;
            return TryGetGameObjectHandleValue(obj, handle) ? static_cast<uint32_t>(handle) : 0;
        }

        // The armory to use for the pod order: the nearest armory-labelled
        // building of the unit's team when it is clearly closer than the
        // stock (slot) one; the stock armory otherwise.
        void* ChooseArmory(void* stockArmory, void* unit)
        {
            if (!stockArmory || !unit)
                return stockArmory;
            __try
            {
                uint32_t unitTeam = 0;
                if (!ReadU32(unit, kGameObjectActualTeamOffset, unitTeam) || unitTeam == 0)
                    return stockArmory;
                float u[3];
                float stock[3];
                if (!TryGetGameObjectWorldPosition(unit, u) || !TryGetGameObjectWorldPosition(stockArmory, stock))
                    return stockArmory;
                const float sdx = stock[0] - u[0];
                const float sdz = stock[2] - u[2];
                const float stockD2 = sdx * sdx + sdz * sdz;

                static void* objects[kMaxObjects];
                const size_t n = SnapshotObjects(objects, kMaxObjects);
                if (n == 0)
                    return stockArmory;

                void* best = nullptr;
                float bestD2 = FLT_MAX;
                for (size_t i = 0; i < n; ++i)
                {
                    void* obj = objects[i];
                    if (!obj || obj == stockArmory)
                        continue;
                    if (IsDead(obj))
                        continue;
                    uint32_t team = 0;
                    if (!ReadU32(obj, kGameObjectActualTeamOffset, team) || team != unitTeam)
                        continue;
                    char label[32];
                    if (!LabelOf(obj, label, sizeof(label)) || !Policy::LabelIsArmory(label))
                        continue;
                    float pos[3];
                    if (!TryGetGameObjectWorldPosition(obj, pos))
                        continue;
                    const float dx = pos[0] - u[0];
                    const float dz = pos[2] - u[2];
                    const float d2 = dx * dx + dz * dz;
                    if (d2 < bestD2)
                    {
                        bestD2 = d2;
                        best = obj;
                    }
                }
                if (best && Policy::BetterArmory(bestD2, stockD2))
                {
                    LogBudgeted(L"[ARMSPREAD] pod order unit=0x%08X armory 0x%08X -> 0x%08X (%.0f m -> %.0f m)\n",
                                HandleOf(unit), HandleOf(stockArmory), HandleOf(best),
                                static_cast<double>(sqrtf(stockD2)), static_cast<double>(sqrtf(bestD2)));
                    return best;
                }
                return stockArmory;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return stockArmory;
            }
        }

        // Replacement for the four stock SetCommand(slotArmory, 10|11, unit)
        // calls: same signature as the callee (thiscall = ecx + 2 stack args,
        // MSVC __fastcall matches it), passes through untouched when the
        // option is off, the call is not a pod order, or no better armory
        // exists.
        void __fastcall PodCallSpread(void* self, void* /*edx*/, int what, void* who)
        {
            if (g_Enabled && Policy::IsPodOrder(what) && IsSinglePlayerSession())
            {
                void* const chosen = ChooseArmory(self, who);
                if (chosen != self)
                    self = chosen;
            }
            g_OrigSetCommandObj(self, what, who);
            }
        }

        void InitializeArmorySpread()
    {
        bool value = false;
        g_Enabled = TryGetUserConfigBool(kUserConfigSinglePlayerSection, kOptionName, value) && value;
        if (GetEnvironmentVariableA(kKillSwitch, nullptr, 0) != 0)
            g_Enabled = false;

        uint32_t setCommandObjAddress = 0;
        static const HookEngine::EngineRow kSetCommandRows[] = {
            {"GameObjectSetCommandObj", &setCommandObjAddress},
        };
        if (!HookEngine::BindEngineRows("ArmorySpread", kSetCommandRows))
            setCommandObjAddress = 0;
        g_OrigSetCommandObj = reinterpret_cast<FnSetCommandObj>(
            static_cast<uintptr_t>(setCommandObjAddress));
        g_ObjectListGlobal = HookEngine::ResolveNamedAddress("GameObject::objectList");
        if (!g_OrigSetCommandObj || !g_ObjectListGlobal)
        {
            LogShimA(LogLevel::Warn, kComponent,
                     "[ARMSPREAD] stands down: SetCommand 0x%08X objectList 0x%08X",
                     static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_OrigSetCommandObj)),
                     g_ObjectListGlobal);
            return;
        }
        int redirected = 0;
        const uint32_t target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_OrigSetCommandObj));
        const uint32_t siteA = HookEngine::ResolveNamedAddress("ArmorySpread::PodCallA");
        const uint32_t siteB = HookEngine::ResolveNamedAddress("ArmorySpread::PodCallB");
        const uint32_t siteC = HookEngine::ResolveNamedAddress("ArmorySpread::PodCallC");
        const uint32_t siteD = HookEngine::ResolveNamedAddress("ArmorySpread::PodCallD");
        const uint32_t sites[4] = {siteA, siteB, siteC, siteD};
        for (const uint32_t site : sites)
        {
            if (site == 0)
                continue;
            if (RedirectCallTarget(site, target, reinterpret_cast<uintptr_t>(&PodCallSpread)))
                ++redirected;
        }
        g_Installed = redirected;
        LogShimA(redirected > 0 ? LogLevel::Info : LogLevel::Warn, kComponent,
                 "[ARMSPREAD] %s: pod calls redirected at %d/4 sites; option %s - pod orders go to the "
                 "nearest armory of the unit's team",
                 redirected > 0 ? "installed" : "stands down", redirected, g_Enabled ? "on" : "off");
        }
    }

    void InitializeArmorySpread()
    {
        Hooks::InitializeArmorySpread();
    }
}
