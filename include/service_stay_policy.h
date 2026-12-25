// service_stay_policy.h
// BZR Open Shim - service stay (1.1.0.189, user ask 2026-12-25): a mobile unit
// standing in range of its team's supply depot or hangar (repair depot) is
// refilled by the depot every tick - it STAYS there until fully filled (hull
// and ammo both at max), then resumes the order it was pulled off. Deployed
// craft (turrets, howitzers, turret tanks) are excluded by the caller: they
// never walk and never stay.
//
// Shipped numbers (ReduxAssets/base/bbsupp.odf [SupplyDepotClass] supplyRange
// = 50.0, supplyDelay = 1.0, supplyAmount = 50; bbshang.odf [RepairDepotClass]
// repairRange = 50.0, repairDelay = 1.0, repairAmount = 50).
#pragma once

namespace BZROpenShim
{
    namespace ServiceStayPolicy
    {
        constexpr float kDepotRange = 50.0f;              // m: supplyRange / repairRange
        constexpr float kFullEps = 0.5f;                  // hull point: "at max"
        constexpr unsigned long long kNoGainGiveUpMs = 20000ull;  // no refill progress this long -> let it leave
        constexpr unsigned long long kMaxStayMs = 60000ull;       // longest hold even while refilling
        constexpr unsigned long long kGiveUpCooldownMs = 60000ull; // no new hold right after a give-up

        inline bool NeedsRepair(float health, float maxHealth)
        {
            return maxHealth > 0.0f && health < maxHealth - kFullEps;
        }

        inline bool NeedsReload(int ammo, int maxAmmo)
        {
            return maxAmmo > 0 && ammo < maxAmmo;
        }

        inline bool FullyFilled(float health, float maxHealth, int ammo, int maxAmmo)
        {
            return !NeedsRepair(health, maxHealth) && !NeedsReload(ammo, maxAmmo);
        }

        // Horizontal reach of a depot (the engine's own range check is 3D; the
        // unit stands at the depot's ground height, so XZ is the same circle).
        inline bool InRange(float ax, float az, float bx, float bz, float range = kDepotRange)
        {
            const float dx = ax - bx;
            const float dz = az - bz;
            return dx * dx + dz * dz <= range * range;
        }

        // Give the hold up: no refill progress for kNoGainGiveUpMs (another unit
        // is being served, or this depot cannot fill this need), or the hold
        // ran kMaxStayMs (a big hull takes many supplyAmount ticks).
        inline bool StayGaveUp(unsigned long long now, unsigned long long staySinceMs,
                               unsigned long long lastGainMs)
        {
            if (staySinceMs == 0)
                return false;
            if (now < staySinceMs || now < lastGainMs)
                return false;
            return (now - staySinceMs) >= kMaxStayMs || (now - lastGainMs) >= kNoGainGiveUpMs;
        }

        // A unit that just gave up a hold is not re-held during the cooldown.
        inline bool StayBlocked(unsigned long long now, unsigned long long blockedUntilMs)
        {
            return blockedUntilMs != 0 && now < blockedUntilMs;
        }
    }
}
