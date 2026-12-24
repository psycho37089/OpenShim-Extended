#pragma once

namespace BZROpenShim
{
    // S1 + S2: SceneNode::_update clean-subtree skip + children-loop prefetch
    // stubs in OgreMain.dll (Ogre 1.10.12). Latches after its first attempt
    // once OgreMain is loaded; safe to call repeatedly.
    void InstallOgreSceneShaveIfPossible();
}
