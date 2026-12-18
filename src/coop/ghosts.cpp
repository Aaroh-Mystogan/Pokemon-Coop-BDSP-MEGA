// Stage 2a: show the other players in your world, as their own trainer.
//
// Each friend on your map is shown with their real trainer model: the same
// outfit and skin tone they picked in their game. This is how the game itself
// shows other players in the Underground (UgOpcManager.CreateCharacter):
//
//   1. look up their outfit: DataManager.GetCharacterDressData(fashion)
//   2. load the model's bundle "persons/field/" + FieldGraphic (append the
//      request, then dispatch it)
//   3. Instantiate the model, set its ColorVariation (skin tone), and move it
//      to where they are; play idle / walk / run like an online player
//
// The model is a plain field character (not registered with the game's entity
// list), so it doesn't block your path, talk, or take part in events.
//
// If their model can't be loaded (unknown outfit, missing bundle, or it takes
// more than 10 s) they're shown as a simple marker figure (a capsule) instead,
// so you can still find each other.
//
// Runs only on the game's main thread (called from the player's OnUpdate hook).

#include <cmath>
#include <cstdio>
#include <cstring>

#include "nn/result.h"
#include "exlaunch.hpp"
#include "externals/BaseEntity.h"
#include "externals/FieldCharacterEntity.h"
#include "externals/GameData/DataManager.h"
#include "externals/SmartPoint/AssetAssistant/AssetManager.h"
#include "externals/System/String.h"
#include "externals/System/Type.h"
#include "externals/UnityEngine/GameObject.h"
#include "externals/UnityEngine/Transform.h"
#include "externals/UnityEngine/_Object.h"
#include "externals/UnityEngine/Vector3.h"
#include "nn/os.h"

#include "coop.hpp"

extern void* (*resolve_unity_method)(const char* signature);

namespace coop {

namespace {
constexpr int32_t kPrimitiveCapsule = 1;
constexpr int32_t kLayerIgnoreRaycast = 2;      // keeps the marker out of the game's ground/obstacle checks
constexpr float kMarkerHeight = 1.2f;           // a bit shorter than a trainer
constexpr uint64_t kTicksPerSecond = 19200000;  // Switch system tick rate
constexpr uint64_t kLoadTimeoutTicks = 10 * kTicksPerSecond;

// Animation indices of a field character, as the game's online players use
// them (OpcController.ANIM_INDEX_*), and how fast counts as walking/running.
constexpr int32_t kAnimIdle = 0, kAnimWalk = 1, kAnimRun = 2;
constexpr float kWalkSpeed = 0.4f;  // world units per second
constexpr float kRunSpeed = 4.5f;
constexpr float kAnimBlend = 0.2f;  // seconds to cross-fade between animations

// Game functions (addresses from the game's code dump). il2cpp methods take a
// trailing MethodInfo*, which these don't use; we pass nullptr.
constexpr uintptr_t kDispatchRequests = 0x22dc320;      // AssetManager.DispatchRequests(callback)
constexpr uintptr_t kGetAssetBundleRequest = 0x22e7b70; // AssetRequestOperation.get_assetBundleRequest
constexpr uintptr_t kGetCache = 0x22dcde0;              // AssetBundleRequestItem.get_cache
constexpr uintptr_t kObjectGetName = 0x2685f80;         // UnityEngine.Object.get_name
constexpr uintptr_t kInstantiate = 0x268aa90;           // UnityEngine.Object.Instantiate(Object)
constexpr uintptr_t kColorVariationTypeInfo = 0x4c5a180;
constexpr size_t kRequestStatus = 0x10;                 // AssetBundleRequestItem.<status>
constexpr int32_t kStatusComplete = 13;
constexpr size_t kCacheLoadedAssets = 0x38;             // AssetBundleCache._loadedAssets
constexpr size_t kColorVariationIndex = 0x18;           // ColorVariation.ColorIndex

template <typename Fn>
Fn gameFn(uintptr_t offset) {
    return reinterpret_cast<Fn>(exl::util::modules::GetTargetOffset(offset));
}

using CreatePrimitiveFn = UnityEngine::GameObject::Object* (*)(int32_t type);
using SetLayerFn = void (*)(UnityEngine::GameObject::Object* self, int32_t layer);

CreatePrimitiveFn gCreatePrimitive = nullptr;
SetLayerFn gSetLayer = nullptr;
bool gResolved = false;

enum class Look : uint8_t { None, Loading, Model, Marker };

struct Ghost {
    uint16_t id = 0;
    Look look = Look::None;
    uint16_t fashion = 0;
    uint8_t color = 0;
    // Loading the model
    void* op = nullptr;                        // AssetRequestOperation
    System::String::Object* bundle = nullptr;  // kept so we can release it
    char assetName[48] = {};
    uint64_t loadStart = 0;
    // What's shown
    UnityEngine::GameObject::Object* go = nullptr;
    FieldCharacterEntity::Object* entity = nullptr;
    int32_t anim = -1;
    float x = 0, y = 0, z = 0, yaw = 0;
    float speed = 0;  // smoothed, world units per second
};
Ghost gGhosts[kMaxRemote];

void resolveOnce() {
    if (gResolved) return;
    gResolved = true;
    gCreatePrimitive = reinterpret_cast<CreatePrimitiveFn>(
        resolve_unity_method("UnityEngine.GameObject::CreatePrimitive(UnityEngine.PrimitiveType)"));
    gSetLayer = reinterpret_cast<SetLayerFn>(resolve_unity_method("UnityEngine.GameObject::set_layer(System.Int32)"));
    Log(gCreatePrimitive ? "Player markers ready" : "Player markers unavailable (CreatePrimitive not found)");
}

// A Unity object whose native side was destroyed (e.g. on a scene change) keeps
// its managed wrapper but m_CachedPtr becomes 0.
bool alive(void* obj) {
    return obj != nullptr && reinterpret_cast<UnityEngine::_Object::Object*>(obj)->fields.m_CachedPtr != 0;
}

bool stringIs(System::String::Object* s, const char* ascii) {
    if (s == nullptr) return false;
    int32_t len = s->fields.m_stringLength;
    if (len != static_cast<int32_t>(strlen(ascii))) return false;
    const uint16_t* c = reinterpret_cast<const uint16_t*>(&s->fields.m_firstChar);
    for (int32_t i = 0; i < len; i++) {
        if (c[i] != static_cast<uint8_t>(ascii[i])) return false;
    }
    return true;
}

void toAscii(System::String::Object* s, char* out, size_t cap) {
    out[0] = 0;
    if (s == nullptr || cap == 0) return;
    int32_t len = s->fields.m_stringLength;
    const uint16_t* c = reinterpret_cast<const uint16_t*>(&s->fields.m_firstChar);
    size_t n = 0;
    for (int32_t i = 0; i < len && n + 1 < cap; i++) out[n++] = c[i] < 128 ? static_cast<char>(c[i]) : '?';
    out[n] = 0;
}

UnityEngine::Vector3::Object vec(float x, float y, float z) {
    UnityEngine::Vector3::Object v{};
    v.fields.x = x;
    v.fields.y = y;
    v.fields.z = z;
    return v;
}

void releaseBundle(Ghost& g) {
    if (g.bundle != nullptr) SmartPoint::AssetAssistant::AssetManager::UnloadAssetBundle(g.bundle);
    g.bundle = nullptr;
    g.op = nullptr;
}

void destroyGhost(Ghost& g) {
    if (alive(g.go)) UnityEngine::_Object::Destroy(reinterpret_cast<UnityEngine::_Object::Object*>(g.go));
    // A request still loading can't be cancelled; releasing it mid-load could
    // free the bundle under the loader, so we leave that one reference.
    if (g.look != Look::Loading) releaseBundle(g);
    g = Ghost{};
}

// ---------------------------------------------------------------- the marker (fallback)

void showMarker(Ghost& g) {
    g.look = Look::Marker;
    g.go = nullptr;
    g.entity = nullptr;
    if (gCreatePrimitive == nullptr) return;
    auto* go = gCreatePrimitive(kPrimitiveCapsule);
    if (go == nullptr) return;
    if (gSetLayer) gSetLayer(go, kLayerIgnoreRaycast);
    if (auto* t = go->get_transform()) t->set_localScale(vec(0.5f, kMarkerHeight * 0.5f, 0.5f));  // capsule is 2 units tall
    g.go = go;
}

// ---------------------------------------------------------------- the trainer model

// Starts loading the friend's outfit. Returns false if there's nothing to load.
bool startModel(Ghost& g) {
    GameData::DataManager::getClass()->initIfNeeded();
    auto* dress = GameData::DataManager::GetCharacterDressData(g.fashion);
    if (dress == nullptr) {
        Log("No outfit %d in the game's data", g.fashion);
        return false;
    }
    auto* graphic = reinterpret_cast<System::String::Object*>(dress->fields.FieldGraphic);
    toAscii(graphic, g.assetName, sizeof(g.assetName));
    if (g.assetName[0] == 0) return false;

    char path[80];
    snprintf(path, sizeof(path), "persons/field/%s", g.assetName);
    SmartPoint::AssetAssistant::AssetManager::getClass()->initIfNeeded();
    g.bundle = System::String::Create(path);
    g.op = SmartPoint::AssetAssistant::AssetManager::AppendAssetBundleRequest(g.bundle, true, nullptr, nullptr);
    if (g.op == nullptr) {
        g.bundle = nullptr;
        return false;
    }
    // Appending only queues the request; dispatching starts it (the game does
    // the same with no callback, e.g. UgResManager.DispathAsset, and then waits
    // on the operation Append returned).
    gameFn<void* (*)(void*, const void*)>(kDispatchRequests)(nullptr, nullptr);
    g.look = Look::Loading;
    g.loadStart = svcGetSystemTick();
    return true;
}

// The model's GameObject from the loaded bundle. The Underground takes the
// first GameObject in it; we prefer the one named like the outfit's
// FieldGraphic and fall back to the first, which is the same thing in practice.
UnityEngine::GameObject::Object* findPrefab(Ghost& g) {
    void* request = gameFn<void* (*)(void*, const void*)>(kGetAssetBundleRequest)(g.op, nullptr);
    if (request == nullptr) return nullptr;
    void* cache = gameFn<void* (*)(void*, const void*)>(kGetCache)(request, nullptr);
    if (cache == nullptr) return nullptr;
    // An il2cpp array: klass, monitor, bounds, max_length, then the items.
    struct ObjectArray {
        void* klass;
        void* monitor;
        void* bounds;
        uint64_t max_length;
        Il2CppObject* items[1];
    };
    auto* assets = *reinterpret_cast<ObjectArray**>(reinterpret_cast<uint8_t*>(cache) + kCacheLoadedAssets);
    if (assets == nullptr) return nullptr;

    auto* goClass = UnityEngine::GameObject::getClass();
    auto** items = assets->items;
    UnityEngine::GameObject::Object* first = nullptr;
    for (uint64_t i = 0; i < assets->max_length && i < 256; i++) {
        Il2CppObject* o = items[i];
        if (o == nullptr || reinterpret_cast<void*>(o->klass) != reinterpret_cast<void*>(goClass)) continue;
        auto* go = reinterpret_cast<UnityEngine::GameObject::Object*>(o);
        if (first == nullptr) first = go;
        auto* name = gameFn<System::String::Object* (*)(void*, const void*)>(kObjectGetName)(o, nullptr);
        if (stringIs(name, g.assetName)) return go;
    }
    return first;
}

void setSkinTone(UnityEngine::GameObject::Object* go, uint8_t color) {
    auto* klass = *reinterpret_cast<Il2CppClass**>(exl::util::modules::GetTargetOffset(kColorVariationTypeInfo));
    if (klass == nullptr) return;
    System::RuntimeTypeHandle::Object handle{};
    handle.fields.value = &klass->_1.byval_arg;
    using GetComponentFn = void* (*)(void*, System::Type::Object*, const void*);
    void* cv = gameFn<GetComponentFn>(0x26a8240)(go, System::Type::GetTypeFromHandle(handle), nullptr);  // GameObject.GetComponent(Type)
    if (cv != nullptr) *reinterpret_cast<int32_t*>(reinterpret_cast<uint8_t*>(cv) + kColorVariationIndex) = color;
}

// Called every frame while loading. Ends in Look::Model or Look::Marker.
void continueLoading(Ghost& g, const RemotePlayer& rp) {
    // Done when the bundle request's status reaches Complete (13), the same
    // check UgResManager.DispathAsset makes before using the models.
    void* request = gameFn<void* (*)(void*, const void*)>(kGetAssetBundleRequest)(g.op, nullptr);
    int32_t status = request ? *reinterpret_cast<int32_t*>(reinterpret_cast<uint8_t*>(request) + kRequestStatus) : -1;
    if (status != kStatusComplete) {
        if (svcGetSystemTick() - g.loadStart > kLoadTimeoutTicks) {
            Log("Loading %s's outfit (%s) took too long; showing a marker", rp.name, g.assetName);
            g.bundle = nullptr;  // still in flight: leave its reference (see destroyGhost)
            g.op = nullptr;
            showMarker(g);
        }
        return;
    }

    auto* prefab = findPrefab(g);
    auto* go = prefab ? reinterpret_cast<UnityEngine::GameObject::Object*>(
                            gameFn<void* (*)(void*, const void*)>(kInstantiate)(prefab, nullptr))
                      : nullptr;
    if (go == nullptr) {
        Log("Couldn't load %s's outfit (%s); showing a marker", rp.name, g.assetName);
        releaseBundle(g);
        showMarker(g);
        return;
    }
    g.go = go;
    g.entity = go->GetComponent<FieldCharacterEntity>(FieldCharacterEntity::getClass());
    if (g.entity != nullptr) g.entity->fields.IsIgnorePlayerCollision = true;
    setSkinTone(go, g.color);
    go->SetActive(true);  // the Union Room activates its copies too
    g.look = Look::Model;
    g.anim = -1;
    Log("Showing %s as their trainer (%s)", rp.name[0] ? rp.name : "a player", g.assetName);
}

// ---------------------------------------------------------------- placing

void place(Ghost& g) {
    if (!alive(g.go)) return;
    if (g.look == Look::Model && g.entity != nullptr) {
        auto* e = reinterpret_cast<BaseEntity*>(g.entity);
        e->SetPositionDirect(vec(g.x, g.y, g.z));
        e->SetYawAngleDirect(g.yaw);

        auto* anim = g.entity->fields._animationPlayer;
        int32_t want = g.speed >= kRunSpeed ? kAnimRun : (g.speed >= kWalkSpeed ? kAnimWalk : kAnimIdle);
        if (anim != nullptr && want != g.anim) {
            anim->Play(want, kAnimBlend, 0.0f);
            g.anim = want;
        }
        return;
    }
    auto* t = g.go->get_transform();
    if (t == nullptr) return;
    float lift = g.look == Look::Marker ? kMarkerHeight * 0.5f : 0.0f;  // capsule pivot is its middle
    t->set_position(vec(g.x, g.y + lift, g.z));
    t->set_localEulerAngles(vec(0, g.yaw, 0));
}

Ghost* spawn(const RemotePlayer& rp) {
    Ghost* slot = nullptr;
    for (auto& g : gGhosts) {
        if (g.look == Look::None) {
            slot = &g;
            break;
        }
    }
    if (slot == nullptr) return nullptr;
    slot->id = rp.id;
    slot->fashion = rp.fashion;
    slot->color = rp.color;
    slot->x = rp.x, slot->y = rp.y, slot->z = rp.z, slot->yaw = rp.yaw;
    if (!rp.hasLook || !startModel(*slot)) {
        showMarker(*slot);
        Log("Showing %s on your map", rp.name[0] ? rp.name : "a player");
    }
    place(*slot);
    return slot;
}

float lerpAngle(float a, float b, float t) {
    float d = std::fmod(b - a + 540.0f, 360.0f) - 180.0f;  // shortest way round
    return a + d * t;
}
}  // namespace

void UpdateGhosts(int32_t myZone, float deltaTime) {
    resolveOnce();

    RemotePlayer remote[kMaxRemote];
    int n = GetRemotePlayers(remote, kMaxRemote);
    uint64_t now = svcGetSystemTick();

    // Remove friends who left, changed map, went quiet, changed outfit (shown
    // again with the new one), or whose object Unity destroyed (scene change).
    for (auto& g : gGhosts) {
        if (g.look == Look::None) continue;
        bool keep = false;
        for (int i = 0; i < n; i++) {
            const auto& rp = remote[i];
            if (rp.id == g.id && rp.hasPos && rp.zone == myZone && now - rp.lastUpdateTick < 3 * kTicksPerSecond &&
                (!rp.hasLook || (rp.fashion == g.fashion && rp.color == g.color)))
                keep = true;
        }
        bool gone = (g.look == Look::Model || g.look == Look::Marker) && g.go != nullptr && !alive(g.go);
        if (!keep || gone) destroyGhost(g);
    }

    float t = deltaTime * 12.0f;  // smooth out the 20 Hz updates
    if (t > 1.0f || t <= 0.0f) t = 1.0f;
    for (int i = 0; i < n; i++) {
        const auto& rp = remote[i];
        if (!rp.hasPos || rp.zone != myZone || now - rp.lastUpdateTick >= 3 * kTicksPerSecond) continue;
        Ghost* g = nullptr;
        for (auto& x : gGhosts) {
            if (x.look != Look::None && x.id == rp.id) g = &x;
        }
        if (g == nullptr) {
            spawn(rp);
            continue;
        }
        if (g->look == Look::Loading) continueLoading(*g, rp);

        float dx = rp.x - g->x, dz = rp.z - g->z;
        float moved = 0;
        if (dx * dx + dz * dz > 25.0f) {  // teleported/warped: snap instead of sliding
            g->x = rp.x, g->y = rp.y, g->z = rp.z;
        } else {
            moved = std::sqrt(dx * dx + dz * dz) * t;
            g->x += dx * t;
            g->y += (rp.y - g->y) * t;
            g->z += dz * t;
        }
        if (deltaTime > 0) g->speed += (moved / deltaTime - g->speed) * (t < 0.5f ? t : 0.5f);
        g->yaw = lerpAngle(g->yaw, rp.yaw, t);
        place(*g);
    }
}

void ClearGhosts() {
    for (auto& g : gGhosts) destroyGhost(g);
}

// ---------------------------------------------------------------- name tags and your marker

namespace {
constexpr float kHeadHeight = 1.45f;  // world units from the feet to just above a trainer's head
constexpr uint64_t kNameplateMaxAgeTicks = kTicksPerSecond / 4;
constexpr uintptr_t kCameraGetMain = 0x26a6460;       // Camera.get_main
constexpr uintptr_t kWorldToScreenPoint = 0x26a5f90;  // Camera.WorldToScreenPoint(Vector3)
constexpr uintptr_t kScreenGetWidth = 0x2995d80;      // Screen.get_width
constexpr uintptr_t kScreenGetHeight = 0x2995dc0;     // Screen.get_height

struct V3 {
    float x, y, z;
};  // returned and passed in s0-s2 (a homogeneous float aggregate)

nn::os::MutexType gPlateMutex;
bool gPlateMutexReady = false;
Nameplate gPlates[kMaxNameplates];
int gPlateCount = 0;
uint64_t gPlateTick = 0;

void ensurePlateMutex() {
    if (!gPlateMutexReady) {
        nn::os::InitializeMutex(&gPlateMutex, false, 0);
        gPlateMutexReady = true;
    }
}

// World point -> 0..1 screen position from the top-left. `behind` is true
// when it's behind the camera (then the position is mirrored).
void projectRaw(void* cam, float w, float h, float x, float y, float z, float& sx, float& sy, bool& behind) {
    V3 p = gameFn<V3 (*)(void*, V3, const void*)>(kWorldToScreenPoint)(cam, V3{x, y, z}, nullptr);
    behind = p.z <= 0.1f;
    sx = p.x / w;
    sy = 1.0f - p.y / h;  // Unity's screen origin is the bottom-left
}

// False when it's behind the camera or off screen.
bool project(void* cam, float w, float h, float x, float y, float z, float& sx, float& sy) {
    bool behind;
    projectRaw(cam, w, h, x, y, z, sx, sy, behind);
    return !behind && sx > -0.1f && sx < 1.1f && sy > -0.1f && sy < 1.1f;
}

// A friend you can't see: put an arrow on the screen's edge pointing at them.
void edgeArrow(float sx, float sy, bool behind, Nameplate& pl) {
    float dx = sx - 0.5f, dy = sy - 0.5f;
    if (behind) dx = -dx, dy = -dy;  // behind you: the projection is mirrored
    if (std::fabs(dx) < 1e-3f && std::fabs(dy) < 1e-3f) dy = 0.5f;  // straight behind: point down
    // Scale the direction until it touches a box a little inside the screen.
    float tx = std::fabs(dx) > 1e-4f ? 0.44f / std::fabs(dx) : 1e9f;
    float ty = std::fabs(dy) > 1e-4f ? 0.40f / std::fabs(dy) : 1e9f;
    float t = tx < ty ? tx : ty;
    pl.x = 0.5f + dx * t;
    pl.y = 0.5f + dy * t;
    pl.dx = dx;
    pl.dy = dy;
    pl.edge = true;
}
}  // namespace

void UpdateNameplates(float myX, float myY, float myZ) {
    ensurePlateMutex();
    Nameplate plates[kMaxNameplates];
    int n = 0;

    void* cam = gameFn<void* (*)(const void*)>(kCameraGetMain)(nullptr);
    float w = static_cast<float>(gameFn<int32_t (*)(const void*)>(kScreenGetWidth)(nullptr));
    float h = static_cast<float>(gameFn<int32_t (*)(const void*)>(kScreenGetHeight)(nullptr));
    if (alive(cam) && w > 0 && h > 0 && IsConnected()) {
        Nameplate& me = plates[n];
        if (project(cam, w, h, myX, myY + kHeadHeight, myZ, me.x, me.y)) {
            me.name[0] = 0;
            me.self = true;
            me.edge = false;
            me.dx = me.dy = 0;
            me.meters = 0;
            n++;
        }

        RemotePlayer remote[kMaxRemote];
        int count = GetRemotePlayers(remote, kMaxRemote);
        for (auto& g : gGhosts) {
            if ((g.look != Look::Model && g.look != Look::Marker) || !alive(g.go) || n >= kMaxNameplates) continue;
            const char* name = "Player";
            for (int i = 0; i < count; i++) {
                if (remote[i].id == g.id && remote[i].name[0]) name = remote[i].name;
            }
            Nameplate& pl = plates[n];
            float sx, sy;
            bool behind;
            projectRaw(cam, w, h, g.x, g.y + kHeadHeight, g.z, sx, sy, behind);
            bool onScreen = !behind && sx > 0.02f && sx < 0.98f && sy > 0.04f && sy < 0.98f;
            if (onScreen) {
                pl.x = sx, pl.y = sy;
                pl.edge = false;
                pl.dx = pl.dy = 0;
            } else {
                edgeArrow(sx, sy, behind, pl);
            }
            float ddx = g.x - myX, ddz = g.z - myZ;
            pl.meters = static_cast<int32_t>(std::sqrt(ddx * ddx + ddz * ddz) + 0.5f);
            strncpy(pl.name, name, sizeof(pl.name) - 1);
            pl.name[sizeof(pl.name) - 1] = 0;
            pl.self = false;
            n++;
        }
    }

    nn::os::LockMutex(&gPlateMutex);
    memcpy(gPlates, plates, sizeof(Nameplate) * n);
    gPlateCount = n;
    gPlateTick = svcGetSystemTick();
    nn::os::UnlockMutex(&gPlateMutex);
}

int GetNameplates(Nameplate* out, int max) {
    ensurePlateMutex();
    nn::os::LockMutex(&gPlateMutex);
    int n = 0;
    // The field stops updating in battles, menus and scene changes: hide the
    // tags then instead of leaving them floating where they were.
    if (svcGetSystemTick() - gPlateTick < kNameplateMaxAgeTicks) {
        n = gPlateCount < max ? gPlateCount : max;
        memcpy(out, gPlates, sizeof(Nameplate) * n);
    }
    nn::os::UnlockMutex(&gPlateMutex);
    return n;
}

}  // namespace coop
