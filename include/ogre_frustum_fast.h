#pragma once

#include <cstdint>

namespace BZROpenShim
{
    // 1.1.0.293: Ogre frustum fast path. Replaces the stock
    // Frustum::isVisible(const AxisAlignedBox&, FrustumPlane*) body in
    // OgreMain.dll (Ogre 1.10.12, 0x1018C540) with an equivalent inlined
    // implementation: updateFrustumPlanes() is still called, then the 6 planes
    // are tested with the same float arithmetic without any per-plane calls
    // (the stock chain is Plane::getSide 0x102F02A0 -> Plane::distance
    // 0x102F01A0, which returns through the FPU). Safe to call repeatedly;
    // latches once OgreMain is loaded.
    void InstallOgreFrustumFastIfPossible();

    // Calls handled by the fast test so far (0 when not installed).
    uint64_t OgreFrustumFastCallCount();
}
