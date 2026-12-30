#pragma once

namespace BZROpenShim
{
    // S1 + S2: SceneNode::_update clean-subtree skip + children-loop prefetch
    // stubs in OgreMain.dll (Ogre 1.10.12). Latches after its first attempt
    // once OgreMain is loaded; safe to call repeatedly.
    void InstallOgreSceneShaveIfPossible();

    // S5 visibility-walk memo (1.1.0.290): the RenderQueue::processVisibleObject
    // detour (ogre_entity_frustum_cull.cpp) calls this for every object it
    // submits; while the shim's SceneNode::_findVisibleObjects hook is recording
    // a full walk it collects the visible object list for the per-frame replay.
    void NoteOgreSceneShaveVisibleObject(void* movableObject);

    namespace Hooks
    {
        // True once the RenderQueue::processVisibleObject detour has run at
        // least once (i.e. recording works); the memo stays off until then.
        extern bool g_OgreVisibleRecorderArmed;
    }
}
