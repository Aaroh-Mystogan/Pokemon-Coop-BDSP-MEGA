// Room news: big moments in your game go to the room chat by themselves.
//
//   - you earn a badge                  "[NEWS] earned badge 3 of 8!"
//   - you enter the Hall of Fame        "[NEWS] entered the Hall of Fame!"
//   - you catch a legendary or a shiny  "[NEWS] caught Dialga!" / "caught a shiny Bidoof!"
//   - you hatch a shiny                 "[NEWS] hatched a shiny Riolu!"
//
// It goes out as a normal chat message starting with "[NEWS] ", which the
// overlay shows as one gold line ("Aaroh caught Dialga!").
//
// To avoid announcing old things, the first check after the game boots only
// remembers what you already have (badges, Hall of Fame, everyone in your
// party). A catch counts when a Pokémon you haven't had in your party this
// session shows up right after the game's "Pokémon caught" record went up
// (or "eggs hatched" for hatching), so withdrawing one from a box doesn't
// trigger it. Catches that go straight to a box (full party) aren't seen.
//
// Main thread only (called from the player's OnUpdate hook, ~once a second).

#include <cstdio>
#include <cstring>

#include "nn/result.h"
#include "exlaunch.hpp"
#include "externals/BadgeWork.h"
#include "externals/FlagWork.h"
#include "externals/PlayerWork.h"
#include "externals/Pml/PokeParty.h"
#include "externals/Pml/PokePara/CoreParam.h"
#include "externals/Pml/PokePara/EggCheckType.h"

#include "coop.hpp"

namespace coop {

namespace {
constexpr int kBadges = 8;
constexpr int32_t kRecordCaught = 2;   // RECORD_ID.RECID_CAPTURE_POKE
constexpr int32_t kRecordHatched = 4;  // RECORD_ID.RECID_TAMAGO_HATCHING
constexpr uintptr_t kRecordGet = 0x19a4660;     // RecordWork.Get(RECORD_ID)
constexpr uintptr_t kGetMonsName = 0x24a09d0;   // Pml.Personal.PersonalSystem.GetMonsName(MonsNo)

template <typename Fn>
Fn gameFn(uintptr_t offset) {
    return reinterpret_cast<Fn>(exl::util::modules::GetTargetOffset(offset));
}

uint32_t record(int32_t id) { return gameFn<uint32_t (*)(int32_t, const void*)>(kRecordGet)(id, nullptr); }

bool gHaveBaseline = false;
int gBadgeCount = 0;
bool gGameClear = false;
uint32_t gCaught = 0, gHatched = 0;
uint32_t gTick = 0;

// Pokémon seen in your party this session (species + personality value).
struct Seen {
    uint16_t species;
    uint32_t pid;
};
Seen gSeen[128];
int gSeenCount = 0, gSeenNext = 0;

bool seen(uint16_t species, uint32_t pid) {
    for (int i = 0; i < gSeenCount; i++) {
        if (gSeen[i].species == species && gSeen[i].pid == pid) return true;
    }
    return false;
}

void remember(uint16_t species, uint32_t pid) {
    gSeen[gSeenNext] = {species, pid};
    gSeenNext = (gSeenNext + 1) % static_cast<int>(sizeof(gSeen) / sizeof(gSeen[0]));
    if (gSeenCount < static_cast<int>(sizeof(gSeen) / sizeof(gSeen[0]))) gSeenCount++;
}

int badgeCount() {
    int n = 0;
    for (int i = 0; i < kBadges; i++) n += BadgeWork::IsGet(i) ? 1 : 0;
    return n;
}

void speciesName(uint16_t species, char* out, size_t cap) {
    snprintf(out, cap, "#%d", species);
    void* name = gameFn<void* (*)(int32_t, const void*)>(kGetMonsName)(species, nullptr);
    char ascii[32];
    StringToAscii(name, ascii, sizeof(ascii));
    if (ascii[0] != 0) snprintf(out, cap, "%s", ascii);
}

void announce(const char* text) {
    char line[200];
    snprintf(line, sizeof(line), "[NEWS] %s", text);
    Log("News: %s", text);
    SendChat(line);
}

// Looks for new faces in your party and announces shiny or legendary ones.
void scanParty(bool announceCatches, bool announceHatches) {
    auto* party = PlayerWork::get_playerParty();
    if (party == nullptr) return;
    uint32_t count = party->fields.m_memberCount;
    if (count > 6) count = 6;
    for (uint32_t i = 0; i < count; i++) {
        auto* pp = party->GetMemberPointer(i);
        if (pp == nullptr) continue;
        auto* core = pp->cast<Pml::PokePara::CoreParam>();
        if (core->IsEgg(Pml::PokePara::EggCheckType::BOTH_EGG)) continue;  // counts once it hatches
        uint16_t species = static_cast<uint16_t>(core->GetMonsNo());
        uint32_t pid = core->GetPersonalRnd();
        if (species == 0 || seen(species, pid)) continue;
        remember(species, pid);

        bool shiny = core->IsRare();
        bool legend = IsTrackedLegend(species);
        if (!shiny && !legend) continue;
        char name[32], text[96];
        speciesName(species, name, sizeof(name));
        if (announceHatches && shiny) {
            snprintf(text, sizeof(text), "hatched a shiny %s!", name);
            announce(text);
        } else if (announceCatches) {
            snprintf(text, sizeof(text), "caught %s%s!", shiny ? "a shiny " : "", name);
            announce(text);
        }
    }
}
}  // namespace

void NewsTick() {
    if (++gTick % 60 != 0) return;  // about once a second
    if (!IsConnected()) return;     // only once you've joined a room

    if (!gHaveBaseline) {  // first look: remember what you already have
        gBadgeCount = badgeCount();
        gGameClear = FlagWork::GetSysFlag(FlagWork_SysFlag::SYS_FLAG_GAME_CLEAR);
        gCaught = record(kRecordCaught);
        gHatched = record(kRecordHatched);
        scanParty(false, false);
        gHaveBaseline = true;
        return;
    }

    int badges = badgeCount();
    if (badges > gBadgeCount) {
        char text[64];
        if (badges >= kBadges)
            snprintf(text, sizeof(text), "earned all %d badges!", kBadges);
        else
            snprintf(text, sizeof(text), "earned badge %d of %d!", badges, kBadges);
        announce(text);
    }
    gBadgeCount = badges;

    bool clear = FlagWork::GetSysFlag(FlagWork_SysFlag::SYS_FLAG_GAME_CLEAR);
    if (clear && !gGameClear) announce("entered the Hall of Fame!");
    gGameClear = clear;

    uint32_t caught = record(kRecordCaught), hatched = record(kRecordHatched);
    scanParty(caught > gCaught, hatched > gHatched);
    gCaught = caught;
    gHatched = hatched;
}

}  // namespace coop
