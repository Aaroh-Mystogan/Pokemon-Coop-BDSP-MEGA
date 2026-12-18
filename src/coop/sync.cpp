// Live 2v2: both games play the same battle, each player choosing for their
// own Pokémon. Addresses come from the game's own code map (Il2CppDumper on
// Brilliant Diamond 1.3.0) and match the offsets already used in this repo.
//
// Battle clients in a duo tag battle, in each game:
//   0 = you (your controller), 1 and 3 = the opponent's two sides, 2 = your partner.
// Battle positions (BtlPokePos): 0 = your side slot A, 2 = your side slot B,
//   1 and 3 = the opponent's. So you are position 0 and your partner 2 in your
//   game, and the other way round in theirs.
//
// 1. Same randomness: every battle random generator that seeds itself calls
//    Dpr.Battle.Logic.Random.GenerateSeed(). While a duo battle is being set
//    up and played, we answer that from the server's seed (a fixed sequence),
//    so both games roll the same numbers.
// 2. Same choices, every phase: the battle hands everyone's choices to
//    ServerCommandGenerator once per phase:
//      GenerateOperations                 normal turn
//      GenerateOperations_ForCover        sending in a replacement after a faint
//      GenerateOperations_ForInterruptPokeChange   U-turn, Volt Switch, Baton Pass, ...
//      GenerateOperations_PokeChange_AfterFirstPokeIn
//    Before each, we send our choices (the host also sends the opponent's),
//    wait for the server's BATTLE_TURN, and swap in the partner's choices
//    (and, on the joining game, the host's opponent choices).
// 3. Translated for the other game: a choice is a packed 64-bit word
//    (BTL_ACTION_PARAM): cmd bits 0-3, pokeID bits 4-8, then for FIGHT
//    targetPos bits 9-12 and for ITEM targetID bits 9-16. Your Pokémon IDs
//    and your partner's swap between the games, and so do positions 0 and 2.
//    We remap both before using a choice from the other game.
// A fingerprint of every Pokémon's HP goes with each exchange. If the games
// ever differ, chat says so.

#include <cstdio>
#include <cstring>

#include "nn/result.h"
#include "exlaunch.hpp"
#include "nn/os.h"
#include "externals/Dpr/Battle/Logic/BATTLE_SETUP_PARAM.h"
#include "externals/Dpr/Battle/Logic/BTL_PARTY.h"
#include "externals/Dpr/Battle/Logic/BTL_POKEPARAM.h"
#include "externals/Dpr/Battle/Logic/SVCL_ACTION.h"

#include "coop.hpp"

namespace coop {

namespace {
using namespace Dpr::Battle::Logic;

// ---- game addresses (Brilliant Diamond 1.3.0)
constexpr uintptr_t kGenerateOperations = 0x1F1FB30;
constexpr uintptr_t kGenerateOpsForCover = 0x1F1FD90;
constexpr uintptr_t kGenerateOpsForInterruptChange = 0x1F1FCA0;
constexpr uintptr_t kGenerateOpsAfterFirstPokeIn = 0x1F1FA40;
constexpr uintptr_t kRandomGenerateSeed = 0x20D3FD0;    // Dpr.Battle.Logic.Random.GenerateSeed()
constexpr uintptr_t kRandomInitializeSeed = 0x20D4000;  // Dpr.Battle.Logic.Random.Initialize(ulong)
constexpr uintptr_t kPokeconGetPartyData = 0x2038600;   // POKECON.GetPartyData(uint)
constexpr uintptr_t kClientBasePokeId = 0x20CB350;      // PokeID.GetClientBasePokeId(BTL_CLIENT_ID)
constexpr uintptr_t kPokeIdToClientId = 0x20CB6F0;      // PokeID.PokeIdToClientId(byte)
// Field offsets
constexpr size_t kGenBattleEnv = 0x18;  // ServerCommandGenerator.m_pBattleEnv
constexpr size_t kEnvPokecon = 0x10;    // BattleEnv.m_pokecon

constexpr uint8_t kFormat = 2;
constexpr int kMaxActs = 3;
constexpr uint64_t kWaitMs = 95000;
constexpr uint8_t kPokeIdCount = 30;

enum Phase : uint8_t { PhaseTurn = 1, PhaseCover = 2, PhaseInterrupt = 3, PhaseAfterFirstIn = 4 };

template <typename R, typename... A>
R call(uintptr_t offset, A... args) {
    return reinterpret_cast<R (*)(A..., const void*)>(exl::util::modules::GetTargetOffset(offset))(args..., nullptr);
}

struct Acts {
    uint8_t n = 0;
    uint64_t raw[kMaxActs] = {};
};

struct Sync {
    bool active = false;
    bool amHost = false;
    bool desynced = false;
    uint16_t lobby = 0;
    uint16_t round = 1;  // one exchange per phase; matches the server's turn counter
    uint64_t seed = 0;
    uint32_t seedCalls = 0;
};
Sync gSync;

// splitmix64: turns (seed, n) into the n-th seed both games hand out.
uint64_t seedFor(uint64_t seed, uint32_t n) {
    uint64_t z = seed + 0x9E3779B97F4A7C15ull * (n + 1);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

// ---- translating a choice from the other game

uint8_t clientOf(uint8_t pokeID) { return static_cast<uint8_t>(call<int32_t>(kPokeIdToClientId, pokeID)); }
uint8_t baseOf(uint8_t client) { return call<uint8_t>(kClientBasePokeId, static_cast<int32_t>(client)); }

uint8_t mapPokeId(uint8_t pid) {
    if (pid >= kPokeIdCount) return pid;
    uint8_t c = clientOf(pid);
    if (c != 0 && c != 2) return pid;  // the opponent's Pokémon have the same IDs in both games
    uint8_t other = static_cast<uint8_t>(2 - c);
    return static_cast<uint8_t>(baseOf(other) + (pid - baseOf(c)));
}

uint64_t setBits(uint64_t raw, int loc, int size, uint64_t value) {
    uint64_t mask = ((1ull << size) - 1) << loc;
    return (raw & ~mask) | ((value << loc) & mask);
}
uint64_t getBits(uint64_t raw, int loc, int size) { return (raw >> loc) & ((1ull << size) - 1); }

uint64_t translate(uint64_t raw) {
    uint8_t cmd = static_cast<uint8_t>(getBits(raw, 0, 4));
    if (cmd == 0) return raw;
    raw = setBits(raw, 4, 5, mapPokeId(static_cast<uint8_t>(getBits(raw, 4, 5))));
    if (cmd == 1) {  // FIGHT: target position, your side's slots swap
        uint64_t pos = getBits(raw, 9, 4);
        if (pos == 0 || pos == 2) raw = setBits(raw, 9, 4, 2 - pos);
    } else if (cmd == 2) {  // ITEM: target Pokémon
        raw = setBits(raw, 9, 8, mapPokeId(static_cast<uint8_t>(getBits(raw, 9, 8))));
    }
    return raw;
}

// ---- reading / writing the phase's choices

Acts readActs(SVCL_ACTION::Object* ins, uint8_t client) {
    Acts a;
    uint8_t n = SVCL_ACTION::GetNumAction(ins, client);
    for (uint8_t i = 0; i < n && a.n < kMaxActs; i++) {
        auto* p = SVCL_ACTION::Get(ins, client, i);
        if (p != nullptr) a.raw[a.n++] = static_cast<uint64_t>(p->fields.raw);
    }
    return a;
}

void writeActs(SVCL_ACTION::Object* ins, uint8_t client, const Acts& a) {
    uint8_t n = SVCL_ACTION::GetNumAction(ins, client);
    if (n != a.n) Log("[sync] client %d: %d choice(s) here, %d from the other game", client, n, a.n);
    for (uint8_t i = 0; i < n && i < a.n; i++) {
        auto* p = SVCL_ACTION::Get(ins, client, i);
        if (p != nullptr) p->fields.raw = static_cast<long>(translate(a.raw[i]));
    }
}

// Fingerprint of every Pokémon's HP in the host's client order (host, foe 1,
// joiner, foe 2), so both games compute the same number for the same state.
uint32_t hpHash(void* generator) {
    uint32_t h = 2166136261u;
    void* env = generator ? *reinterpret_cast<void**>(static_cast<uint8_t*>(generator) + kGenBattleEnv) : nullptr;
    void* pokecon = env ? *reinterpret_cast<void**>(static_cast<uint8_t*>(env) + kEnvPokecon) : nullptr;
    if (pokecon == nullptr) return 0;
    for (int k = 0; k < 4; k++) {
        uint32_t client = static_cast<uint32_t>(k);
        if (!gSync.amHost && (k == 0 || k == 2)) client = static_cast<uint32_t>(2 - k);
        auto* party = call<BTL_PARTY::Object*>(kPokeconGetPartyData, pokecon, client);
        if (party == nullptr || party->fields.m_pMember == nullptr) continue;
        uint8_t count = party->fields.m_memberCount;
        for (uint8_t i = 0; i < count && i < party->fields.m_pMember->max_length; i++) {
            auto* bpp = party->fields.m_pMember->m_Items[i];
            uint32_t hp = bpp ? static_cast<uint32_t>(bpp->GetValue(BTL_POKEPARAM::ValueID::BPP_HP)) : 0xFFFF;
            h = (h ^ hp) * 16777619u;
        }
        h = (h ^ 0xAB) * 16777619u;
    }
    return h;
}

size_t putActs(uint8_t* b, size_t off, uint8_t role, const Acts& a) {
    b[off++] = role;
    b[off++] = a.n;
    for (uint8_t i = 0; i < a.n; i++) {
        memcpy(b + off, &a.raw[i], 8);
        off += 8;
    }
    return off;
}

// One phase: send ours, wait for the other game's, swap them in.
void syncPhase(void* generator, SVCL_ACTION::Object* ins, Phase phase) {
    if (!gSync.active || ins == nullptr) return;

    uint8_t out[128];
    uint32_t hash = hpHash(generator);
    size_t n = 0;
    out[n++] = kFormat;
    out[n++] = phase;
    memcpy(out + n, &hash, 4);
    n += 4;
    Acts mine = readActs(ins, 0);
    out[n++] = gSync.amHost ? 3 : 1;
    n = putActs(out, n, 0, mine);
    if (gSync.amHost) {
        n = putActs(out, n, 1, readActs(ins, 1));
        n = putActs(out, n, 3, readActs(ins, 3));
    }
    SendBattleAction(gSync.lobby, gSync.round, out, n);
    Log("[sync] round %d phase %d: sent %d choice(s), first %016llx, hp %08x", gSync.round, phase, mine.n,
        static_cast<unsigned long long>(mine.n ? mine.raw[0] : 0), hash);

    static uint8_t buf[1024];
    size_t len = 0;
    uint64_t start = NowMs();
    while ((len = GetBattleTurn(gSync.round, buf, sizeof(buf))) == 0) {
        if (!IsConnected() || GetLobby().id != gSync.lobby || NowMs() - start > kWaitMs) {
            Log("[sync] round %d: no answer from your partner, the game's AI takes over", gSync.round);
            ChatPush("", "Lost sync with your partner: the game's AI plays their side from here.");
            gSync.active = false;
            return;
        }
        svcSleepThread(5 * 1000000);  // 5 ms
    }

    // BATTLE_TURN: lobby u16, round u16, count u8, count x (player u16, len u16, data)
    bool gotPartner = false;
    size_t off = 4;
    uint8_t count = buf[off++];
    for (uint8_t i = 0; i < count && off + 4 <= len; i++) {
        uint16_t pid, dl;
        memcpy(&pid, buf + off, 2);
        memcpy(&dl, buf + off + 2, 2);
        off += 4;
        const uint8_t* d = buf + off;
        off += dl;
        if (off > len || pid == MyPlayerId() || dl < 7 || d[0] != kFormat) continue;
        if (d[1] != phase) {
            Log("[sync] round %d: we're in phase %d but the other game is in phase %d", gSync.round, phase, d[1]);
            gSync.desynced = true;
        }
        uint32_t theirHash;
        memcpy(&theirHash, d + 2, 4);
        if (theirHash != hash && !gSync.desynced) {
            gSync.desynced = true;
            Log("[sync] round %d: the two battles differ (hp %08x here, %08x there)", gSync.round, hash, theirHash);
            ChatPush("", "Heads up: your battle and your partner's have drifted apart (sync check failed).");
        }
        size_t q = 7;
        uint8_t entries = d[6];
        for (uint8_t e = 0; e < entries && q + 2 <= dl; e++) {
            uint8_t role = d[q], an = d[q + 1];
            q += 2;
            Acts a;
            for (uint8_t k = 0; k < an && q + 8 <= dl; k++, q += 8) {
                if (a.n < kMaxActs) memcpy(&a.raw[a.n++], d + q, 8);
            }
            if (role == 0) {
                writeActs(ins, 2, a);  // their own Pokémon are your partner (client 2)
                gotPartner = true;
                Log("[sync] round %d: partner chose %d, first %016llx -> %016llx", gSync.round, a.n,
                    static_cast<unsigned long long>(a.n ? a.raw[0] : 0),
                    static_cast<unsigned long long>(a.n ? translate(a.raw[0]) : 0));
            } else if (!gSync.amHost && (role == 1 || role == 3)) {
                writeActs(ins, role, a);  // the host decides for the opponent
            }
        }
    }
    if (!gotPartner) Log("[sync] round %d: partner sent nothing (timed out?), AI chooses for them", gSync.round);
    gSync.round++;
}

// ---- hooks

#define COOP_PHASE_HOOK(Name, PhaseValue)                                                          \
    HOOK_DEFINE_TRAMPOLINE(Name) {                                                                  \
        static void Callback(void* self, void* result, SVCL_ACTION::Object* ins, const void* mi) { \
            syncPhase(self, ins, PhaseValue);                                                       \
            WatchPhase(self, ins, PhaseValue == PhaseTurn); /* after the duo's choices are in */      \
            Orig(self, result, ins, mi);                                                            \
        }                                                                                           \
    };

COOP_PHASE_HOOK(GenOpsTurn, PhaseTurn)
COOP_PHASE_HOOK(GenOpsCover, PhaseCover)
COOP_PHASE_HOOK(GenOpsInterrupt, PhaseInterrupt)
COOP_PHASE_HOOK(GenOpsAfterFirstIn, PhaseAfterFirstIn)

HOOK_DEFINE_TRAMPOLINE(RandomGenerateSeed) {
    static uint64_t Callback(const void* mi) {
        if (gSync.active && gSync.seed != 0) {
            uint64_t s = seedFor(gSync.seed, gSync.seedCalls++);
            Log("[sync] battle random seed #%u -> %016llx", gSync.seedCalls, static_cast<unsigned long long>(s));
            return s;
        }
        return Orig(mi);
    }
};

HOOK_DEFINE_TRAMPOLINE(RandomInitialize) {
    static void Callback(void* self, uint64_t seed, const void* mi) {
        if (gSync.active) Log("[sync] battle random generator seeded with %016llx", static_cast<unsigned long long>(seed));
        Orig(self, seed, mi);
    }
};
}  // namespace

void InstallSyncHooks() {
    static bool installed = false;
    if (installed) return;
    installed = true;
    GenOpsTurn::InstallAtOffset(kGenerateOperations);
    GenOpsCover::InstallAtOffset(kGenerateOpsForCover);
    GenOpsInterrupt::InstallAtOffset(kGenerateOpsForInterruptChange);
    GenOpsAfterFirstIn::InstallAtOffset(kGenerateOpsAfterFirstPokeIn);
    RandomGenerateSeed::InstallAtOffset(kRandomGenerateSeed);
    RandomInitialize::InstallAtOffset(kRandomInitializeSeed);
}

void SyncBegin(void* setupParam, bool amHost) {
    LobbyView l = GetLobby();
    gSync = Sync{};
    if (l.id == 0 || l.state != 1 || setupParam == nullptr) return;
    gSync.active = true;
    gSync.amHost = amHost;
    gSync.lobby = l.id;
    gSync.seed = BattleSeed();
    auto* param = static_cast<BATTLE_SETUP_PARAM::Object*>(setupParam);
    if (gSync.seed != 0) param->fields.recRandSeed = gSync.seed;
    Log("[sync] live duo battle: lobby %d, %s, server seed %016llx", l.id, amHost ? "host" : "joiner",
        static_cast<unsigned long long>(gSync.seed));
}

bool SyncActive() { return gSync.active; }

void SyncEnd() {
    if (gSync.active)
        Log("[sync] battle over after %d exchanges%s", gSync.round - 1, gSync.desynced ? " (drifted apart)" : "");
    gSync = Sync{};
}

}  // namespace coop
