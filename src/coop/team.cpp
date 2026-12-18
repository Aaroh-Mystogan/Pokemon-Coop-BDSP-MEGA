// Tag battles with your teammate's real team.
//
// When your team challenge starts, your game shares your party through the
// server. When a teammate's party has arrived and you start a trainer battle,
// the battle becomes a 2-vs-2 multi battle:
//   - your Pokémon on the left, controlled by you,
//   - your teammate's actual Pokémon on the right, controlled by the game's AI,
//   - against the trainer (doubled, if they were alone, so it's 2 vs 2).
// Your teammate's game does the same from their side, so both of you fight
// the leader together with both teams, and both results are reported.
//
// A party is shared as the game's own Pokémon data, copied byte for byte:
//   u8 count, then per Pokémon:
//   u16 coreLen, u16 calcLen, u8 isEncoded, u8 isFastMode, core bytes, calc bytes
//
// Main thread only. Called from battle.cpp (field tick, battle setup) and
// from the Mega module's SetupBattleTrainer hook through bridge.cpp.

#include "nn/result.h"
#include "exlaunch.hpp"
#include "externals/Dpr/Battle/Logic/BATTLE_SETUP_PARAM.h"
#include "externals/Dpr/Battle/Logic/BtlRule.h"
#include "externals/PlayerWork.h"
#include "externals/Pml/PokeParty.h"
#include "externals/Pml/PokePara/PokemonParam.h"

#include "coop.hpp"
#include "protocol.hpp"

namespace coop {

namespace {
using Pml::PokePara::PokemonParam;

constexpr size_t kMaxTeamBytes = 3072;
constexpr int kPartnerClient = 2;  // battle clients: 0 you, 1 enemy, 2 partner, 3 second enemy

uint16_t gSharedForLobby = 0;  // lobby we've already sent our party to
bool gTagPending = false;      // set by TagBattleOverride, used right after setup

System::Byte_array* coreBytes(PokemonParam::Object* pp) {
    auto* acc = pp->fields.m_accessor;
    return acc ? acc->fields.m_pCoreData : nullptr;
}
System::Byte_array* calcBytes(PokemonParam::Object* pp) {
    auto* acc = pp->fields.m_accessor;
    return acc ? acc->fields.m_pCalcData : nullptr;
}

size_t serializeParty(Pml::PokeParty::Object* party, uint8_t* out, size_t cap) {
    if (party == nullptr || cap < 1) return 0;
    uint32_t count = party->fields.m_memberCount;
    if (count > 6) count = 6;
    size_t n = 1;
    uint8_t written = 0;
    for (uint32_t i = 0; i < count; i++) {
        auto* pp = party->GetMemberPointer(i);
        if (pp == nullptr) continue;
        auto* core = coreBytes(pp);
        auto* calc = calcBytes(pp);
        if (core == nullptr || core->max_length == 0) continue;
        uint16_t coreLen = static_cast<uint16_t>(core->max_length);
        uint16_t calcLen = calc ? static_cast<uint16_t>(calc->max_length) : 0;
        if (n + 6 + coreLen + calcLen > cap) break;
        memcpy(out + n, &coreLen, 2);
        memcpy(out + n + 2, &calcLen, 2);
        out[n + 4] = pp->fields.m_accessor->fields.m_accessState.isEncoded;
        out[n + 5] = pp->fields.m_accessor->fields.m_accessState.isFastMode;
        n += 6;
        memcpy(out + n, core->m_Items, coreLen);
        n += coreLen;
        if (calcLen) memcpy(out + n, calc->m_Items, calcLen);
        n += calcLen;
        written++;
    }
    out[0] = written;
    return written ? n : 0;
}

// Copies one shared Pokémon's bytes into a freshly made PokemonParam.
PokemonParam::Object* makePokemon(const uint8_t* p, uint16_t coreLen, uint16_t calcLen, bool encoded, bool fast) {
    auto* pp = PokemonParam::newInstance(static_cast<int32_t>(1), static_cast<uint16_t>(5), static_cast<uint64_t>(0));
    if (pp == nullptr) return nullptr;
    auto* core = coreBytes(pp);
    auto* calc = calcBytes(pp);
    if (core == nullptr || core->max_length != coreLen || (calcLen && (calc == nullptr || calc->max_length != calcLen))) {
        Log("Teammate's Pokémon data has an unexpected size (%d/%d), skipped", coreLen, calcLen);
        return nullptr;
    }
    memcpy(core->m_Items, p, coreLen);
    if (calcLen) memcpy(calc->m_Items, p + coreLen, calcLen);
    // CoreParam keeps its own pointers to the same buffers; if they're separate copies, fill them too.
    auto* ownCore = static_cast<System::Byte_array*>(pp->fields.m_coreData);
    auto* ownCalc = static_cast<System::Byte_array*>(pp->fields.m_calcData);
    if (ownCore && ownCore != core && ownCore->max_length == coreLen) memcpy(ownCore->m_Items, p, coreLen);
    if (calcLen && ownCalc && ownCalc != calc && ownCalc->max_length == calcLen)
        memcpy(ownCalc->m_Items, p + coreLen, calcLen);
    pp->fields.m_accessor->fields.m_accessState.isEncoded = encoded;
    pp->fields.m_accessor->fields.m_accessState.isFastMode = fast;
    return pp;
}

// Puts the teammate's Pokémon into the partner's party. Returns how many.
int fillPartnerParty(Pml::PokeParty::Object* target, const uint8_t* data, size_t len) {
    if (target == nullptr || len < 1) return 0;
    uint8_t count = data[0];
    size_t off = 1;
    int placed = 0;
    for (uint8_t i = 0; i < count && placed < 6; i++) {
        if (off + 6 > len) break;
        uint16_t coreLen, calcLen;
        memcpy(&coreLen, data + off, 2);
        memcpy(&calcLen, data + off + 2, 2);
        bool encoded = data[off + 4] != 0, fast = data[off + 5] != 0;
        off += 6;
        if (off + coreLen + calcLen > len) break;
        auto* pp = makePokemon(data + off, coreLen, calcLen, encoded, fast);
        off += coreLen + calcLen;
        if (pp == nullptr) continue;
        if (static_cast<uint32_t>(placed) < target->fields.m_memberCount) {
            target->ReplaceMember(placed, pp);
        } else if (!target->AddMember(pp)) {
            break;
        }
        placed++;
    }
    if (placed == 0) return 0;
    while (target->fields.m_memberCount > static_cast<uint32_t>(placed)) {
        target->RemoveMember(target->fields.m_memberCount - 1);
    }
    return placed;
}
// ---- the second opponent: another of the same leader's teams
//
// Gym Leaders, the Elite Four and the Champion have several teams each in the
// trainer table (separate trainer IDs with the same trainer type). For a duo
// we put two of them on the other side: the team you'd normally face, plus
// the leader's other team whose lead Pokémon is closest in level, so the
// second team is about as strong as the first. Read from the game's own
// table (TrainerSystem.TrainerTable), so it follows Luminescent's data.
constexpr uintptr_t kGetTrainerTable = 0x2CC14C0;  // TrainerSystem.get_TrainerTable()
constexpr size_t kTableTrainerData = 0x20;         // TrainerTable.TrainerData (SheetTrainerData[])
constexpr size_t kTableTrainerPoke = 0x28;         // TrainerTable.TrainerPoke (SheetTrainerPoke[])
constexpr size_t kDataTypeId = 0x10;               // SheetTrainerData.TypeID
constexpr size_t kPokeId = 0x10;                   // SheetTrainerPoke.ID
constexpr size_t kPokeP1Level = 0x19;              // SheetTrainerPoke.P1Level
constexpr size_t kArrayLength = 0x18, kArrayItems = 0x20;  // Il2CppArray layout

template <typename T>
T fieldAt(const void* obj, size_t off) {
    return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(obj) + off);
}

struct RefArray {
    const void* arr = nullptr;
    uint64_t size() const { return arr ? fieldAt<uint64_t>(arr, kArrayLength) : 0; }
    const void* at(uint64_t i) const { return i < size() ? fieldAt<const void*>(arr, kArrayItems + i * 8) : nullptr; }
};

// Lead level of a trainer's team, or 0 if it has none.
int leadLevel(const RefArray& pokes, int32_t trainer) {
    const void* row = pokes.at(static_cast<uint64_t>(trainer));
    if (row == nullptr || fieldAt<int32_t>(row, kPokeId) != trainer) {  // not stored by ID: look it up
        row = nullptr;
        for (uint64_t i = 0; i < pokes.size(); i++) {
            const void* r = pokes.at(i);
            if (r && fieldAt<int32_t>(r, kPokeId) == trainer) {
                row = r;
                break;
            }
        }
    }
    return row ? fieldAt<uint8_t>(row, kPokeP1Level) : 0;
}

int32_t secondTeamOf(int32_t trainer) {
    using Fn = void* (*)(const void*);
    void* table = reinterpret_cast<Fn>(exl::util::modules::GetTargetOffset(kGetTrainerTable))(nullptr);
    if (table == nullptr) return trainer;
    RefArray data{fieldAt<const void*>(table, kTableTrainerData)};
    RefArray pokes{fieldAt<const void*>(table, kTableTrainerPoke)};
    const void* mine = data.at(static_cast<uint64_t>(trainer));
    // Check the table is indexed by trainer ID, using the game's own lookup.
    constexpr uintptr_t kGetTrainerData = 0x2CC1530;  // TrainerSystem.GetTrainerData(TrainerID)
    using DataFn = void* (*)(int32_t, const void*);
    void* viaGame = reinterpret_cast<DataFn>(exl::util::modules::GetTargetOffset(kGetTrainerData))(trainer, nullptr);
    if (mine == nullptr || mine != viaGame) {
        Log("Duo opponents: trainer table isn't laid out as expected; using trainer %d twice", trainer);
        return trainer;
    }
    int32_t type = fieldAt<int32_t>(mine, kDataTypeId);
    int level = leadLevel(pokes, trainer);

    int32_t best = trainer;
    int bestScore = 1 << 30;
    for (uint64_t id = 1; id < data.size(); id++) {
        if (static_cast<int32_t>(id) == trainer) continue;
        const void* row = data.at(id);
        if (row == nullptr || fieldAt<int32_t>(row, kDataTypeId) != type) continue;
        int lv = leadLevel(pokes, static_cast<int32_t>(id));
        if (lv == 0) continue;  // no team
        int dist = static_cast<int>(id > static_cast<uint64_t>(trainer) ? id - trainer : trainer - id);
        int score = (lv > level ? lv - level : level - lv) * 10000 + dist;  // closest level, then nearest ID
        if (score < bestScore) {
            bestScore = score;
            best = static_cast<int32_t>(id);
        }
    }
    Log("Duo opponents: trainer %d (lead Lv%d) and trainer %d (lead Lv%d), trainer type %d", trainer, level, best,
        leadLevel(pokes, best), type);
    return best;
}
}  // namespace

// For watching battles (spectate.cpp, watch.cpp): the same byte-for-byte party copy.
size_t SerializeParty(void* party, uint8_t* out, size_t cap) {
    return serializeParty(static_cast<Pml::PokeParty::Object*>(party), out, cap);
}
int FillParty(void* party, const uint8_t* data, size_t len) {
    return fillPartnerParty(static_cast<Pml::PokeParty::Object*>(party), data, len);
}

void TeamTick() {
    // Share as soon as you're in a lobby, so teammates have your team before it starts.
    uint16_t lobby = GetLobby().id;
    if (lobby == 0 || !IsConnected()) {
        gSharedForLobby = 0;
        return;
    }
    if (gSharedForLobby == lobby) return;
    static uint8_t buf[kMaxTeamBytes];
    size_t n = serializeParty(PlayerWork::get_playerParty(), buf, sizeof(buf));
    if (n == 0) return;
    SendPartyShare(lobby, buf, n);
    gSharedForLobby = lobby;
    Log("Shared your team (%d Pokémon, %d bytes) with your teammates", buf[0], static_cast<int>(n));
}

bool TagBattleOverride(int32_t enemyID0, int32_t* rule, int32_t* enemyID1, int32_t* partnerID) {
    gTagPending = false;
    if (IsSpectating()) return false;  // setting up a battle to watch, not to play
    const Settings& s = GetSettings();
    if (!s.tagBattles || rule == nullptr || enemyID1 == nullptr || partnerID == nullptr) return false;
    uint16_t lobby = 0;
    uint8_t kind = 0;
    uint16_t target = 0;
    if (!GetStartedLobby(lobby, kind, target) || !HasTeammateParty(lobby)) return false;
    if (*partnerID != 0) return false;  // already a story tag battle: leave it alone
    using Dpr::Battle::Logic::BtlRule;
    if (*rule != static_cast<int32_t>(BtlRule::BTL_RULE_SINGLE) && *rule != static_cast<int32_t>(BtlRule::BTL_RULE_DOUBLE))
        return false;
    *rule = static_cast<int32_t>(BtlRule::BTL_RULE_DOUBLE);
    // A trainer who fights alone gets a second side so it's 2 vs 2: another of their own teams.
    if (*enemyID1 == 0) *enemyID1 = secondTeamOf(enemyID0);
    // The partner's look: the player-character trainer (Dpr.Trainer.TrainerID.HERO_01 = 487)
    // so your friend shows up as a trainer like you, not as a copy of the leader.
    constexpr int32_t kHeroTrainer = 487;
    *partnerID = s.partnerTrainer > 0 ? s.partnerTrainer : kHeroTrainer;
    gTagPending = true;
    Log("Tag battle: you + teammate vs trainer %d / %d (partner look: trainer %d)", enemyID0, *enemyID1, *partnerID);
    return true;
}

bool TagBattleAfterSetup(void* setupParam) {
    if (!gTagPending) return false;
    gTagPending = false;
    auto* param = static_cast<Dpr::Battle::Logic::BATTLE_SETUP_PARAM::Object*>(setupParam);
    auto* parties = param ? param->fields.party : nullptr;
    if (parties == nullptr || parties->max_length <= static_cast<uint64_t>(kPartnerClient) ||
        parties->m_Items[kPartnerClient] == nullptr) {
        Log("Tag battle: the game didn't make a partner slot, so your teammate's team couldn't join");
        return false;
    }
    static uint8_t buf[kMaxTeamBytes];
    uint16_t from = 0;
    size_t n = CopyTeammateParty(buf, sizeof(buf), from);
    int placed = fillPartnerParty(parties->m_Items[kPartnerClient], buf, n);
    if (placed == 0) {
        Log("Tag battle: couldn't load your teammate's team; the partner keeps the trainer's own team");
        return false;
    }
    Log("Tag battle: %d of player #%d's Pokémon are fighting beside you", placed, from);
    SyncBegin(setupParam, GetLobby().amHost);  // live 2v2: you each choose for your own Pokémon
    return true;
}

}  // namespace coop
