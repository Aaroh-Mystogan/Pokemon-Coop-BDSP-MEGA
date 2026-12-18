// "Where is everyone": the town or route each player in your room is on.
//
// The server's ROOM_ROSTER says which map (zone ID) everyone is on; this turns
// the IDs into the names the game itself shows when you enter an area:
//   GameManager.mapInfo.ZoneData[zone].PokePlaceName -> a label in the
//   "dp_fld_areaname" message file -> MessageManager.GetNameMessage
// (the same path as the script command EvCmdZoneName).
//
// WhereTick runs on the main thread (game calls); the overlay reads the list
// with GetWhere and shows it while chat is open or after pressing Tab.

#include <cstdio>
#include <cstring>

#include "nn/result.h"
#include "exlaunch.hpp"
#include "externals/Dpr/Message/MessageManager.h"
#include "externals/GameManager.h"
#include "externals/System/String.h"
#include "nn/os.h"

#include "coop.hpp"

namespace coop {

void Utf16ToAscii(const void* chars, int32_t len, char* out, size_t cap) {
    if (cap == 0) return;
    const uint16_t* c = static_cast<const uint16_t*>(chars);
    size_t n = 0;
    for (int32_t i = 0; i < len && n + 1 < cap; i++) {
        uint16_t ch = c[i];
        char a = '?';
        if (ch >= 0x20 && ch < 0x7f) {
            a = static_cast<char>(ch);
        } else if (ch == 0xa0 || ch == 0x3000) {
            a = ' ';
        } else if (ch >= 0xc0 && ch <= 0xff) {  // Latin-1 letters without their accents (é -> e)
            static const char kFold[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYPsaaaaaaaceeeeiiiidnooooo/ouuuuypy";
            a = kFold[ch - 0xc0];
        } else if (ch == 0x2019 || ch == 0x2018) {
            a = '\'';
        } else if (ch == 0x2642 || ch == 0x2640) {  // ♂ ♀ (Nidoran)
            a = ch == 0x2642 ? 'M' : 'F';
        } else if (ch == '\n' || ch == '\r') {
            a = ' ';
        }
        out[n++] = a;
    }
    out[n] = 0;
}

void StringToAscii(void* str, char* out, size_t cap) {
    if (cap == 0) return;
    out[0] = 0;
    auto* s = static_cast<System::String::Object*>(str);
    if (s == nullptr) return;
    Utf16ToAscii(&s->fields.m_firstChar, s->fields.m_stringLength, out, cap);
}

namespace {
constexpr size_t kZoneDataOffset = 0x18;  // MapInfo.ZoneData (array)
constexpr size_t kArrayLength = 0x18, kArrayItems = 0x20;
constexpr size_t kPokePlaceName = 0x20;  // MapInfo.SheetZoneData.PokePlaceName (label)

struct CachedZone {
    int32_t zone;
    char name[40];
};
CachedZone gZones[48];
int gZoneCount = 0, gZoneNext = 0;

System::String::Object* gAreaFile = nullptr;

// Main thread only (calls into the game).
void lookupZone(int32_t zone, char* out, size_t cap) {
    snprintf(out, cap, "map %d", zone);
    auto* info = GameManager::get_mapInfo();
    if (info == nullptr || zone < 0) return;
    auto* zones = *reinterpret_cast<uint8_t**>(reinterpret_cast<uint8_t*>(info) + kZoneDataOffset);
    if (zones == nullptr) return;
    uint64_t count = *reinterpret_cast<uint64_t*>(zones + kArrayLength);
    if (static_cast<uint64_t>(zone) >= count) return;  // get_Item would throw: check ourselves
    auto* data = reinterpret_cast<uint8_t**>(zones + kArrayItems)[zone];
    if (data == nullptr) return;
    auto* label = *reinterpret_cast<System::String::Object**>(data + kPokePlaceName);
    if (label == nullptr || label->fields.m_stringLength == 0) return;

    auto* mm = Dpr::Message::MessageManager::get_Instance();
    if (mm == nullptr) return;
    if (gAreaFile == nullptr) gAreaFile = System::String::Create("dp_fld_areaname");
    auto* text = mm->GetNameMessage(gAreaFile, label);
    char name[40];
    StringToAscii(text, name, sizeof(name));
    if (name[0] != 0) snprintf(out, cap, "%s", name);
}

const char* zoneName(int32_t zone) {
    for (int i = 0; i < gZoneCount; i++) {
        if (gZones[i].zone == zone) return gZones[i].name;
    }
    CachedZone& slot = gZones[gZoneNext];
    gZoneNext = (gZoneNext + 1) % static_cast<int>(sizeof(gZones) / sizeof(gZones[0]));
    if (gZoneCount < static_cast<int>(sizeof(gZones) / sizeof(gZones[0]))) gZoneCount++;
    slot.zone = zone;
    lookupZone(zone, slot.name, sizeof(slot.name));
    return slot.name;
}

nn::os::MutexType gWhereMutex;
bool gWhereReady = false;
WhereEntry gWhere[kMaxRoster];
int gWhereCount = 0;
uint32_t gWhereTick = 0;

void ensureWhereMutex() {
    if (!gWhereReady) {
        nn::os::InitializeMutex(&gWhereMutex, false, 0);
        gWhereReady = true;
    }
}
}  // namespace

void WhereTick(int32_t myZone) {
    ensureWhereMutex();
    if (++gWhereTick % 30 != 0) return;  // twice a second is plenty

    RosterEntry roster[kMaxRoster];
    int n = IsConnected() ? GetRoster(roster, kMaxRoster) : 0;
    WhereEntry list[kMaxRoster];
    int count = 0;
    for (int i = 0; i < n; i++) {
        WhereEntry& e = list[count++];
        snprintf(e.name, sizeof(e.name), "%s", roster[i].name);
        e.self = roster[i].self;
        int32_t zone = e.self ? myZone : roster[i].zone;
        e.inGame = zone >= 0;
        e.sameMap = e.inGame && !e.self && zone == myZone;
        if (e.inGame)
            snprintf(e.place, sizeof(e.place), "%s", zoneName(zone));
        else
            snprintf(e.place, sizeof(e.place), "in the co-op app (game not started)");
    }
    nn::os::LockMutex(&gWhereMutex);
    memcpy(gWhere, list, sizeof(WhereEntry) * count);
    gWhereCount = count;
    nn::os::UnlockMutex(&gWhereMutex);
}

int GetWhere(WhereEntry* out, int max) {
    ensureWhereMutex();
    nn::os::LockMutex(&gWhereMutex);
    int n = gWhereCount < max ? gWhereCount : max;
    memcpy(out, gWhere, sizeof(WhereEntry) * n);
    nn::os::UnlockMutex(&gWhereMutex);
    return n;
}

}  // namespace coop
