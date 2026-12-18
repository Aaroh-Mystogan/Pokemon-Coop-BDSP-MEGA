// Full battle watching: your game plays a friend's battle, live.
//
// The battle engine can replay a battle the way battle videos work: given the
// same random seed, the same parties and the record of everyone's choices
// (BATTLE_SETUP_PARAM.recordDataMode = PLAY, recBuffer, recRandSeed), it plays
// every turn exactly as it happened, with nobody choosing anything. The
// battler's game streams those (watch.cpp: kinds 3-6), the server keeps them
// for late watchers (WATCH_JOIN), and this file:
//
//   1. B (overlay) -> SpectateRequest: asks the server for the newest boss
//      battle going on in the room.
//   2. Field tick -> SpectateTick: once the start, both parties and some
//      record are in, sets up a trainer battle against the same trainer
//      (EncountTools.SetupBattleTrainer), swaps in the battler's party and the
//      opponent's, the arena and weather, switches it to replay mode, and
//      starts it (FieldManager.EncountStart), like a trainer's script does.
//   3. While it plays, the replay clients read the record (BTL_CLIENT
//      SubProc_REC_SelectAction / SelectPokemon). We keep growing the record
//      as frames arrive and, when the replay has caught up, make it wait for
//      the next turn instead of ending. Turns that are already over play
//      without move animations, so you catch up quickly.
//   4. Back in the field, EncountTools.OnPostBattle would apply the battle to
//      your game (party, money, whiting out). For a watched battle we skip it.
//
// Nothing of the watched battle is saved: your own party isn't in it, and the
// battle runs with no gain (bNoGainBattle).

#include <cstdio>
#include <cstring>

#include "nn/result.h"
#include "exlaunch.hpp"
#include "externals/il2cpp-api.h"
#include "nn/os.h"

#include "coop.hpp"

namespace coop {

namespace {
// ---- game addresses (Brilliant Diamond 1.3.0)
constexpr uintptr_t kGetBattleSetupParam = 0x2ce2a00;  // PlayerWork.get_battleSetupParam
constexpr uintptr_t kSetupBattleTrainer = 0x2c3b800;   // EncountTools.SetupBattleTrainer
constexpr uintptr_t kEncountToolsTypeInfo = 0x4c59e90;
constexpr uintptr_t kFieldManagerInstance = 0x1797ad0;  // FieldManager.get_Instance
constexpr uintptr_t kEncountStart = 0x179f330;          // FieldManager.EncountStart(type, tr1, tr2)
constexpr uintptr_t kPokePartyTypeInfo = 0x4c59e80;
constexpr uintptr_t kPokePartyCtor = 0x2055d10;         // Pml.PokeParty..ctor
constexpr uintptr_t kRecSelectAction = 0x1f51f70;       // BTL_CLIENT.SubProc_REC_SelectAction(ref int)
constexpr uintptr_t kRecSelectPokemon = 0x1f5a300;      // BTL_CLIENT.SubProc_REC_SelectPokemon(ref int)
constexpr uintptr_t kClientGetId = 0x1f66da0;           // BTL_CLIENT.GetClientID
constexpr uintptr_t kReaderIsComplete = 0x1f77880;      // rec.Reader.IsReadComplete(clientID)
constexpr uintptr_t kOnPostBattle = 0x2c3c0b0;          // EncountTools.OnPostBattle
// Field offsets
constexpr size_t kSpRecordMode = 0x3b;   // BATTLE_SETUP_PARAM.recordDataMode (1 = PLAY)
constexpr size_t kSpParty = 0x58;        // .party (PokeParty[])
constexpr size_t kSpNoGain = 0xb8;       // .bNoGainBattle
constexpr size_t kSpRecBuffer = 0xe8;    // .recBuffer (byte*)
constexpr size_t kSpRecSize = 0xf0;      // .recDataSize
constexpr size_t kSpRecSeed = 0xf8;      // .recRandSeed
constexpr size_t kSpFieldSit = 0x20;     // .fieldSituation
constexpr size_t kClientMain = 0x10;     // BTL_CLIENT.m_mainModule
constexpr size_t kClientReader = 0x48;   // BTL_CLIENT.m_btlRecReader
constexpr size_t kReaderSize = 0x18;     // rec.Reader.m_dataSize
constexpr size_t kReaderReadPtr = 0x20;  // rec.Reader.m_readPtr (uint[])
constexpr size_t kMainMoveEffects = 0xaa;  // MainModule.m_fWazaEffectEnable
constexpr size_t kArrayLength = 0x18, kArrayItems = 0x20;
constexpr int32_t kEncountFadeTrainer = 1;  // what the trainer script passes
constexpr uint32_t kCatchUpBytes = 96;      // more unread than this: skip move animations
constexpr uint64_t kRequestTimeoutMs = 8000;

template <typename Fn>
Fn gameFn(uintptr_t offset) {
    return reinterpret_cast<Fn>(exl::util::modules::GetTargetOffset(offset));
}
template <typename T>
T& at(void* obj, size_t off) {
    return *reinterpret_cast<T*>(static_cast<uint8_t*>(obj) + off);
}
Il2CppClass* classAt(uintptr_t typeInfo) {
    return *reinterpret_cast<Il2CppClass**>(exl::util::modules::GetTargetOffset(typeInfo));
}

enum class State : uint8_t { Idle, Requested, Watching };

// Written by the network thread, read by the game: the record only grows,
// and its length is published after its bytes.
volatile State gState = State::Idle;
volatile uint16_t gPid = 0;
char gName[25];
uint64_t gRequestedAt = 0;

struct Start {
    uint64_t seed;
    uint8_t rule;
    int32_t enemy0, enemy1, arena;
    uint8_t weather, fieldWeather, ground, indoor;
};
Start gStart;
volatile bool gHaveStart = false, gHaveParty = false, gHaveFoe = false, gOver = false;
uint8_t gParty[4000], gFoe[4000];
size_t gPartyLen = 0, gFoeLen = 0;
uint8_t gRec[64 * 1024];
volatile uint32_t gRecLen = 0;

// Game side
void* gParam = nullptr;
bool gSawReplay = false;  // the replay's clients have run
uint32_t gFieldFramesAfter = 0;

void reset() {
    gHaveStart = false;
    gHaveParty = false;
    gHaveFoe = false;
    gOver = false;
    gPartyLen = gFoeLen = 0;
    gRecLen = 0;
    gSawReplay = false;
    gFieldFramesAfter = 0;
}

void* newParty(const uint8_t* data, size_t len) {
    void* party = il2cpp_object_new(classAt(kPokePartyTypeInfo));
    if (party == nullptr) return nullptr;
    gameFn<void (*)(void*, const void*)>(kPokePartyCtor)(party, nullptr);
    if (FillParty(party, data, len) == 0) return nullptr;
    return party;
}

bool setArrayItem(void* arr, uint32_t i, void* value) {
    if (arr == nullptr || i >= at<uint64_t>(arr, kArrayLength)) return false;
    reinterpret_cast<void**>(static_cast<uint8_t*>(arr) + kArrayItems)[i] = value;
    return true;
}

void finish(const char* note) {
    if (gParam != nullptr) {  // leave the game's battle setup as a normal one again
        at<uint8_t>(gParam, kSpRecordMode) = 0;
        at<void*>(gParam, kSpRecBuffer) = nullptr;
        at<uint32_t>(gParam, kSpRecSize) = 0;
        at<bool>(gParam, kSpNoGain) = false;
    }
    gParam = nullptr;
    gState = State::Idle;
    gPid = 0;
    if (note) ChatPush("", note);
}

// Sets up and starts the replay. Main thread, in the field.
void launch() {
    Log("[spectate] starting %s's battle: trainer %d/%d, rule %d, arena %d, %u record bytes", gName, gStart.enemy0,
        gStart.enemy1, gStart.rule, gStart.arena, static_cast<unsigned>(gRecLen));
    void* param = gameFn<void* (*)(const void*)>(kGetBattleSetupParam)(nullptr);
    if (param == nullptr) return finish("Couldn't start watching (no battle setup).");
    gParam = param;
    gState = State::Watching;  // from here IsSpectating(): our own battle hooks stay out
    gSawReplay = false;
    gFieldFramesAfter = 0;

    // The same trainer battle, set up as the game's script would. (Our duo
    // hooks see IsSpectating() and stay out of it.)
    il2cpp_runtime_class_init(classAt(kEncountToolsTypeInfo));
    using SetupFn = void (*)(void*, int32_t, int32_t, int32_t, int32_t, int32_t, int32_t, int32_t, const void*);
    gameFn<SetupFn>(kSetupBattleTrainer)(param, gStart.arena, 0, 0, gStart.rule, gStart.enemy0, gStart.enemy1, 0, nullptr);

    // The battler's party and the opponent's, as fresh objects so your own
    // party is never touched.
    void* parties = at<void*>(param, kSpParty);
    void* mine = newParty(gParty, gPartyLen);
    void* foe = newParty(gFoe, gFoeLen);
    if (mine == nullptr || foe == nullptr || !setArrayItem(parties, 0, mine) || !setArrayItem(parties, 1, foe))
        return finish("Couldn't start watching (the parties didn't load).");

    // Arena and weather as in their battle.
    void* fs = at<void*>(param, kSpFieldSit);
    if (fs != nullptr) {
        void* bg = at<void*>(fs, 0x10);  // bgComponent
        if (bg != nullptr) {
            at<int32_t>(bg, 0x10) = gStart.arena;  // arenaIndex
            at<bool>(bg, 0x24) = gStart.indoor;    // isIndoor
        }
        at<uint8_t>(fs, 0x18) = gStart.weather;
        at<uint8_t>(fs, 0x19) = gStart.fieldWeather;
        at<uint8_t>(fs, 0x1a) = gStart.ground;
    }

    // Replay mode: their seed and record; nothing gained.
    at<uint8_t>(param, kSpRecordMode) = 1;
    at<void*>(param, kSpRecBuffer) = gRec;
    at<uint32_t>(param, kSpRecSize) = gRecLen;
    at<uint64_t>(param, kSpRecSeed) = gStart.seed;
    at<bool>(param, kSpNoGain) = true;

    void* fm = gameFn<void* (*)(const void*)>(kFieldManagerInstance)(nullptr);
    if (fm == nullptr) return finish("Couldn't start watching (not in the field).");
    char note[96];
    snprintf(note, sizeof(note), "Watching %s's battle against the same trainer...", gName);
    ChatPush("", note);
    gameFn<void (*)(void*, int32_t, int32_t, int32_t, const void*)>(kEncountStart)(fm, kEncountFadeTrainer, gStart.enemy0,
                                                                                  gStart.enemy1, nullptr);
}

// ---- hooks on the replay clients

// Keeps the replay fed: grow the record it reads, wait when it has caught up
// with a battle that's still going, and skip animations while it catches up.
// Returns true if the client should wait this frame.
bool feedReplay(void* client) {
    if (gState != State::Watching || client == nullptr) return false;
    gSawReplay = true;
    gFieldFramesAfter = 0;
    void* reader = at<void*>(client, kClientReader);
    if (reader == nullptr) return false;
    uint32_t len = gRecLen;
    if (len > at<uint32_t>(reader, kReaderSize)) at<uint32_t>(reader, kReaderSize) = len;
    uint8_t id = gameFn<uint8_t (*)(void*, const void*)>(kClientGetId)(client, nullptr);
    bool complete = gameFn<bool (*)(void*, uint8_t, const void*)>(kReaderIsComplete)(reader, id, nullptr);

    void* readPtrs = at<void*>(reader, kReaderReadPtr);
    if (readPtrs != nullptr && id < at<uint64_t>(readPtrs, kArrayLength)) {
        uint32_t read = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(readPtrs) + kArrayItems)[id];
        void* main = at<void*>(client, kClientMain);
        if (main != nullptr) at<bool>(main, kMainMoveEffects) = len - read <= kCatchUpBytes;
    }
    return complete && !gOver;
}

HOOK_DEFINE_TRAMPOLINE(RecSelectAction) {
    static bool Callback(void* self, int32_t* seq, const void* mi) {
        if (feedReplay(self)) return false;  // not yet: their next turn hasn't arrived
        return Orig(self, seq, mi);
    }
};

HOOK_DEFINE_TRAMPOLINE(RecSelectPokemon) {
    static bool Callback(void* self, int32_t* seq, const void* mi) {
        if (feedReplay(self)) return false;
        return Orig(self, seq, mi);
    }
};

// After a watched battle, don't apply it to your game.
HOOK_DEFINE_TRAMPOLINE(OnPostBattle) {
    static void Callback(void* bsp, void* party, int32_t* outEvolve, void** outDispError, const void* mi) {
        if (gState == State::Watching && bsp == gParam) {
            if (outEvolve) *outEvolve = 0;
            if (outDispError) *outDispError = nullptr;
            Log("[spectate] watched battle over, nothing applied to your game");
            finish("Finished watching.");
            return;
        }
        Orig(bsp, party, outEvolve, outDispError, mi);
    }
};
}  // namespace

bool IsSpectating() { return gState == State::Watching; }

bool SpectateRequest() {
    if (gState != State::Idle) return false;
    char name[25];
    uint16_t pid = NewestLiveBattler(name, sizeof(name));
    if (pid == 0) return false;
    reset();
    snprintf(gName, sizeof(gName), "%s", name);
    gPid = pid;
    gRequestedAt = NowMs();
    gState = State::Requested;
    SendWatchJoin(pid);
    char note[96];
    snprintf(note, sizeof(note), "Joining %s's battle...", gName);
    ChatPush("", note);
    return true;
}

void SpectateReceive(uint16_t pid, uint8_t kind, const uint8_t* b, size_t len) {
    if (gState == State::Idle || pid != gPid) return;
    switch (kind) {
        case 3: {  // start
            if (len < 27) return;
            size_t o = 0;
            memcpy(&gStart.seed, b, 8);
            o = 8;
            gStart.rule = b[o++];
            memcpy(&gStart.enemy0, b + o, 4);
            memcpy(&gStart.enemy1, b + o + 4, 4);
            memcpy(&gStart.arena, b + o + 8, 4);
            o += 12;
            gStart.weather = b[o++];
            gStart.fieldWeather = b[o++];
            gStart.ground = b[o++];
            gStart.indoor = b[o++];
            if (gState == State::Requested) gRecLen = 0;
            gHaveStart = true;
            break;
        }
        case 5:
        case 6: {
            uint8_t* dst = kind == 5 ? gParty : gFoe;
            size_t n = len < sizeof(gParty) ? len : sizeof(gParty);
            memcpy(dst, b, n);
            (kind == 5 ? gPartyLen : gFoeLen) = n;
            (kind == 5 ? gHaveParty : gHaveFoe) = true;
            break;
        }
        case 4: {  // record bytes, in order
            if (len < 4) return;
            uint32_t off;
            memcpy(&off, b, 4);
            uint32_t n = static_cast<uint32_t>(len - 4);
            uint32_t have = gRecLen;
            if (off != have) {
                if (off > have) Log("[spectate] record gap: have %u, got bytes from %u", have, off);
                return;  // a repeat (or a gap we can't fill)
            }
            if (have + n > sizeof(gRec)) return;
            memcpy(gRec + have, b + 4, n);
            __atomic_store_n(&gRecLen, have + n, __ATOMIC_RELEASE);
            break;
        }
    }
}

void SpectateBattleOver(uint16_t pid) {
    if (gState != State::Idle && pid == gPid) gOver = true;
}

void SpectateTick() {
    if (gState == State::Requested) {
        if (gHaveStart && gHaveParty && gHaveFoe && gRecLen > 0) {
            launch();
        } else if (NowMs() - gRequestedAt > kRequestTimeoutMs) {
            Log("[spectate] no battle data from the server (start %d, party %d, foe %d, record %u)", gHaveStart,
                gHaveParty, gHaveFoe, static_cast<unsigned>(gRecLen));
            finish("Couldn't get that battle. (The host may need the newest co-op app.)");
        }
        return;
    }
    if (gState == State::Watching) {
        // Normally OnPostBattle ends it. If the field runs for a long time
        // without the replay asking for a turn (or it never started), end it.
        gFieldFramesAfter++;
        if ((gSawReplay && gFieldFramesAfter > 1800) || (!gSawReplay && gFieldFramesAfter > 900)) {
            Log("[spectate] back in the field without OnPostBattle (replay ran: %d)", gSawReplay);
            finish(gSawReplay ? "Finished watching." : "The battle to watch didn't start.");
        }
    }
}

void InstallSpectateHooks() {
    static bool installed = false;
    if (installed) return;
    installed = true;
    RecSelectAction::InstallAtOffset(kRecSelectAction);
    RecSelectPokemon::InstallAtOffset(kRecSelectPokemon);
    OnPostBattle::InstallAtOffset(kOnPostBattle);
}

}  // namespace coop
