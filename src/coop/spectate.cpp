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

}  // namespace

}  // namespace coop
