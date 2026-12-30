// Ogre scene-graph shave — S1 clean-subtree skip + S2 children-loop prefetch.
//
// What the profile says (live big fight 2026-12-23, stack sampler 40,820
// samples): the frame thread spends ~12% in OgreSceneNode.cpp (Ogre 1.10.12,
// OgreMain TimeDateStamp 0x5866BF6A SizeOfImage 0xA65000):
//   - SceneNode::_updateBounds 0x103DCA90: the children AABB merge loop
//     (hot at 0x3DCC23/0x3DCC2C: load child ptr [eax+0x20], add 0x14C,
//     load child null enum [edx+0x18], test)  ~6.6%
//   - SceneNode::_findVisibleObjects 0x103DC920: the children recursion loop
//     (hot at 0x3DC996/0x3DC99E: push args + call [eax+0x150])  ~6%
// Both hot spots are the std::map child iteration: dependent loads
// (map node -> child pointer -> child AABB/vtable) = cache misses. The root
// scene node is the caller in every sampled chain (SceneManager::
// _updateSceneGraph 0x3B8760 -> root->_update(true,false) ->
// SceneNode::_update 0x103DCA60 -> Node::_update 0x102A8730 + [_updateBounds];
// SceneManager::_findVisibleObjects 0x3B31B0 -> root->_findVisibleObjects).
//
// S1 - clean-subtree skip. Ogre 1.10 SceneNode::_update is
//        Node::_update(updateChildren, parentHasChanged);
//        _updateBounds();                       // UNCONDITIONAL
//   Node::_update already tracks everything that can dirty a subtree:
//     mNeedParentUpdate [this+0x34]  (node transform changed / needUpdate)
//     mNeedChildUpdate  [this+0x35]  (full children recursion due)
//     mChildrenToUpdate set [this+0x28]  (selected dirty children)
//     the parentHasChanged argument
//   When none of those is set, no child transform was updated this call and
//   the node's own transform did not change, so its merged world AABB is
//   unchanged and _updateBounds can be skipped. Attached MovableObjects are
//   the one un-flagged input: Ogre 1.10's getWorldBoundingBox(true) has no
//   out-of-date flag (it re-derives getBoundingBox() x parent transform on
//   every call, so an object's local box could change without node flags e.g.
//   skeleton bounds). Nodes WITH attached objects therefore always recompute;
//   only object-less nodes (the root and group nodes) take the skip.
//   The whole SceneNode::_update body (0x1E bytes) is replaced by a jmp to
//   HookSceneNodeUpdate, which makes the same two calls under the gate and
//   also logs running counters.
//
// S2 - prefetch in the two children loops (naked stubs, jmp in / jmp back):
//   (a) _updateBounds children loop head 0x3DCC20: the 9 bytes
//       "mov edx,[eax+0x20]; add edx,0x14C" become a jmp to
//       StubBoundsChildrenHead, which redoes them, looks one map node ahead
//       ([eax] = next node, end = [edi+8]) and prefetches the next node
//       line and the next child's mWorldAABB lines, then jumps to 0x3DCC29.
//   (b) _findVisibleObjects children advance 0x3DC9A9: the 5 bytes
//       "mov esi,[esi]; mov edx,[ebp+0xC]" become a jmp to
//       StubVisibleChildrenAdvance, which redoes them and prefetches the
//       next child object's first line and AABB line, then jumps to
//       0x3DC9AE.
//
// S4 - transform-setter no-op (1.1.0.217):
//   Measured 2026-12-26 with OPENSHIM_NEEDUPDATE_DIAG on a late-game skirmish
//   (1100+ live objects): Node::needUpdate is called 160-260k times/s, ~35%
//   from the SceneNode setters (caller returns inside Node::setPosition
//   0x2AB0CD / setOrientation 0x2AAFA5) and ~65% from Bone::needUpdate
//   (0xE9A0E, the 0xE9A00 wrapper). The sim ticks once per frame, but the
//   engine re-syncs object transforms in every render pass, so between the 9
//   root cascades of a frame the same values are written again and the root is
//   dirty again: the S3 clean gate skipped only 38% of the repeats (fps 70 ->
//   9 as objects went 466 -> 1169, fps x node updates/frame constant ~500k/s).
//   The three virtual setters write mPosition [this+0x60], mOrientation
//   [this+0x50] and mScale [this+0x6C] and tail-jump to needUpdate; this hook
//   compares the incoming value with the stored one and skips the whole call
//   when they are bitwise identical (nothing changed; the tree stays clean and
//   the S3 gate skips the repeat cascade instead of re-walking). The MMM
//   overloads (0x2AB0A0 / 0x2AAFC0 / 0x2AB130) build a value and call these
//   bodies through the vtable, so they are covered too.
//
// Rows: module_addresses entries in scripts/patches.json, verified by
// BindModuleRows (module name + TimeDateStamp + SizeOfImage + guard bytes);
// export thunks are checked to land on the recorded bodies before patching.
//
// Config: on by default; OPENSHIM_DISABLE_OGRE_SCENE_SHAVE=1 leaves it stock.
#include "ogre_scene_shave.h"
#include "ogre_frustum_fast.h"
#include "bool_token.h"
#include "hook_engine.h"
#include "shim_log.h"
#include "shell_screens.h"

#include <Windows.h>
#include <intrin.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace BZROpenShim
{
    namespace
    {
        constexpr char kComponent[] = "ogre-scene";

        // Ogre 1.10.12 Node / SceneNode layout (verified in Node::_update
        // 0x102A8730 and SceneNode::_updateBounds 0x103DCA90):
        //   +0x08  mChildren            (std::map header pointer)
        //   +0x28  mChildrenToUpdate    (std::set header pointer)
        //   +0x34  mNeedParentUpdate    (byte)
        //   +0x35  mNeedChildUpdate     (byte)
        //   +0x36  mParentNotified      (byte)
        //   +0x120 mObjectsByName       (std::map header pointer)
        //   +0x14C mWorldAABB min xyz / +0x158 max xyz / +0x164 null enum
        constexpr uint32_t kChildrenToUpdateOffset = 0x28;
        constexpr uint32_t kNeedParentUpdateOffset = 0x34;
        constexpr uint32_t kNeedChildUpdateOffset = 0x35;
        constexpr uint32_t kObjectsByNameOffset = 0x120;
        constexpr uint32_t kNodeOrientationOffset = 0x50;  // Quaternion (4 floats)
        constexpr uint32_t kNodePositionOffset = 0x60;     // Vector3 (3 floats)
        constexpr uint32_t kNodeScaleOffset = 0x6C;        // Vector3 (3 floats)

        using FnNodeUpdate = void(__fastcall*)(void* self, void* edx, uint8_t updateChildren, uint8_t parentHasChanged);
        using FnUpdateBounds = void(__fastcall*)(void* self, void* edx);

        FnNodeUpdate g_nodeUpdate = nullptr;
        FnUpdateBounds g_updateBounds = nullptr;

        // S4 transform setters: thiscall(self, const Vector3/Quaternion&)
        using FnNodeSetVec3 = void(__thiscall*)(void* self, const void* value);
        using FnNodeSetQuat = void(__thiscall*)(void* self, const void* value);
        FnNodeSetVec3 g_setPositionNext = nullptr;
        FnNodeSetVec3 g_setScaleNext = nullptr;
        FnNodeSetQuat g_setOrientationNext = nullptr;
        uint64_t g_setNoopPos = 0;
        uint64_t g_setNoopQuat = 0;
        uint64_t g_setNoopScale = 0;
        uint32_t g_backBoundsChildrenHead = 0;   // 0x3DCC29: mov ecx,[edx+0x18]
        uint32_t g_backVisibleAdvance = 0;       // 0x3DC9AE: cmp esi,edi

        // 1.1.0.169: plain counters, not std::atomic - the hook runs on the
        // render thread only (same as g_depth and the stats read below);
        // atomic fetch_add compiled to lock xadd on every SceneNode::_update
        // call (millions per session).
        uint64_t g_updates = 0;
        uint64_t g_skips = 0;
        uint32_t g_logGate = 0;   // 1.1.0.195: GetTickCount64 only every 256 calls
        uint64_t g_cleanWithObjects = 0;
        uint64_t g_topLevel = 0;   // root _update calls = _updateSceneGraph calls
        int g_depth = 0;                         // re-entrancy depth (main thread only)
        LONGLONG g_lastLog = 0;

        // ---- S3 gate: once-per-frame root cascade ------------------------------
        // Measured 2026-12-24 (Camera::_renderScene census): the glow compositor
        // chain renders 6 viewport passes per frame (window, rt_output, glowMap,
        // rt0 x2, rt1), all on PlayerCam, and SceneManager::_renderScene calls
        // _updateSceneGraph unconditionally -> root->_update(true,false) runs 6x
        // per frame. Ogre's own epoch is Root::mNextFrame (Root+0xC4), bumped
        // once per renderOneFrame in _fireFrameRenderingQueued; _renderScene
        // already uses it to gate the animation update (vs SceneManager+0x158
        // mLastFrameNumber). When the same epoch already ran a root cascade,
        // the top-level _update call is skipped (passes 2..6 of the frame): the
        // sim did not advance inside a frame, so the transforms/bounds are the
        // ones pass 1 computed. Listeners (firePre/PostUpdateSceneGraph),
        // processQueuedUpdates and the culling pass are untouched.
        using FnRootGetSingleton = const void* (__cdecl*)();
        FnRootGetSingleton g_rootGetSingleton = nullptr;
        constexpr uint32_t kRootNextFrameOffset = 0xC4;
        uint32_t g_s3Epoch = 0;
        const void* g_s3Node = nullptr;
        // 1.1.0.168: S3 only skips the render passes' own root cascade
        // (SceneManager::_updateSceneGraph 0x103B8760 calls root->_update(1,0)
        // at 0x103B8785 -> return address 0x103B878B; the OgreSceneNodeUpdate
        // row is 0x103DCA60, so the return address sits 0x242D5 below it).
        // Other root->_update callers (UI node sync) keep the full cascade.
        uint32_t g_s3RootUpdateReturn = 0;
        uint64_t g_s3Skips = 0;

        // ---- dirty-origin diagnostic (1.1.0.194) --------------------------------
        // The S3 clean gate refuses a skip while the root tree has pending
        // updates (s3-dirty), so the cascade still walks the whole scene graph.
        // Who marks nodes? Ogre::Node::needUpdate (real body 0x102AA4C0, vtable
        // slot +0x108, export thunk ?needUpdate@Node@Ogre@@UAEX_N@Z) is what
        // every transform change calls: it sets mNeedParentUpdate|mNeedChildUpdate
        // and notifies the parent (requestUpdate -> mChildrenToUpdate). Hooking
        // it tallies, per 5 s window: how many calls, how many distinct nodes,
        // and the top (caller return address, node class) pairs - caller address
        // tells the engine/Ogre function, the class comes from the object's
        // RTTI (.?AVSceneNode@Ogre@@ etc). Proves what keeps the tree dirty.
        using FnNodeNeedUpdate = void(__fastcall*)(void* self, void* edx, uint8_t force);
        FnNodeNeedUpdate g_needUpdateReal = nullptr;
        uint64_t g_nuCalls = 0;
        constexpr int kNuTop = 6;
        uint32_t g_nuTopCaller[kNuTop] = {};
        uint32_t g_nuTopVtable[kNuTop] = {};
        uint32_t g_nuTopCount[kNuTop] = {};
        constexpr int kNuNodes = 128;
        const uint8_t* g_nuNodes[kNuNodes] = {};
        int g_nuNodeCount = 0;
        uint32_t g_nuNodeOverflow = 0;

        const char* NuClassName(uint32_t vtable, char* buf, size_t cap)
        {
            buf[0] = '\0';
            if (vtable == 0)
                return buf;
            uint32_t td = 0;
            __try
            {
                const uint32_t col = *reinterpret_cast<const uint32_t*>(vtable - 4);
                if (col != 0)
                    td = *reinterpret_cast<const uint32_t*>(col + 0x0C);
                if (td != 0)
                {
                    const char* raw = reinterpret_cast<const char*>(td + 8);
                    size_t i = 0;
                    for (; i + 1 < cap && raw[i] != '\0'; ++i)
                        buf[i] = raw[i];
                    buf[i] = '\0';
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                buf[0] = '\0';
            }
            return buf;
        }

        void __fastcall HookNodeNeedUpdate(void* self, void* /*edx*/, uint8_t force)
        {
            ++g_nuCalls;
            const uint8_t* node = static_cast<const uint8_t*>(self);
            if (node != nullptr)
            {
                bool seen = false;
                for (int i = 0; i < g_nuNodeCount; ++i)
                    if (g_nuNodes[i] == node)
                    {
                        seen = true;
                        break;
                    }
                if (!seen)
                {
                    if (g_nuNodeCount < kNuNodes)
                        g_nuNodes[g_nuNodeCount++] = node;
                    else
                        ++g_nuNodeOverflow;
                }
                uint32_t vtable = 0;
                __try
                {
                    vtable = *reinterpret_cast<const uint32_t*>(node);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    vtable = 0;
                }
                const uint32_t caller = reinterpret_cast<uint32_t>(_ReturnAddress());
                int slot = -1;
                for (int i = 0; i < kNuTop; ++i)
                {
                    if (g_nuTopCaller[i] == caller && g_nuTopVtable[i] == vtable)
                    {
                        slot = i;
                        break;
                    }
                    if (g_nuTopCaller[i] == 0)
                    {
                        slot = i;
                        break;
                    }
                }
                if (slot >= 0)
                {
                    if (g_nuTopCaller[slot] == 0)
                    {
                        g_nuTopCaller[slot] = caller;
                        g_nuTopVtable[slot] = vtable;
                        g_nuTopCount[slot] = 1;
                    }
                    else
                    {
                        ++g_nuTopCount[slot];
                    }
                }
            }
            g_needUpdateReal(self, nullptr, force);
        }

        void LogNuStats(const LONGLONG now, const uint64_t frameUpdates, const uint64_t frameBounds)
        {
            static LONGLONG s_lastLog = 0;
            if (now - s_lastLog < 5000)
                return;
            s_lastLog = now;
            char detail[480] = {};
            int used = 0;
            for (int i = 0; i < kNuTop && g_nuTopCaller[i] != 0; ++i)
            {
                char cls[48];
                NuClassName(g_nuTopVtable[i], cls, sizeof(cls));
                used += snprintf(detail + used, sizeof(detail) - used, " %s0x%08X(%s) x%u", i ? "| " : "",
                                 g_nuTopCaller[i], cls[0] ? cls : "?", g_nuTopCount[i]);
            }
            LogShimA(LogLevel::Info, kComponent,
                     "[OGRE SHAVE] needUpdate calls=%llu nodes=%d(+%u) top: %s",
                     static_cast<unsigned long long>(g_nuCalls), g_nuNodeCount, g_nuNodeOverflow, detail);
            g_nuCalls = 0;
            g_nuNodeCount = 0;
            g_nuNodeOverflow = 0;
            for (int i = 0; i < kNuTop; ++i)
            {
                g_nuTopCaller[i] = 0;
                g_nuTopVtable[i] = 0;
                g_nuTopCount[i] = 0;
            }
            (void)frameUpdates;
            (void)frameBounds;
        }
        // 1.1.0.182 diagnostics + candidate fix (OgreSceneShaveMode=s3clean):
        //   s3-dirty  skips (blind mode) or refused skips (clean mode) where
        //             the root node was DIRTY at skip time (pending transforms
        //             or a non-empty mChildrenToUpdate path) - i.e. the skipped
        //             cascade would have done work
        //   s3-epochs mNextFrame value changes seen at the S3 call site
        //   s3-roots  distinct root nodes seen at the S3 call site
        bool g_s3ModeClean = false;
        bool g_s3Enabled = false;
        uint64_t g_s3Wet = 0;
        uint64_t g_s3Epochs = 0;
        uint32_t g_s3LastEpoch = 0;
        const void* g_s3Roots[8] = {};
        int g_s3RootCount = 0;
        int g_s3SkipSamples = 0;
        int g_s3DirtySamples = 0;   // 1.1.0.194: first dirty refusals dump the root flags

        // ---- S2 stubs (naked) -------------------------------------------------

        // Entered with eax = current map node, edi = this; must leave edx =
        // child + 0x14C and jump to 0x3DCC29. May clobber ecx (reloaded at
        // 0x3DCC29 with mov ecx,[edx+0x18]). Eax/esi/ebp/esp preserved.
        __declspec(naked) void StubBoundsChildrenHead()
        {
            __asm
            {
                mov edx, dword ptr [eax + 0x20]
                add edx, 0x14C
                mov ecx, dword ptr [eax]
                cmp ecx, dword ptr [edi + 8]
                je done
                prefetcht0 [ecx]
                mov ecx, dword ptr [ecx + 0x20]
                prefetcht0 [ecx + 0x14C]
                prefetcht0 [ecx + 0x164]
            done:
                jmp dword ptr [g_backBoundsChildrenHead]
            }
        }

        // Entered with esi = current map node, edi = children header, ebp =
        // _findVisibleObjects frame. Redoes the replaced 5 bytes, prefetches
        // the next child's object line and AABB line, jumps to 0x3DC9AE.
        __declspec(naked) void StubVisibleChildrenAdvance()
        {
            __asm
            {
                mov esi, dword ptr [esi]
                mov edx, dword ptr [ebp + 0xC]
                cmp esi, edi
                je done
                mov ecx, dword ptr [esi + 0x20]
                prefetcht0 [ecx]
                prefetcht0 [ecx + 0x14C]
            done:
                jmp dword ptr [g_backVisibleAdvance]
            }
        }

        // ---- S3 probe: Camera::_renderScene census -----------------------------
        // Answers "how many scene-graph passes per frame and for which targets"
        // (mission measurement 2026-12-23: root-_update calls 180-285/s at
        // ~40 fps ~= 5-7 SceneManager::_updateSceneGraph passes per frame vs 1
        // at the shell). Entry-detour of Camera::_renderScene (per viewport,
        // called from RenderTarget::_updateAutoUpdatedViewports ->
        // SceneManager::_renderScene -> _updateSceneGraph + _findVisibleObjects):
        // counts calls and tallies distinct camera (this) / viewport (arg1) /
        // caller return addresses; logged with the 5 s stats.
        void* g_cameraRenderSceneTrampoline = nullptr;

        uint64_t g_renderSceneCalls = 0;
        uint32_t g_sceneCallers[6] = {};
        uint32_t g_sceneCallerCounts[6] = {};
        uint32_t g_sceneCameras[6] = {};
        uint32_t g_sceneCameraCounts[6] = {};
        uint32_t g_sceneViewports[6] = {};
        uint32_t g_sceneViewportCounts[6] = {};

        void RecordRenderScene(uint32_t camera, uint32_t viewport, uint32_t retaddr)
        {
            ++g_renderSceneCalls;
            const auto bump = [](uint32_t* keys, uint32_t* counts, uint32_t key) {
                for (int i = 0; i < 6; ++i)
                {
                    if (keys[i] == key)
                    {
                        counts[i]++;
                        return;
                    }
                    if (keys[i] == 0)
                    {
                        keys[i] = key;
                        counts[i] = 1;
                        return;
                    }
                }
            };
            bump(g_sceneCameras, g_sceneCameraCounts, camera);
            bump(g_sceneViewports, g_sceneViewportCounts, viewport);
            bump(g_sceneCallers, g_sceneCallerCounts, retaddr);
        }

        // Entry state: ECX = Camera*, [esp] = return address, [esp+4] = Viewport*,
        // [esp+8] = bool includeOverlays. pushad(32) + pushfd(4) = 36 bytes.
        __declspec(naked) void HookCameraRenderScene()
        {
            __asm
            {
                pushad
                pushfd
                mov eax, dword ptr [esp + 36]
                mov edx, dword ptr [esp + 40]
                push eax
                push edx
                push ecx
                call RecordRenderScene
                add esp, 12
                popfd
                popad
                jmp dword ptr [g_cameraRenderSceneTrampoline]
            }
        }

        // ---- S5: visibility-walk memo (1.1.0.290) ------------------------------
        // The scene graph is walked by SceneNode::_findVisibleObjects once per
        // camera pass; the glow compositor chain renders the same camera 6 times
        // a frame (1.1.0.222 census), and passes 2..N repeat the identical tree
        // walk + frustum AABB tests inside the same Ogre epoch (Root::mNextFrame,
        // the epoch S3 uses) - only the RenderQueue is cleared and refilled.
        // The memo records the visible object list submitted by pass 1 via the
        // RenderQueue::processVisibleObject detour (ogre_entity_frustum_cull.cpp
        // -> NoteOgreSceneShaveVisibleObject) and replays it for later passes
        // whose camera signature (camera pointer + Frustum fields/planes) and
        // epoch match, instead of walking the tree again. Replay calls the same
        // processVisibleObject export, so every pass still runs the shim cull
        // rules against its own queue/material state. Root's own attached objects
        // and the displayNodes / bounding-box tail run through the engine body
        // with includeChildren = 0; the recorded children submissions follow.
        struct VisMemoEntry
        {
            uint32_t epoch;
            uint64_t sig;
            uint32_t selfCount;
            bool valid;
            std::vector<void*> objs;
        };
        constexpr int kVisMemoSlots = 6;
        constexpr size_t kVisMemoMaxObjects = 16384;
        // Camera/Frustum 1.10.12 layout (getters: mProjType [ecx+0F4h],
        // mFOVy [F8h], mFarDist [FCh], mNearDist [100h], mAspect [104h],
        // mFrustumPlanes[6] at [118h]); one block covers the frustum shape.
        constexpr uint32_t kVisMemoCamBlockOffset = 0xF4;
        constexpr size_t kVisMemoCamBlockLength = 0x84;
        VisMemoEntry g_visMemo[kVisMemoSlots] = {};
        int g_visMemoNextSlot = 0;
        bool g_visMemoEnabled = false;
        bool g_visMemoRecording = false;
        bool g_visMemoOverflow = false;
        std::vector<void*> g_visMemoRecBuf;
        int g_visMemoDepth = 0;
        uint64_t g_visMemoHits = 0;
        uint64_t g_visMemoFullWalks = 0;
        uint64_t g_visMemoReplayed = 0;
        uint64_t g_visMemoSkipped = 0;
        using FnFindVisibleObjects = void(__fastcall*)(void* self, void* edx, void* cam, void* queue, void* bounds,
                                                       uint32_t includeChildren, uint32_t displayNodes,
                                                       uint32_t onlyShadowCasters);
        using FnRenderQueueProcessVisibleObject = void(__thiscall*)(void* queue, void* movableObject, void* camera,
                                                                   bool onlyShadowCasters, void* visibleBounds);
        FnFindVisibleObjects g_findVisibleNext = nullptr;
        FnRenderQueueProcessVisibleObject g_visProcessVisibleObject = nullptr;

        void VisMemoRecord(void* movableObject)
        {
            if (!g_visMemoRecording)
                return;
            if (g_visMemoRecBuf.size() >= kVisMemoMaxObjects)
            {
                g_visMemoOverflow = true;
                return;
            }
            g_visMemoRecBuf.push_back(movableObject);
        }

        uint32_t VisMemoEpoch()
        {
            if (g_rootGetSingleton == nullptr)
                return 0;
            const uint8_t* root = static_cast<const uint8_t*>(g_rootGetSingleton());
            return root != nullptr ? *reinterpret_cast<const uint32_t*>(root + kRootNextFrameOffset) : 0;
        }

        uint64_t VisMemoSignature(void* cam, uint32_t displayNodes, uint32_t onlyShadowCasters, bool& ok)
        {
            ok = false;
            if (cam == nullptr)
                return 0;
            uint64_t h = 1469598103934665603ull;
            // No lambdas / non-POD locals here: this function uses __try, and
            // MSVC rejects SEH in frames that need object unwinding (C2712).
            const uint32_t cam32 = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(cam));
            for (int shift = 0; shift < 32; shift += 8)
            {
                h ^= (cam32 >> shift) & 0xFFu;
                h *= 1099511628211ull;
            }
            for (int shift = 0; shift < 32; shift += 8)
            {
                h ^= (displayNodes >> shift) & 0xFFu;
                h *= 1099511628211ull;
            }
            for (int shift = 0; shift < 32; shift += 8)
            {
                h ^= (onlyShadowCasters >> shift) & 0xFFu;
                h *= 1099511628211ull;
            }
            __try
            {
                const uint8_t* p = static_cast<const uint8_t*>(cam) + kVisMemoCamBlockOffset;
                for (size_t i = 0; i < kVisMemoCamBlockLength; ++i)
                {
                    h ^= p[i];
                    h *= 1099511628211ull;
                }
                ok = true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                ok = false;
            }
            return h;
        }

        // Root node's own attached MovableObjects: they are the first
        // processVisibleObject calls of a walk (map [node+120h], next [node]).
        uint32_t VisMemoCountOwnObjects(const void* node)
        {
            uint32_t n = 0;
            __try
            {
                const uint8_t* head = *reinterpret_cast<const uint8_t* const*>(
                    static_cast<const uint8_t*>(node) + kObjectsByNameOffset);
                if (head != nullptr)
                {
                    const uint8_t* cur = *reinterpret_cast<const uint8_t* const*>(head);
                    while (cur != head && n < 4096)
                    {
                        ++n;
                        cur = *reinterpret_cast<const uint8_t* const*>(cur);
                    }
                    if (cur != head)
                        return 0xFFFFFFFFu;
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return 0xFFFFFFFFu;
            }
            return n;
        }

        void __fastcall HookSceneNodeFindVisibleObjects(void* self, void* /*edx*/, void* cam, void* queue, void* bounds,
                                                        uint32_t includeChildren, uint32_t displayNodes,
                                                        uint32_t onlyShadowCasters)
        {
            if (g_findVisibleNext == nullptr)
                return;
            if (!g_visMemoEnabled || g_visMemoDepth != 0 || includeChildren == 0)
            {
                g_findVisibleNext(self, nullptr, cam, queue, bounds, includeChildren, displayNodes, onlyShadowCasters);
                return;
            }
            const uint32_t epoch = VisMemoEpoch();
            bool sigOk = false;
            const uint64_t sig = VisMemoSignature(cam, displayNodes, onlyShadowCasters, sigOk);
            if (sigOk && epoch != 0)
            {
                for (int i = 0; i < kVisMemoSlots; ++i)
                {
                    const VisMemoEntry& e = g_visMemo[i];
                    if (e.valid && e.epoch == epoch && e.sig == sig)
                    {
                        ++g_visMemoHits;
                        g_visMemoReplayed += static_cast<uint64_t>(e.objs.size() - e.selfCount);
                        g_visMemoDepth = 1;
                        g_findVisibleNext(self, nullptr, cam, queue, bounds, 0u, displayNodes, onlyShadowCasters);
                        g_visMemoDepth = 0;
                        for (size_t k = e.selfCount; k < e.objs.size(); ++k)
                            g_visProcessVisibleObject(queue, e.objs[k], cam, onlyShadowCasters != 0, bounds);
                        return;
                    }
                }
            }
            const bool canMemo = sigOk && epoch != 0 && g_visProcessVisibleObject != nullptr &&
                                 BZROpenShim::Hooks::g_OgreVisibleRecorderArmed;
            if (canMemo)
            {
                g_visMemoRecording = true;
                g_visMemoOverflow = false;
                g_visMemoRecBuf.clear();
            }
            g_visMemoDepth = 1;
            g_findVisibleNext(self, nullptr, cam, queue, bounds, includeChildren, displayNodes, onlyShadowCasters);
            g_visMemoDepth = 0;
            if (canMemo)
            {
                g_visMemoRecording = false;
                ++g_visMemoFullWalks;
                const uint32_t selfCount = VisMemoCountOwnObjects(self);
                if (!g_visMemoOverflow && selfCount != 0xFFFFFFFFu && selfCount <= g_visMemoRecBuf.size())
                {
                    VisMemoEntry& e = g_visMemo[g_visMemoNextSlot];
                    g_visMemoNextSlot = (g_visMemoNextSlot + 1) % kVisMemoSlots;
                    e.epoch = epoch;
                    e.sig = sig;
                    e.selfCount = selfCount;
                    e.objs.swap(g_visMemoRecBuf);
                    e.valid = true;
                }
                else
                {
                    ++g_visMemoSkipped;
                    g_visMemoRecBuf.clear();
                }
            }
        }

        // Pending work under `obj`: its own transform flag, the full-children
        // flag, or a non-empty mChildrenToUpdate set (Ogre propagates every
        // descendant's needUpdate up the parent chain into this set).
        bool NodeSubtreeDirty(const uint8_t* obj, uint8_t parentHasChanged)
        {
            if (obj[kNeedParentUpdateOffset] != 0 || parentHasChanged != 0 || obj[kNeedChildUpdateOffset] != 0)
                return true;
            const void* setHead = *reinterpret_cast<const void* const*>(obj + kChildrenToUpdateOffset);
            return setHead != nullptr && *static_cast<const void* const*>(setHead) != setHead;
        }

        // ---- S4 hooks: transform setter no-op -----------------------------------

        bool SameNodeValue(const uint8_t* stored, const uint8_t* incoming, size_t len)
        {
            __try
            {
                return std::memcmp(stored, incoming, len) == 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void __fastcall HookNodeSetPosition(void* self, void* /*edx*/, const void* value)
        {
            if (self != nullptr && value != nullptr && !BZROpenShim::ShellScreens::AnyLiveScreen() && g_setPositionNext != nullptr &&
                SameNodeValue(static_cast<const uint8_t*>(self) + kNodePositionOffset,
                              static_cast<const uint8_t*>(value), 12))
            {
                ++g_setNoopPos;
                return;
            }
            if (g_setPositionNext != nullptr)
                g_setPositionNext(self, value);
        }

        void __fastcall HookNodeSetOrientation(void* self, void* /*edx*/, const void* value)
        {
            if (self != nullptr && value != nullptr && !BZROpenShim::ShellScreens::AnyLiveScreen() && g_setOrientationNext != nullptr &&
                SameNodeValue(static_cast<const uint8_t*>(self) + kNodeOrientationOffset,
                              static_cast<const uint8_t*>(value), 16))
            {
                ++g_setNoopQuat;
                return;
            }
            if (g_setOrientationNext != nullptr)
                g_setOrientationNext(self, value);
        }

        void __fastcall HookNodeSetScale(void* self, void* /*edx*/, const void* value)
        {
            if (self != nullptr && value != nullptr && !BZROpenShim::ShellScreens::AnyLiveScreen() && g_setScaleNext != nullptr &&
                SameNodeValue(static_cast<const uint8_t*>(self) + kNodeScaleOffset,
                              static_cast<const uint8_t*>(value), 12))
            {
                ++g_setNoopScale;
                return;
            }
            if (g_setScaleNext != nullptr)
                g_setScaleNext(self, value);
        }

        // ---- S1 hook ----------------------------------------------------------

        void __fastcall HookSceneNodeUpdate(void* self, void* /*edx*/, uint8_t updateChildren, uint8_t parentHasChanged)
        {
            const uint8_t* obj = static_cast<const uint8_t*>(self);

            const bool topLevel = (g_depth == 0);

            // S3: skip the repeat root cascade of a later viewport pass in the
            // same render frame (same Ogre epoch, same root node).
            if (topLevel && g_s3Enabled && g_rootGetSingleton != nullptr && g_s3RootUpdateReturn != 0 &&
                reinterpret_cast<uint32_t>(_ReturnAddress()) == g_s3RootUpdateReturn)
            {
                const uint8_t* root = static_cast<const uint8_t*>(g_rootGetSingleton());
                const uint32_t epoch = root ? *reinterpret_cast<const uint32_t*>(root + kRootNextFrameOffset) : 0;
                if (epoch != g_s3LastEpoch)
                {
                    g_s3LastEpoch = epoch;
                    ++g_s3Epochs;
                }
                bool rootKnown = false;
                for (int i = 0; i < g_s3RootCount; ++i)
                    if (g_s3Roots[i] == self)
                        rootKnown = true;
                if (!rootKnown && g_s3RootCount < 8)
                    g_s3Roots[g_s3RootCount++] = self;
                const bool dirtyNow = NodeSubtreeDirty(obj, parentHasChanged);
                if (epoch != 0 && epoch == g_s3Epoch && self == g_s3Node)
                {
                    // blind mode skips regardless; clean mode only while the
                    // whole tree has no pending update (the cascade would be a
                    // no-op).
                    // 1.1.0.220: in an OpenShim shell screen (the Skirmish setup
                    // screen renders a 3D preview: several cameras on one root) the
                    // skip is OFF. With S4 on the tree stays clean, so the clean gate
                    // skipped every cascade of the frame and the screen lost all of
                    // its label text while the panels and the model still drew.
                    const bool doSkip = !BZROpenShim::ShellScreens::AnyLiveScreen() &&
                                        (!g_s3ModeClean || !dirtyNow);
                    if (dirtyNow)
                    {
                        ++g_s3Wet;
                        if (g_s3DirtySamples < 8)
                        {
                            // Who/what keeps the tree dirty: root's own flags
                            // (np = mNeedParentUpdate, nc = mNeedChildUpdate,
                            // set = mChildrenToUpdate size, phc = parentHasChanged
                            // arg). nc=1 at the root = the whole tree walks.
                            ++g_s3DirtySamples;
                            const uint8_t np = obj[kNeedParentUpdateOffset];
                            const uint8_t nc = obj[kNeedChildUpdateOffset];
                            const uint32_t setSize = *reinterpret_cast<const uint32_t*>(obj + kChildrenToUpdateOffset + 4);
                            LogShimA(LogLevel::Info, kComponent,
                                     "[OGRE SHAVE] s3 dirty sample root=%p epoch=%u np=%d nc=%d set=%u phc=%d",
                                     self, epoch, static_cast<int>(np), static_cast<int>(nc), setSize,
                                     static_cast<int>(parentHasChanged));
                        }
                    }
                    if (doSkip)
                    {
                        ++g_s3Skips;
                        if (g_s3SkipSamples < 8)
                        {
                            ++g_s3SkipSamples;
                            LogShimA(LogLevel::Info, kComponent,
                                     "[OGRE SHAVE] s3 skip sample root=%p epoch=%u dirty=%d clean=%d", self, epoch,
                                     dirtyNow ? 1 : 0, g_s3ModeClean ? 1 : 0);
                        }
                        return;
                    }
                }
                g_s3Epoch = epoch;
                g_s3Node = self;
            }

            // Dirty test BEFORE Node::_update clears the flags.
            bool dirty = obj[kNeedParentUpdateOffset] != 0 || parentHasChanged != 0;
            if (!dirty && updateChildren != 0)
            {
                dirty = obj[kNeedChildUpdateOffset] != 0;
                if (!dirty)
                {
                    const void* setHead = *reinterpret_cast<const void* const*>(obj + kChildrenToUpdateOffset);
                    dirty = setHead != nullptr && *static_cast<const void* const*>(setHead) != setHead;
                }
            }

            bool skip = false;
            if (!dirty)
            {
                const void* mapHead = *reinterpret_cast<const void* const*>(obj + kObjectsByNameOffset);
                const bool hasObjects = mapHead != nullptr && *static_cast<const void* const*>(mapHead) != mapHead;
                skip = !hasObjects;
                if (hasObjects)
                    ++g_cleanWithObjects;
            }

            g_depth++;
            g_nodeUpdate(self, nullptr, updateChildren, parentHasChanged);

            g_depth--;
            if (topLevel)
                ++g_topLevel;

            if (skip)
                ++g_skips;
            else
                g_updateBounds(self, nullptr);

            ++g_updates;

            // 1.1.0.195 (perf): the 5 s clock used to be read on EVERY
            // SceneNode::_update call (hundreds of thousands per second).
            // The counter gate checks it every 256 calls instead; the stats
            // line still lands within a fraction of a millisecond of 5 s.
            if ((++g_logGate & 0xFFu) != 0)
                return;
            const LONGLONG now = GetTickCount64();
            if (now - g_lastLog >= 5000)
            {
                g_lastLog = now;
                const uint64_t u = g_updates;
                const uint64_t s = g_skips;
                const uint64_t b = g_cleanWithObjects;
                const uint64_t t = g_topLevel;
                const uint64_t s3 = g_s3Skips;
                const uint64_t wet = g_s3Wet;
                const uint64_t epochs = g_s3Epochs;
                const uint64_t np = g_setNoopPos;
                const uint64_t nq = g_setNoopQuat;
                const uint64_t ns = g_setNoopScale;
                LogShimA(LogLevel::Info, kComponent,
                         "[OGRE SHAVE] SceneNode::_update calls=%llu bounds=%llu clean-skips=%llu (%.1f%%) clean-with-objects=%llu root-updates=%llu s3-skips=%llu s3-dirty=%llu s3-epochs=%llu s3-roots=%d setnoop=%llu/%llu/%llu vis-memo hits=%llu full=%llu objs=%llu skip=%llu frustum-fast=%llu",
                         static_cast<unsigned long long>(u), static_cast<unsigned long long>(u - s),
                         static_cast<unsigned long long>(s), u ? 100.0 * static_cast<double>(s) / static_cast<double>(u) : 0.0,
                         static_cast<unsigned long long>(b), static_cast<unsigned long long>(t),
                         static_cast<unsigned long long>(s3), static_cast<unsigned long long>(wet),
                         static_cast<unsigned long long>(epochs), g_s3RootCount,
                         static_cast<unsigned long long>(np), static_cast<unsigned long long>(nq),
                         static_cast<unsigned long long>(ns),
                         static_cast<unsigned long long>(g_visMemoHits),
                         static_cast<unsigned long long>(g_visMemoFullWalks),
                         static_cast<unsigned long long>(g_visMemoReplayed),
                         static_cast<unsigned long long>(g_visMemoSkipped),
                         static_cast<unsigned long long>(OgreFrustumFastCallCount()));

                const uint64_t rc = g_renderSceneCalls;
                if (rc > 0)
                {
                    char detail[400];
                    int used = 0;
                    const auto append = [&](const char* tag, const uint32_t* k, const uint32_t* c) {
                        used += snprintf(detail + used, sizeof(detail) - used, " %s=[", tag);
                        for (int i = 0; i < 6 && k[i]; ++i)
                            used += snprintf(detail + used, sizeof(detail) - used, "%s%#x x%u",
                                             i ? " | " : "", k[i], c[i]);
                        used += snprintf(detail + used, sizeof(detail) - used, "]");
                    };
                    append("cam", g_sceneCameras, g_sceneCameraCounts);
                    append("vp", g_sceneViewports, g_sceneViewportCounts);
                    append("caller", g_sceneCallers, g_sceneCallerCounts);
                    LogShimA(LogLevel::Info, kComponent, "[OGRE SHAVE] Camera::_renderScene calls=%llu%s",
                             static_cast<unsigned long long>(rc), detail);
                }
                if (g_needUpdateReal != nullptr)
                    LogNuStats(now, u, t);
            }
        }

        // ---- install ----------------------------------------------------------

        bool Disabled()
        {
            char value[16] = {};
            const DWORD n = GetEnvironmentVariableA("OPENSHIM_DISABLE_OGRE_SCENE_SHAVE", value,
                                                    static_cast<DWORD>(sizeof(value)));
            return n > 0 && n < sizeof(value) && BoolToken::IsTruthy(value, n);
        }

        // Diagnostic modes (1.1.0.135): [Graphics] OgreSceneShaveMode in
        // openshim\openshim.ini selects which parts install, so the parts can be
        // bisected without a rebuild: s3clean (default since 1.1.0.183) |
        // s3blind (1.1.0.222: blind S3 + S4, no S2 stubs) | full (blind S3 + S2) |
        // no-s3 | no-s4 | no-s2 | no-s1 | no-probe | off. Read once
        // at install. Every mode stands down while a shim shell screen is live
        // (1.1.0.220: ShellScreens::AnyLiveScreen()).
        // S3 history: the blind once-per-frame root gate (full) was OFF by
        // default because it hid the shim SKIRMISH screen's label text (live
        // bisect 2026-12-23: 1.1.0.129 fine, 1.1.0.130 S3 on textless). The
        // 1.1.0.182 clean gate (s3clean) fixed it: live run 2026-12-25 text
        // present; root-updates 1/frame, s3-skips 639 vs s3-dirty 213 in the
        // shell (213 repeat passes really had pending updates that the blind
        // gate would have deferred to the next frame). S1+S2 alone are clean.
        enum ShaveParts
        {
            kPartS1 = 1,
            kPartS2 = 2,
            kPartS3 = 4,
            kPartProbe = 8,
            kPartS3Clean = 16,  // S3 that only skips while the root tree is clean
            kPartSetNoop = 32,  // S4: skip transform setters that write the stored value
            kPartVisMemo = 64,  // S5: replay the visibility walk for repeat camera passes of a frame
        };

        int ShavePartsFromConfig()
        {
            const int all = kPartS1 | kPartS2 | kPartS3 | kPartProbe | kPartSetNoop;
            const int safe = kPartS1 | kPartS2 | kPartProbe;  // S3/S4 off
            wchar_t exe[MAX_PATH] = {};
            if (GetModuleFileNameW(nullptr, exe, MAX_PATH) == 0)
                return safe;
            std::wstring path = exe;
            const size_t slash = path.find_last_of(L"\\/");
            if (slash != std::wstring::npos)
                path.resize(slash + 1);
            path += L"openshim\\openshim.ini";
            wchar_t value[32] = {};
            GetPrivateProfileStringW(L"Graphics", L"OgreSceneShaveMode", L"s3clean", value, 31, path.c_str());
            if (_wcsicmp(value, L"off") == 0)
                return 0;
            if (_wcsicmp(value, L"full") == 0)
                return all;
            // 1.1.0.195 (perf): s3clean drops the S2 prefetch stubs - the EIP
            // sample of 1.1.0.194 put 4.3% of the game thread's time inside
            // StubVisibleChildrenAdvance/StubBoundsChildrenHead themselves.
            // 's3clean-s2' keeps the old set for an A/B.
            if (_wcsicmp(value, L"s3clean") == 0)
                return kPartS1 | kPartS3Clean | kPartProbe | kPartSetNoop;
            // 1.1.0.217: 'no-s4' = the 1.1.0.216 set (S4 transform-setter no-op off) for an A/B.
            if (_wcsicmp(value, L"no-s4") == 0)
                return kPartS1 | kPartS3Clean | kPartProbe;
            if (_wcsicmp(value, L"s3clean-s2") == 0)
                return kPartS1 | kPartS2 | kPartS3Clean | kPartProbe | kPartSetNoop;
            if (_wcsicmp(value, L"no-s2") == 0)
                return kPartS1 | kPartS3 | kPartProbe | kPartSetNoop;
            // 1.1.0.222: 's3blind' = the blind once-per-frame gate WITH S4 and
            // without the S2 stubs (the same set as 'no-s2', readable name).
            // A/B for late game: live 1.1.0.220 stats show roots/frame 3.0 at
            // 1000 live objects (60k node updates/frame, 9 fps) - the clean gate
            // still refuses ~2 repeat passes a frame because the tree is dirty
            // again (animation). The shell screens stay protected: the gate
            // stands down while ShellScreens::AnyLiveScreen() (1.1.0.220).
            // 1.1.0.291: S5 visibility memo is OPT-IN: live 1.1.0.290 sessions
            // (menu + mission) showed vis-memo hits=0 - the mission renders
            // 5 DISTINCT cameras per frame (Camera::_renderScene cam list
            // 0x19e1c868/0x2c984378/0x2a8db230/0x2a8db718/...), each one walk
            // per epoch, so there is no repeat pass to replay. Default modes
            // leave it out; 'memo' = s3blind + S5 for an A/B.
            if (_wcsicmp(value, L"memo") == 0)
                return kPartS1 | kPartS3 | kPartProbe | kPartSetNoop | kPartVisMemo;
            if (_wcsicmp(value, L"s3blind") == 0)
                return kPartS1 | kPartS3 | kPartProbe | kPartSetNoop;
            if (_wcsicmp(value, L"full-s2") == 0)
                return kPartS1 | kPartS2 | kPartS3 | kPartProbe | kPartSetNoop;
            if (_wcsicmp(value, L"no-s1") == 0)
                return kPartS2 | kPartS3 | kPartProbe | kPartSetNoop;
            if (_wcsicmp(value, L"no-probe") == 0)
                return kPartS1 | kPartS2 | kPartS3 | kPartSetNoop;
            return safe;
        }

        uint32_t JumpTargetOf(uint32_t thunk)
        {
            if (!thunk || *reinterpret_cast<const uint8_t*>(thunk) != 0xE9)
                return 0;
            int32_t rel = 0;
            std::memcpy(&rel, reinterpret_cast<const void*>(thunk + 1), 4);
            return thunk + 5 + static_cast<uint32_t>(rel);
        }

        bool NeedUpdatePrologueMatches(uint32_t addr)
        {
            static const uint8_t kPrologue[6] = { 0x55, 0x8B, 0xEC, 0x56, 0x8B, 0xF1 };
            __try
            {
                return std::memcmp(reinterpret_cast<const void*>(static_cast<uintptr_t>(addr)), kPrologue,
                                   sizeof(kPrologue)) == 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // S4: the Node transform setter prologue (push ebp; mov ebp,esp; mov edx,[ebp+8]).
        bool SetterPrologueMatches(uint32_t addr)
        {
            static const uint8_t kPrologue[6] = { 0x55, 0x8B, 0xEC, 0x8B, 0x55, 0x08 };
            __try
            {
                return std::memcmp(reinterpret_cast<const void*>(static_cast<uintptr_t>(addr)), kPrologue,
                                   sizeof(kPrologue)) == 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool WriteCode(uint32_t site, const void* data, size_t len)
        {
            DWORD oldProtect = 0;
            if (!VirtualProtect(reinterpret_cast<void*>(site), len, PAGE_EXECUTE_READWRITE, &oldProtect))
                return false;
            std::memcpy(reinterpret_cast<void*>(site), data, len);
            FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(site), len);
            DWORD ignored = 0;
            VirtualProtect(reinterpret_cast<void*>(site), len, oldProtect, &ignored);
            return true;
        }

        std::vector<uint8_t> JmpPayload(uint32_t site, uint32_t target, size_t len)
        {
            std::vector<uint8_t> buf(len, 0x90);
            buf[0] = 0xE9;
            const int32_t rel = static_cast<int32_t>(target) - static_cast<int32_t>(site + 5);
            std::memcpy(&buf[1], &rel, 4);
            return buf;
        }

        // Executable trampoline: the copied prologue bytes + a jmp back to
        // resumeAt (the instruction after the bytes the entry detour replaced).
        void* AllocTrampoline(uint32_t source, size_t copiedLen, uint32_t resumeAt)
        {
            void* mem = VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
            if (!mem)
                return nullptr;
            std::memcpy(mem, reinterpret_cast<const void*>(source), copiedLen);
            uint8_t* tail = static_cast<uint8_t*>(mem) + copiedLen;
            tail[0] = 0xE9;
            const int32_t rel = static_cast<int32_t>(resumeAt) - static_cast<int32_t>(reinterpret_cast<uintptr_t>(tail) + 5);
            std::memcpy(tail + 1, &rel, 4);
            FlushInstructionCache(GetCurrentProcess(), mem, copiedLen + 5);
            return mem;
        }

        // S5 visibility memo: SceneNode::_findVisibleObjects prologue bytes
        // (push ebp; mov ebp,esp; push ecx; push ebx; mov ebx,ecx).
        bool VisMemoPrologueMatches(uint32_t addr)
        {
            static const uint8_t kPrologue[7] = { 0x55, 0x8B, 0xEC, 0x51, 0x53, 0x8B, 0xD9 };
            __try
            {
                return std::memcmp(reinterpret_cast<const void*>(static_cast<uintptr_t>(addr)), kPrologue,
                                   sizeof(kPrologue)) == 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool Install(HMODULE ogre)
        {
            uint32_t sceneNodeUpdate = 0, nodeUpdate = 0, updateBounds = 0;
            uint32_t findVisible = 0, boundsChildrenHead = 0, visibleAdvance = 0;
            uint32_t cameraRenderScene = 0;
            const HookEngine::EngineRow rows[] = {
                {"OgreSceneNodeUpdate", &sceneNodeUpdate},
                {"OgreNodeUpdate", &nodeUpdate},
                {"OgreSceneNodeUpdateBounds", &updateBounds},
                {"OgreSceneNodeFindVisibleObjects", &findVisible},
                {"OgreSceneNodeBoundsChildrenHead", &boundsChildrenHead},
                {"OgreSceneNodeVisibleChildrenAdvance", &visibleAdvance},
                {"OgreCameraRenderScene", &cameraRenderScene},
            };
            if (!HookEngine::BindModuleRows("Ogre scene shave", ogre, rows))
                return false;

            const auto exportAt = [](HMODULE module, const char* name) -> uint32_t {
                return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(GetProcAddress(module, name)));
            };
            const uint32_t updateExport = exportAt(ogre, "?_update@SceneNode@Ogre@@UAEX_N0@Z");
            const uint32_t boundsExport = exportAt(ogre, "?_updateBounds@SceneNode@Ogre@@UAEXXZ");
            const uint32_t visibleExport = exportAt(
                ogre, "?_findVisibleObjects@SceneNode@Ogre@@UAEXPAVCamera@2@PAVRenderQueue@2@PAUVisibleObjectsBoundsInfo@2@_N33@Z");
            const uint32_t nodeUpdateExport = exportAt(ogre, "?_update@Node@Ogre@@UAEX_N0@Z");
            const uint32_t cameraRenderExport = exportAt(
                ogre, "?_renderScene@Camera@Ogre@@QAEXPAVViewport@2@_N@Z");
            const uint32_t needUpdateExport = exportAt(ogre, "?needUpdate@Node@Ogre@@UAEX_N@Z");
            const uint32_t needUpdateReal = JumpTargetOf(needUpdateExport);
            if (JumpTargetOf(updateExport) != sceneNodeUpdate ||
                JumpTargetOf(boundsExport) != updateBounds ||
                JumpTargetOf(visibleExport) != findVisible ||
                JumpTargetOf(nodeUpdateExport) != nodeUpdate ||
                JumpTargetOf(cameraRenderExport) != cameraRenderScene)
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "[OGRE SHAVE] rows do not match the OgreMain exports; left stock");
                return false;
            }

            const int parts = ShavePartsFromConfig();
            LogShimA(LogLevel::Info, kComponent, "[OGRE SHAVE] mode parts=%d (1=S1 2=S2 4=S3 8=probe 16=S3clean 32=S4setnoop 64=S5visMemo)", parts);
            g_s3RootUpdateReturn = sceneNodeUpdate - 0x242D5;
            g_s3ModeClean = (parts & kPartS3Clean) != 0;
            g_s3Enabled = (parts & (kPartS3 | kPartS3Clean)) != 0;

            // S3 gate epoch source: Root::getSingleton() (export thunk -> real
            // function), mNextFrame read at Root+0xC4.
            if (g_s3Enabled || (parts & kPartVisMemo))
                g_rootGetSingleton = reinterpret_cast<FnRootGetSingleton>(
                    GetProcAddress(ogre, "?getSingleton@Root@Ogre@@SAAAV12@XZ"));
            if (g_s3Enabled && !g_rootGetSingleton)
                LogShimA(LogLevel::Warn, kComponent,
                         "[OGRE SHAVE] Root::getSingleton export missing; S3 gate off (S1/S2 still on)");

            // 1.1.0.194: dirty-origin diagnostic - hook the real Node::needUpdate
            // body (6 whole prologue bytes: push ebp; mov ebp,esp; push esi;
            // mov esi,ecx -> resume at +6). Byte-checked so a different Ogre
            // build leaves it unhooked rather than corrupting the function.
            // 1.1.0.200 (perf): RETIRED from the default install - the 1.1.0.194
            // sample put 0.26% of the game thread in this diagnostic hook's
            // per-call tallies (caller RTTI + 128-node scan); its answer
            // (Bone/setOrientation/setPosition/setScale re-dirty the tree, and
            // the s3 refusals are cheap partial walks) is recorded. Opt back in
            // with OPENSHIM_NEEDUPDATE_DIAG=1.
            if (g_s3Enabled && needUpdateReal != 0 &&
                GetEnvironmentVariableA("OPENSHIM_NEEDUPDATE_DIAG", nullptr, 0) != 0)
            {
                if (NeedUpdatePrologueMatches(needUpdateReal))
                {
                    void* tramp = AllocTrampoline(needUpdateReal, 6, needUpdateReal + 6);
                    if (tramp != nullptr)
                    {
                        std::vector<uint8_t> nuPayload = JmpPayload(needUpdateReal,
                            static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&HookNodeNeedUpdate)), 6);
                        if (WriteCode(needUpdateReal, nuPayload.data(), nuPayload.size()))
                        {
                            g_needUpdateReal = reinterpret_cast<FnNodeNeedUpdate>(tramp);
                            LogShimA(LogLevel::Info, kComponent, "[OGRE SHAVE] needUpdate diagnostic hooked at 0x%08X",
                                     needUpdateReal);
                        }
                    }
                }
                else
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "[OGRE SHAVE] needUpdate prologue bytes differ at 0x%08X; diagnostic off", needUpdateReal);
                }
            }
            else if (g_s3Enabled)
            {
                LogShimA(LogLevel::Warn, kComponent, "[OGRE SHAVE] needUpdate export missing; diagnostic off");
            }

            g_nodeUpdate = reinterpret_cast<FnNodeUpdate>(static_cast<uintptr_t>(nodeUpdate));
            g_updateBounds = reinterpret_cast<FnUpdateBounds>(static_cast<uintptr_t>(updateBounds));
            g_backBoundsChildrenHead = boundsChildrenHead + 9;
            g_backVisibleAdvance = visibleAdvance + 5;

            // S1: replace SceneNode::_update's whole 0x1E-byte body with a jmp.
            const uint32_t hookUpdate = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&HookSceneNodeUpdate));
            const uint32_t stubBounds = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&StubBoundsChildrenHead));
            const uint32_t stubVisible = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&StubVisibleChildrenAdvance));

            // S2 first (so a failure leaves the update function stock), then S1.
            if (parts & kPartS2)
            {
                std::vector<uint8_t> headPayload = JmpPayload(boundsChildrenHead, stubBounds, 9);
                if (!WriteCode(boundsChildrenHead, headPayload.data(), headPayload.size()))
                {
                    LogShimA(LogLevel::Warn, kComponent, "[OGRE SHAVE] could not patch the bounds child loop; left stock");
                    return false;
                }
                std::vector<uint8_t> advancePayload = JmpPayload(visibleAdvance, stubVisible, 5);
                if (!WriteCode(visibleAdvance, advancePayload.data(), advancePayload.size()))
                {
                    LogShimA(LogLevel::Warn, kComponent, "[OGRE SHAVE] could not patch the visible child advance; left stock");
                    return false;
                }
            }
            if (parts & kPartS1)
            {
                std::vector<uint8_t> updatePayload = JmpPayload(sceneNodeUpdate, hookUpdate, 0x1E);
                if (!WriteCode(sceneNodeUpdate, updatePayload.data(), updatePayload.size()))
                {
                    LogShimA(LogLevel::Warn, kComponent, "[OGRE SHAVE] could not patch SceneNode::_update; left stock");
                    return false;
                }
            }
            // S4: the three virtual Node transform setters (body RVAs come from
            // their export thunks; 6 whole prologue bytes: push ebp; mov ebp,esp;
            // mov edx,[ebp+8] -> trampoline resumes at +6).
            if (parts & kPartSetNoop)
            {
                const uint32_t setPositionExport = exportAt(ogre, "?setPosition@Node@Ogre@@UAEXABVVector3@2@@Z");
                const uint32_t setOrientationExport = exportAt(ogre, "?setOrientation@Node@Ogre@@UAEXABVQuaternion@2@@Z");
                const uint32_t setScaleExport = exportAt(ogre, "?setScale@Node@Ogre@@UAEXABVVector3@2@@Z");
                const auto installSetter = [&](uint32_t body, void* hook) -> void* {
                    constexpr size_t kPrologueLen = 6;
                    if (body == 0 || !SetterPrologueMatches(body))
                        return nullptr;
                    void* tramp = AllocTrampoline(body, kPrologueLen, body + kPrologueLen);
                    if (!tramp)
                        return nullptr;
                    std::vector<uint8_t> payload = JmpPayload(body,
                        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(hook)), kPrologueLen);
                    if (!WriteCode(body, payload.data(), payload.size()))
                        return nullptr;
                    return tramp;
                };
                const uint32_t posBody = JumpTargetOf(setPositionExport);
                const uint32_t oriBody = JumpTargetOf(setOrientationExport);
                const uint32_t scaleBody = JumpTargetOf(setScaleExport);
                void* posTramp = installSetter(posBody, reinterpret_cast<void*>(&HookNodeSetPosition));
                void* oriTramp = installSetter(oriBody, reinterpret_cast<void*>(&HookNodeSetOrientation));
                void* scaleTramp = installSetter(scaleBody, reinterpret_cast<void*>(&HookNodeSetScale));
                if (posTramp)
                    g_setPositionNext = reinterpret_cast<FnNodeSetVec3>(posTramp);
                if (oriTramp)
                    g_setOrientationNext = reinterpret_cast<FnNodeSetQuat>(oriTramp);
                if (scaleTramp)
                    g_setScaleNext = reinterpret_cast<FnNodeSetVec3>(scaleTramp);
                LogShimA(LogLevel::Info, kComponent,
                         "[OGRE SHAVE] S4 transform setter no-op: setPosition 0x%08X %hs, setOrientation 0x%08X %hs, setScale 0x%08X %hs",
                         posBody, posTramp ? "on" : "off", oriBody, oriTramp ? "on" : "off", scaleBody,
                         scaleTramp ? "on" : "off");
            }
            // S5: visibility-walk memo (1.1.0.290). The recording rides the
            // RenderQueue::processVisibleObject detour installed by
            // ogre_entity_frustum_cull.cpp; g_OgreVisibleRecorderArmed turns true
            // on that detour's first call, so an order without the detour simply
            // never memoizes (full walk every pass, stock behaviour).
            if ((parts & kPartVisMemo) && g_rootGetSingleton != nullptr)
            {
                g_visProcessVisibleObject = reinterpret_cast<FnRenderQueueProcessVisibleObject>(
                    GetProcAddress(ogre, "?processVisibleObject@RenderQueue@Ogre@@QAEXPAVMovableObject@2@PAVCamera@2@_NPAUVisibleObjectsBoundsInfo@2@@Z"));
                const bool prologueOk = VisMemoPrologueMatches(findVisible);
                if (prologueOk && g_visProcessVisibleObject != nullptr)
                {
                    void* const tramp = AllocTrampoline(findVisible, 7, findVisible + 7);
                    std::vector<uint8_t> payload = JmpPayload(findVisible,
                        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&HookSceneNodeFindVisibleObjects)), 7);
                    if (tramp != nullptr && WriteCode(findVisible, payload.data(), payload.size()))
                    {
                        g_findVisibleNext = reinterpret_cast<FnFindVisibleObjects>(tramp);
                        g_visMemoEnabled = true;
                        LogShimA(LogLevel::Info, kComponent, "[OGRE SHAVE] S5 visibility memo hooked at 0x%08X", findVisible);
                    }
                    else
                    {
                        if (tramp != nullptr)
                            VirtualFree(tramp, 0, MEM_RELEASE);
                        LogShimA(LogLevel::Warn, kComponent, "[OGRE SHAVE] S5 visibility memo could not patch 0x%08X; off", findVisible);
                    }
                }
                else
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "[OGRE SHAVE] S5 visibility memo prologue/export mismatch at 0x%08X; off", findVisible);
                }
            }
            if (!(parts & kPartProbe))
                return true;

            // S3 probe: Camera::_renderScene entry detour (first 5 bytes are
            // whole instructions: push ebp; mov ebp,esp; push -1; trampoline
            // resumes at +5).
            g_cameraRenderSceneTrampoline = AllocTrampoline(cameraRenderScene, 5, cameraRenderScene + 5);
            if (!g_cameraRenderSceneTrampoline)
            {
                LogShimA(LogLevel::Warn, kComponent, "[OGRE SHAVE] no trampoline for Camera::_renderScene; probe off");
                return true;
            }
            std::vector<uint8_t> renderPayload = JmpPayload(cameraRenderScene,
                static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&HookCameraRenderScene)), 5);
            if (!WriteCode(cameraRenderScene, renderPayload.data(), renderPayload.size()))
            {
                LogShimA(LogLevel::Warn, kComponent, "[OGRE SHAVE] could not patch Camera::_renderScene; probe off");
                return true;
            }
            return true;
        }
    }

    void NoteOgreSceneShaveVisibleObject(void* movableObject)
    {
        VisMemoRecord(movableObject);
    }

    void InstallOgreSceneShaveIfPossible()
    {
        static bool attempted = false;
        if (attempted)
            return;
        HMODULE ogre = GetModuleHandleA("OgreMain.dll");
        if (!ogre)
            return;
        attempted = true;

        if (Disabled())
        {
            LogShimA(LogLevel::Info, kComponent, "[OGRE SHAVE] disabled by OPENSHIM_DISABLE_OGRE_SCENE_SHAVE");
            return;
        }
        if (Install(ogre))
        {
            LogShimA(LogLevel::Info, kComponent,
                     "[OGRE SHAVE] installed: SceneNode::_update clean-subtree skip + 2 children-loop prefetch stubs + S3 once-per-frame root gate");
        }
    }
}
