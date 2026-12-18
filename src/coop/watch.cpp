// Watching a friend's battle, live.
//
// While you battle, your game sends a small frame once per battle phase
// (each turn, and each send-in after a faint): who's out on each side with
// HP, how many Pokémon each side has left, and what just happened ("Infernape
// used Flamethrower!", "Onix -62%", "Onix fainted!"). The server passes it to
// everyone else in the room (WATCH_FRAME 0x43).
//
// Only Gym Leader, Elite Four and Champion battles can be watched: when one
// starts, chat says "* Aaroh is battling Roark: press B to watch". Pressing B shows a
// live battle card for that battle; B again picks the next battle going on,
// then closes it.
//
// Battler side: WatchPhase runs from the same ServerCommandGenerator hooks as
// the duo sync (sync.cpp), on the game's battle thread, before each phase is
// carried out. WatchFieldTick (field hook) notices the battle module has
// finished (MainModule.m_isFinalizeStarted / isFinalized) and sends the result.
//
// Frame layout (version 1), all little-endian:
//   u8 version, u8 kind (1 = live, 2 = over), u16 turn,
//   u8 competitor (0 wild, 1 trainer, ...), u8 result (kind 2: BtlResult),
//   char foe[24],
//   u8 mineCount, mon x mineCount, u8 foeCount, mon x foeCount,
//   u8 mineAlive, u8 mineTotal, u8 foeAlive, u8 foeTotal,
//   u8 lineCount, then per line: u8 length, chars
//   mon = char name[13], u8 level, u16 hp, u16 maxHp, u8 flags (1 shiny, 2 fainted)

#include <cstdio>
#include <cstring>

#include "nn/result.h"
#include "exlaunch.hpp"
#include "externals/Dpr/Battle/Logic/BATTLE_SETUP_PARAM.h"
#include "externals/Dpr/Battle/Logic/BTL_PARTY.h"
#include "externals/Dpr/Battle/Logic/BTL_POKEPARAM.h"
#include "externals/Dpr/Battle/Logic/SVCL_ACTION.h"
#include "externals/Pml/PokePara/CoreParam.h"
#include "nn/os.h"

#include "coop.hpp"

namespace coop {

namespace {
using namespace Dpr::Battle::Logic;

// ---- game addresses (Brilliant Diamond 1.3.0)
constexpr uintptr_t kGetMonsName = 0x24a09d0;   // Pml.Personal.PersonalSystem.GetMonsName(MonsNo)
constexpr uintptr_t kGetWazaName = 0x1886890;   // Dpr.Battle.Logic.BattleStr.GetWazaName(WazaNo)
constexpr uintptr_t kActIsFight = 0x1f4d720;    // BTL_ACTION.IsFight(ref BTL_ACTION_PARAM)
constexpr uintptr_t kActGetWazaID = 0x1f4d7e0;  // BTL_ACTION.GetWazaID(ref BTL_ACTION_PARAM)
constexpr uintptr_t kTrainerType = 0x1ac45c0;   // BSP_TRAINER_DATA.GetTrainerType()
// Field offsets
constexpr size_t kGenMainModule = 0x10;      // ServerCommandGenerator.m_pMainModule
constexpr size_t kGenBattleEnv = 0x18;       // ServerCommandGenerator.m_pBattleEnv
constexpr size_t kEnvPokecon = 0x10;         // BattleEnv.m_pokecon
constexpr size_t kPokeconParties = 0x18;     // POKECON's BTL_PARTY[] (what GetPartyData indexes)
constexpr size_t kMainSetupParam = 0x10;     // MainModule.m_setupParam
constexpr size_t kMainRule = 0x70;           // MainModule.m_rule (0 single, 1 double, ...)
constexpr size_t kMainTrainerParam = 0xd0;   // MainModule.m_trainerParam (TRAINER_DATA[])
constexpr size_t kTrainerDataName = 0x28;    // TRAINER_DATA name (what GetClientTrainerName returns)
constexpr size_t kMainFinalizeStarted = 0xae;  // MainModule.m_isFinalizeStarted
constexpr size_t kMainClients = 0xc0;          // MainModule.m_client (BTL_CLIENT[])
constexpr size_t kClientRecData = 0x40;        // BTL_CLIENT.m_recData (rec.Data)
constexpr size_t kRecWritePtr = 0x10;          // rec.Data.m_writePtr (u16)
constexpr size_t kRecBuf = 0x18;               // rec.Data.m_buf (byte*)
constexpr size_t kSetupRandSeed = 0xf8;        // BATTLE_SETUP_PARAM.recRandSeed
constexpr size_t kSetupParty = 0x58;           // BATTLE_SETUP_PARAM.party (PokeParty[])
constexpr size_t kSetupFieldSit = 0x20;        // BATTLE_SETUP_PARAM.fieldSituation
constexpr uintptr_t kTrainerID = 0x1ac4590;    // BSP_TRAINER_DATA.GetTrainerID()
constexpr size_t kMainFinalized = 0x121;       // MainModule.isFinalized
constexpr size_t kArrayLength = 0x18, kArrayItems = 0x20;

constexpr uint8_t kVersion = 1;
constexpr int kNameLen = 13;
constexpr int kMaxFront = 2;
constexpr int kMaxLines = 8;
constexpr int kLineLen = 64;
constexpr int kClients = 4;
constexpr int kPartyMax = 6;
constexpr int32_t kResultWin = 1, kResultLose = 0, kResultRun = 3, kResultCapture = 5;

template <typename Fn>
Fn gameFn(uintptr_t offset) {
    return reinterpret_cast<Fn>(exl::util::modules::GetTargetOffset(offset));
}

template <typename T>
T field(void* obj, size_t off) {
    return obj ? *reinterpret_cast<T*>(static_cast<uint8_t*>(obj) + off) : T{};
}

// An il2cpp array of references: bounds-checked read (the game's own getters
// throw on a bad index, which would crash the game).
void* arrayItem(void* arr, uint32_t i) {
    if (arr == nullptr) return nullptr;
    uint64_t len = field<uint64_t>(arr, kArrayLength);
    if (i >= len) return nullptr;
    return reinterpret_cast<void**>(static_cast<uint8_t*>(arr) + kArrayItems)[i];
}

// ================================================================ battler side

struct Mon {
    char name[kNameLen];
    uint8_t level;
    uint16_t hp, maxHp;
    uint8_t flags;
};

struct Battle {
    bool active = false;
    bool watchable = false;  // a Gym Leader, Elite Four or Champion battle
    bool full = false;       // also streaming the battle itself (not in a duo)
    bool fullStarted = false;
    uint32_t recSent = 0;    // bytes of the battle record already sent
    void* generator = nullptr;
    void* main = nullptr;  // MainModule: tells us when the battle has finished
    uint32_t overFrames = 0;
    void* setupParam = nullptr;
    uint16_t turn = 0;
    uint8_t competitor = 0;
    char foe[24] = {};
    // Last HP seen per Pokémon (by battle Pokémon ID), and who was out.
    int32_t lastHp[32];
    uint8_t lastFront[kClients][kMaxFront];
    bool announced = false;
    // Lines waiting to go out with the next frame.
    char lines[kMaxLines][kLineLen];
    int lineCount = 0;
};
Battle gB;

void addLine(const char* fmt, const char* a = "", const char* b = "") {
    if (gB.lineCount >= kMaxLines) {  // keep the newest
        memmove(gB.lines[0], gB.lines[1], sizeof(gB.lines[0]) * (kMaxLines - 1));
        gB.lineCount = kMaxLines - 1;
    }
    snprintf(gB.lines[gB.lineCount++], kLineLen, fmt, a, b);
}

void* partyOf(void* pokecon, uint32_t client) { return arrayItem(field<void*>(pokecon, kPokeconParties), client); }

uint8_t memberCount(void* party) {
    if (party == nullptr) return 0;
    auto* p = static_cast<BTL_PARTY::Object*>(party);
    if (p->fields.m_pMember == nullptr) return 0;
    uint8_t n = p->fields.m_memberCount;
    if (n > p->fields.m_pMember->max_length) n = static_cast<uint8_t>(p->fields.m_pMember->max_length);
    return n > kPartyMax ? kPartyMax : n;
}

BTL_POKEPARAM::Object* member(void* party, uint8_t i) {
    if (i >= memberCount(party)) return nullptr;
    return static_cast<BTL_PARTY::Object*>(party)->fields.m_pMember->m_Items[i];
}

void monName(BTL_POKEPARAM::Object* bpp, char* out, size_t cap) {
    snprintf(out, cap, "#%d", bpp ? bpp->GetMonsNo() : 0);
    if (bpp == nullptr) return;
    void* s = gameFn<void* (*)(int32_t, const void*)>(kGetMonsName)(bpp->GetMonsNo(), nullptr);
    char ascii[32];
    StringToAscii(s, ascii, sizeof(ascii));
    if (ascii[0]) snprintf(out, cap, "%s", ascii);
}

Mon readMon(BTL_POKEPARAM::Object* bpp) {
    Mon m{};
    monName(bpp, m.name, sizeof(m.name));
    m.level = static_cast<uint8_t>(bpp->GetValue(BTL_POKEPARAM::ValueID::BPP_LEVEL));
    int32_t hp = bpp->GetValue(BTL_POKEPARAM::ValueID::BPP_HP);
    int32_t max = bpp->GetValue(BTL_POKEPARAM::ValueID::BPP_MAX_HP);
    m.hp = static_cast<uint16_t>(hp < 0 ? 0 : hp);
    m.maxHp = static_cast<uint16_t>(max < 1 ? 1 : max);
    auto* src = bpp->GetSrcData();
    if (src != nullptr && src->cast<Pml::PokePara::CoreParam>()->IsRare()) m.flags |= 1;
    if (hp <= 0) m.flags |= 2;
    return m;
}

// How many of a client's Pokémon are out: two each in a plain double battle,
// one each when two trainers share a side (tag/multi) or in a single battle.
int frontCount(void* pokecon, int32_t rule) {
    bool shared = partyOf(pokecon, 2) != nullptr || partyOf(pokecon, 3) != nullptr;
    return (rule == 1 && !shared) ? 2 : 1;
}

BTL_POKEPARAM::Object* findById(void* pokecon, uint8_t pokeId, uint8_t* clientOut = nullptr) {
    for (uint32_t c = 0; c < kClients; c++) {
        void* party = partyOf(pokecon, c);
        for (uint8_t i = 0; i < memberCount(party); i++) {
            auto* bpp = member(party, i);
            if (bpp && bpp->GetID() == pokeId) {
                if (clientOut) *clientOut = static_cast<uint8_t>(c);
                return bpp;
            }
        }
    }
    return nullptr;
}

// A Gym Leader (LEADER1..8 = 65, 67, 78-83), the Elite Four (BIGFOUR1..4 =
// 68-71) or the Champion (72), by the opposing trainers' Dpr.Trainer.TrainerType
// in the battle setup (clients 1 and 3), the same types the Solo/Duo prompt uses.
bool isBossBattle(BATTLE_SETUP_PARAM::Object* sp) {
    if (sp == nullptr) return false;
    for (uint32_t client : {1u, 3u}) {
        void* tr = arrayItem(sp->fields.tr_data, client);
        if (tr == nullptr) continue;
        int32_t type = gameFn<int32_t (*)(void*, const void*)>(kTrainerType)(tr, nullptr);
        if ((type >= 65 && type <= 72) || (type >= 78 && type <= 83)) return true;
    }
    return false;
}

void startBattle(void* generator, void* main, void* pokecon) {
    gB = Battle{};
    gB.active = true;
    gB.generator = generator;
    gB.main = main;
    gB.setupParam = field<void*>(main, kMainSetupParam);
    auto* sp = static_cast<BATTLE_SETUP_PARAM::Object*>(gB.setupParam);
    gB.competitor = sp ? static_cast<uint8_t>(sp->fields.competitor) : 0;
    for (auto& h : gB.lastHp) h = -1;
    memset(gB.lastFront, 0xff, sizeof(gB.lastFront));

    void* tr = arrayItem(field<void*>(main, kMainTrainerParam), 1);
    StringToAscii(field<void*>(tr, kTrainerDataName), gB.foe, sizeof(gB.foe));
    void* foeParty = partyOf(pokecon, 1);
    auto* lead = member(foeParty, 0);
    if (gB.competitor == 0 || gB.foe[0] == 0) {  // wild
        char name[kNameLen];
        monName(lead, name, sizeof(name));
        snprintf(gB.foe, sizeof(gB.foe), "a wild %s", name);
    }

    // Only Gym Leader, Elite Four and Champion battles can be watched.
    gB.watchable = gB.competitor != 0 && isBossBattle(sp);
    if (gB.watchable && IsConnected() && OthersInRoom() > 0) {
        char text[96];
        snprintf(text, sizeof(text), "[WATCH] is battling %s", gB.foe);
        SendChat(text);
        gB.announced = true;
    }
    Log("[watch] battle started against %s%s", gB.foe, gB.watchable ? " (watchable)" : "");
}

// ---- streaming the battle itself, for watchers whose game replays it
//
// The game records every battle the way battle videos work: client 0 keeps
// the record of everyone's choices (BTL_CLIENT.m_recData), and with the
// battle's random seed (BATTLE_SETUP_PARAM.recRandSeed) and both parties the
// battle can be played again exactly (recordDataMode = PLAY). We send:
//   kind 3  start: seed u64, rule u8, enemy0 i32, enemy1 i32, arenaIndex i32,
//           weather u8, fieldWeather u8, ground u8, isIndoor u8
//   kind 5  your party, kind 6 the opponent's party (team.cpp's party copy)
//   kind 4  record bytes: offset u32, bytes (in order, as they're written)

void sendKind(uint8_t kind, const uint8_t* body, size_t len) {
    static uint8_t buf[4000];
    if (len + 2 > sizeof(buf)) {
        Log("[watch] frame kind %d too big (%d bytes), not sent", kind, static_cast<int>(len));
        return;
    }
    buf[0] = kVersion;
    buf[1] = kind;
    memcpy(buf + 2, body, len);
    SendWatchFrame(buf, len + 2);
}

void sendFullStart(void* main) {
    auto* sp = static_cast<BATTLE_SETUP_PARAM::Object*>(field<void*>(main, kMainSetupParam));
    if (sp == nullptr) return;
    uint8_t b[64];
    size_t o = 0;
    uint64_t seed = field<uint64_t>(sp, kSetupRandSeed);
    memcpy(b + o, &seed, 8);
    o += 8;
    b[o++] = static_cast<uint8_t>(field<int32_t>(main, kMainRule));
    for (uint32_t client : {1u, 3u}) {
        void* tr = arrayItem(sp->fields.tr_data, client);
        int32_t id = tr ? gameFn<int32_t (*)(void*, const void*)>(kTrainerID)(tr, nullptr) : 0;
        memcpy(b + o, &id, 4);
        o += 4;
    }
    void* fs = field<void*>(sp, kSetupFieldSit);
    void* bg = field<void*>(fs, 0x10);  // BTL_FIELD_SITUATION.bgComponent
    int32_t arena = field<int32_t>(bg, 0x10);  // BgComponentData.arenaIndex
    memcpy(b + o, &arena, 4);
    o += 4;
    b[o++] = field<uint8_t>(fs, 0x18);  // weather
    b[o++] = field<uint8_t>(fs, 0x19);  // fieldWeather
    b[o++] = field<uint8_t>(fs, 0x1a);  // ground
    b[o++] = field<uint8_t>(bg, 0x24);  // isIndoor
    sendKind(3, b, o);

    static uint8_t party[3800];
    for (uint32_t i = 0; i < 2; i++) {
        size_t n = SerializeParty(arrayItem(field<void*>(sp, kSetupParty), i), party, sizeof(party));
        if (n == 0) {
            Log("[watch] couldn't copy party %d for watchers", i);
            continue;
        }
        sendKind(i == 0 ? 5 : 6, party, n);
    }
    Log("[watch] streaming this battle: seed %016llx, rule %d, arena %d", static_cast<unsigned long long>(seed),
        b[8], arena);
}

void sendRecord(void* main) {
    void* client0 = arrayItem(field<void*>(main, kMainClients), 0);
    void* rec = field<void*>(client0, kClientRecData);
    if (rec == nullptr) return;
    uint32_t have = field<uint16_t>(rec, kRecWritePtr);
    const uint8_t* data = field<const uint8_t*>(rec, kRecBuf);
    if (data == nullptr || have <= gB.recSent) return;
    static uint8_t body[3600];
    while (gB.recSent < have) {
        uint32_t chunk = have - gB.recSent;
        if (chunk > sizeof(body) - 4) chunk = sizeof(body) - 4;
        memcpy(body, &gB.recSent, 4);
        memcpy(body + 4, data + gB.recSent, chunk);
        sendKind(4, body, chunk + 4);
        gB.recSent += chunk;
    }
}

// What changed since the last phase: send-ins, HP, faints.
void diffState(void* pokecon, int front) {
    for (uint32_t c = 0; c < kClients; c++) {
        void* party = partyOf(pokecon, c);
        if (party == nullptr) continue;
        for (int f = 0; f < front; f++) {
            auto* bpp = member(party, static_cast<uint8_t>(f));
            uint8_t id = bpp ? bpp->GetID() : 0xff;
            if (bpp && id != gB.lastFront[c][f] && !bpp->IsDead()) {
                char name[kNameLen];
                monName(bpp, name, sizeof(name));
                if (c == 0 || c == 2)
                    addLine("Go, %s!", name);
                else if (gB.competitor != 0)
                    addLine("%s sent out %s!", gB.foe, name);
            }
            gB.lastFront[c][f] = id;
        }
        for (uint8_t i = 0; i < memberCount(party); i++) {
            auto* bpp = member(party, i);
            if (bpp == nullptr) continue;
            uint8_t id = bpp->GetID();
            if (id >= 32) continue;
            int32_t hp = bpp->GetValue(BTL_POKEPARAM::ValueID::BPP_HP);
            int32_t max = bpp->GetValue(BTL_POKEPARAM::ValueID::BPP_MAX_HP);
            int32_t was = gB.lastHp[id];
            gB.lastHp[id] = hp;
            if (was < 0 || was == hp || max <= 0) continue;
            char name[kNameLen], pct[16];
            monName(bpp, name, sizeof(name));
            if (hp <= 0) {
                addLine("%s fainted!", name);
            } else {
                int d = (hp - was) * 100 / max;
                if (d == 0) d = hp > was ? 1 : -1;
                snprintf(pct, sizeof(pct), "%+d%%", d);
                addLine("%s %s", name, pct);
            }
        }
    }
}

// What everyone chose this turn: "Infernape used Flamethrower!"
void describeChoices(void* pokecon, SVCL_ACTION::Object* ins) {
    for (uint8_t c = 0; c < kClients; c++) {
        if (partyOf(pokecon, c) == nullptr) continue;
        uint8_t n = SVCL_ACTION::GetNumAction(ins, c);
        for (uint8_t i = 0; i < n && i < 3; i++) {
            auto* p = SVCL_ACTION::Get(ins, c, i);
            if (p == nullptr) continue;
            uint64_t raw = static_cast<uint64_t>(p->fields.raw);
            uint8_t cmd = static_cast<uint8_t>(raw & 0xf);
            uint8_t pokeId = static_cast<uint8_t>((raw >> 4) & 0x1f);
            auto* bpp = findById(pokecon, pokeId);
            char name[kNameLen];
            monName(bpp, name, sizeof(name));
            if (bpp == nullptr) continue;
            if (gameFn<bool (*)(uint64_t*, const void*)>(kActIsFight)(&raw, nullptr)) {
                int32_t waza = gameFn<int32_t (*)(uint64_t*, const void*)>(kActGetWazaID)(&raw, nullptr);
                char move[32];
                StringToAscii(gameFn<void* (*)(int32_t, const void*)>(kGetWazaName)(waza, nullptr), move, sizeof(move));
                addLine("%s used %s!", name, move[0] ? move : "a move");
            } else if (cmd == 2) {
                addLine("%s: an item was used", name);
            } else if (cmd == 4) {
                addLine("%s tried to run!", name);
            }
        }
    }
}

size_t putMon(uint8_t* b, size_t off, const Mon& m) {
    memcpy(b + off, m.name, kNameLen);
    off += kNameLen;
    b[off++] = m.level;
    memcpy(b + off, &m.hp, 2);
    memcpy(b + off + 2, &m.maxHp, 2);
    off += 4;
    b[off++] = m.flags;
    return off;
}

void countSide(void* pokecon, uint32_t a, uint32_t b2, uint8_t& alive, uint8_t& total) {
    alive = total = 0;
    for (uint32_t c : {a, b2}) {
        void* party = partyOf(pokecon, c);
        for (uint8_t i = 0; i < memberCount(party); i++) {
            auto* bpp = member(party, i);
            if (bpp == nullptr) continue;
            total++;
            if (!bpp->IsDead()) alive++;
        }
    }
}

void sendFrame(void* pokecon, int front, uint8_t kind, uint8_t result) {
    if (!gB.watchable || !IsConnected() || OthersInRoom() == 0) {
        gB.lineCount = 0;
        return;
    }
    static uint8_t buf[1400];
    size_t off = 0;
    buf[off++] = kVersion;
    buf[off++] = kind;
    memcpy(buf + off, &gB.turn, 2);
    off += 2;
    buf[off++] = gB.competitor;
    buf[off++] = result;
    memcpy(buf + off, gB.foe, 24);
    off += 24;

    // Your side: you (client 0) and a partner (client 2); theirs: 1 and 3.
    for (int side = 0; side < 2; side++) {
        Mon mons[kMaxFront * 2];
        int count = 0;
        uint32_t clients[2] = {side == 0 ? 0u : 1u, side == 0 ? 2u : 3u};
        for (uint32_t c : clients) {
            void* party = pokecon ? partyOf(pokecon, c) : nullptr;
            for (int f = 0; f < front && count < kMaxFront; f++) {
                auto* bpp = member(party, static_cast<uint8_t>(f));
                if (bpp) mons[count++] = readMon(bpp);
            }
        }
        buf[off++] = static_cast<uint8_t>(count);
        for (int i = 0; i < count; i++) off = putMon(buf, off, mons[i]);
    }
    uint8_t ma = 0, mt = 0, fa = 0, ft = 0;
    if (pokecon) {
        countSide(pokecon, 0, 2, ma, mt);
        countSide(pokecon, 1, 3, fa, ft);
    }
    buf[off++] = ma;
    buf[off++] = mt;
    buf[off++] = fa;
    buf[off++] = ft;
    buf[off++] = static_cast<uint8_t>(gB.lineCount);
    for (int i = 0; i < gB.lineCount; i++) {
        size_t len = strnlen(gB.lines[i], kLineLen - 1);
        buf[off++] = static_cast<uint8_t>(len);
        memcpy(buf + off, gB.lines[i], len);
        off += len;
    }
    gB.lineCount = 0;
    SendWatchFrame(buf, off);
}

// ================================================================ watcher side

struct Watched {
    uint16_t pid = 0;
    char battler[25] = {};
    bool over = false;
    uint8_t result = 0, competitor = 0;
    uint16_t turn = 0;
    char foe[25] = {};
    WatchMon mine[kMaxFront], theirs[kMaxFront];
    uint8_t mineCount = 0, theirCount = 0;
    uint8_t mineAlive = 0, mineTotal = 0, foeAlive = 0, foeTotal = 0;
    char log[kMaxLines][kLineLen] = {};
    int logCount = 0;
    uint64_t lastMs = 0;
};
constexpr int kMaxWatched = 4;
Watched gWatched[kMaxWatched];
uint16_t gWatching = 0;  // battler being watched (player ID), 0 = none
nn::os::MutexType gWatchMutex;
bool gWatchMutexReady = false;

void ensureWatchMutex() {
    if (!gWatchMutexReady) {
        nn::os::InitializeMutex(&gWatchMutex, false, 0);
        gWatchMutexReady = true;
    }
}

constexpr uint64_t kStaleMs = 90000;  // a battle with no frame for 90 s is gone

bool parseMon(const uint8_t* d, size_t len, size_t& off, WatchMon& m) {
    if (off + kNameLen + 6 > len) return false;
    memcpy(m.name, d + off, kNameLen);
    m.name[kNameLen - 1] = 0;
    off += kNameLen;
    m.level = d[off++];
    memcpy(&m.hp, d + off, 2);
    memcpy(&m.maxHp, d + off + 2, 2);
    off += 4;
    m.shiny = d[off] & 1;
    m.fainted = d[off] & 2;
    off++;
    return true;
}
}  // namespace

// ---------------------------------------------------------------- battler hooks

void WatchPhase(void* generator, void* insObj, bool turnStart) {
    if (IsSpectating()) return;  // the battle you're watching isn't yours to stream
    auto* ins = static_cast<SVCL_ACTION::Object*>(insObj);
    void* main = field<void*>(generator, kGenMainModule);
    void* env = field<void*>(generator, kGenBattleEnv);
    void* pokecon = field<void*>(env, kEnvPokecon);
    if (main == nullptr || pokecon == nullptr) return;

    // A new battle: none going on, or a different battle (generator/module).
    if (!gB.active || gB.generator != generator || gB.main != main) startBattle(generator, main, pokecon);
    if (!gB.watchable) return;  // nothing to read or send for other battles
    bool online = IsConnected() && OthersInRoom() > 0;
    if (online && !gB.fullStarted) {
        gB.fullStarted = true;
        gB.full = !SyncActive();  // duo battles: the live card only, for now
        if (gB.full) sendFullStart(main);
    }
    if (online && gB.full) sendRecord(main);

    int front = frontCount(pokecon, field<int32_t>(main, kMainRule));
    diffState(pokecon, front);
    if (turnStart) {
        gB.turn++;
        if (ins != nullptr) describeChoices(pokecon, ins);
    }
    sendFrame(pokecon, front, 1, 0);
}

void WatchFieldTick() {
    if (!gB.active) return;
    // The battle module marks itself finished; give the game half a second
    // in the field to write the result before reading it.
    if (gB.overFrames == 0) {
        bool finished = field<bool>(gB.main, kMainFinalizeStarted) || field<bool>(gB.main, kMainFinalized);
        if (!finished) return;
        if (gB.full && IsConnected()) sendRecord(gB.main);  // the last turn's record
    }
    if (++gB.overFrames < 30) return;
    auto* sp = static_cast<BATTLE_SETUP_PARAM::Object*>(gB.setupParam);
    int32_t result = sp ? sp->fields.result : -1;
    const char* what = result == kResultWin       ? "won!"
                       : result == kResultLose    ? "lost."
                       : result == kResultRun     ? "got away."
                       : result == kResultCapture ? "caught it!"
                                                  : "is over.";
    char line[kLineLen];
    snprintf(line, sizeof(line), "The battle %s", what);
    addLine("%s", line);
    // The battle's objects may be gone now, so don't read them again: the
    // watcher keeps the Pokémon from the last frame.
    {
        static uint8_t buf[256];
        size_t off = 0;
        buf[off++] = kVersion;
        buf[off++] = 2;  // over
        memcpy(buf + off, &gB.turn, 2);
        off += 2;
        buf[off++] = gB.competitor;
        buf[off++] = static_cast<uint8_t>(result < 0 ? 0xff : result);
        memcpy(buf + off, gB.foe, 24);
        off += 24;
        buf[off++] = 0;  // no Pokémon: keep what the watcher has
        buf[off++] = 0;
        for (int i = 0; i < 4; i++) buf[off++] = 0;
        buf[off++] = static_cast<uint8_t>(gB.lineCount);
        for (int i = 0; i < gB.lineCount; i++) {
            size_t len = strnlen(gB.lines[i], kLineLen - 1);
            buf[off++] = static_cast<uint8_t>(len);
            memcpy(buf + off, gB.lines[i], len);
            off += len;
        }
        if (gB.watchable && IsConnected() && OthersInRoom() > 0) SendWatchFrame(buf, off);
    }
    Log("[watch] battle against %s over, result %d", gB.foe, result);
    gB = Battle{};
}

// ---------------------------------------------------------------- watcher side

void WatchReceive(uint16_t pid, const char* battlerName, const uint8_t* d, size_t len) {
    if (len >= 2 && d[0] == kVersion && d[1] >= 3 && d[1] <= 6) {
        SpectateReceive(pid, d[1], d + 2, len - 2);  // the battle itself (spectate.cpp)
        return;
    }
    if (len >= 2 && d[0] == kVersion && d[1] == 2) SpectateBattleOver(pid);
    if (len < 30 || d[0] != kVersion) return;
    ensureWatchMutex();
    nn::os::LockMutex(&gWatchMutex);
    Watched* w = nullptr;
    for (auto& x : gWatched) {
        if (x.pid == pid) w = &x;
    }
    if (w == nullptr) {  // reuse an empty or the oldest slot
        w = &gWatched[0];
        for (auto& x : gWatched) {
            if (x.pid == 0 || x.lastMs < w->lastMs) w = &x;
            if (x.pid == 0) break;
        }
        *w = Watched{};
        w->pid = pid;
    }
    snprintf(w->battler, sizeof(w->battler), "%s", battlerName);
    size_t off = 1;
    uint8_t kind = d[off++];
    uint16_t turn;
    memcpy(&turn, d + off, 2);
    off += 2;
    w->competitor = d[off++];
    w->result = d[off++];
    memcpy(w->foe, d + off, 24);
    w->foe[24] = 0;
    off += 24;
    if (kind == 1 && w->over) {  // a new battle by the same player
        w->over = false;
        w->logCount = 0;
    }
    w->turn = turn;
    w->over = kind == 2;
    bool ok = true;
    for (int side = 0; side < 2 && ok; side++) {
        if (off >= len) {
            ok = false;
            break;
        }
        uint8_t count = d[off++];
        if (count == 0) continue;  // "over" frames keep the last Pokémon shown
        WatchMon* dst = side == 0 ? w->mine : w->theirs;
        uint8_t got = 0;
        for (uint8_t i = 0; i < count && ok; i++) {
            WatchMon m{};
            ok = parseMon(d, len, off, m);
            if (ok && got < kMaxFront) dst[got++] = m;
        }
        (side == 0 ? w->mineCount : w->theirCount) = got;
    }
    if (ok && off + 5 <= len) {
        uint8_t ma = d[off], mt = d[off + 1], fa = d[off + 2], ft = d[off + 3];
        if (mt || ft) w->mineAlive = ma, w->mineTotal = mt, w->foeAlive = fa, w->foeTotal = ft;
        off += 4;
        uint8_t lines = d[off++];
        for (uint8_t i = 0; i < lines && off < len; i++) {
            uint8_t l = d[off++];
            if (off + l > len) break;
            if (w->logCount >= kMaxLines) {
                memmove(w->log[0], w->log[1], sizeof(w->log[0]) * (kMaxLines - 1));
                w->logCount = kMaxLines - 1;
            }
            size_t cl = l < kLineLen - 1 ? l : kLineLen - 1;
            memcpy(w->log[w->logCount], d + off, cl);
            w->log[w->logCount][cl] = 0;
            w->logCount++;
            off += l;
        }
    }
    w->lastMs = NowMs();
    nn::os::UnlockMutex(&gWatchMutex);
}

uint16_t NewestLiveBattler(char* name, size_t cap) {
    ensureWatchMutex();
    nn::os::LockMutex(&gWatchMutex);
    uint64_t now = NowMs();
    Watched* best = nullptr;
    for (auto& x : gWatched) {
        if (x.pid != 0 && !x.over && now - x.lastMs < kStaleMs && (best == nullptr || x.lastMs > best->lastMs)) best = &x;
    }
    uint16_t pid = best ? best->pid : 0;
    if (best) snprintf(name, cap, "%s", best->battler);
    nn::os::UnlockMutex(&gWatchMutex);
    return pid;
}

// B: watch the next battle going on (newest first), or stop. Returns a line
// for chat.
const char* WatchCycle() {
    ensureWatchMutex();
    nn::os::LockMutex(&gWatchMutex);
    uint64_t now = NowMs();
    // Battles going on, newest first.
    Watched* live[kMaxWatched];
    int n = 0;
    for (auto& x : gWatched) {
        if (x.pid != 0 && !x.over && now - x.lastMs < kStaleMs) live[n++] = &x;
    }
    for (int i = 0; i < n; i++) {
        for (int j = i + 1; j < n; j++) {
            if (live[j]->lastMs > live[i]->lastMs) {
                Watched* t = live[i];
                live[i] = live[j];
                live[j] = t;
            }
        }
    }
    int cur = -1;
    for (int i = 0; i < n; i++) {
        if (live[i]->pid == gWatching) cur = i;
    }
    const char* note;
    if (n == 0) {
        gWatching = 0;
        note = "No battles going on in your room right now.";
    } else if (cur + 1 < n) {
        gWatching = live[cur + 1]->pid;
        static char watching[96];
        snprintf(watching, sizeof(watching), "Watching %s's battle against %s. B: %s", live[cur + 1]->battler,
                 live[cur + 1]->foe, cur + 2 < n ? "next battle" : "stop watching");
        note = watching;
    } else {
        gWatching = 0;
        note = "Stopped watching.";
    }
    nn::os::UnlockMutex(&gWatchMutex);
    return note;
}

bool GetWatchView(WatchView& out) {
    ensureWatchMutex();
    nn::os::LockMutex(&gWatchMutex);
    bool have = false;
    uint64_t now = NowMs();
    for (auto& x : gWatched) {
        if (gWatching == 0 || x.pid != gWatching) continue;
        // After the battle ends, keep the card up for 10 s, then close it.
        if ((x.over && now - x.lastMs > 10000) || now - x.lastMs > kStaleMs) {
            gWatching = 0;
            break;
        }
        snprintf(out.battler, sizeof(out.battler), "%s", x.battler);
        snprintf(out.foe, sizeof(out.foe), "%s", x.foe);
        out.turn = x.turn;
        out.over = x.over;
        out.result = x.result;
        out.mineCount = x.mineCount;
        out.theirCount = x.theirCount;
        memcpy(out.mine, x.mine, sizeof(out.mine));
        memcpy(out.theirs, x.theirs, sizeof(out.theirs));
        out.mineAlive = x.mineAlive, out.mineTotal = x.mineTotal;
        out.foeAlive = x.foeAlive, out.foeTotal = x.foeTotal;
        out.logCount = x.logCount;
        memcpy(out.log, x.log, sizeof(out.log));
        have = true;
    }
    nn::os::UnlockMutex(&gWatchMutex);
    return have;
}

}  // namespace coop
