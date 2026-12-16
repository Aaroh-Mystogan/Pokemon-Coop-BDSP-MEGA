// Solo or Duo, asked inside the game right before a trainer battle.
//
// We hook the script engine's command runner (EvDataManager.RunEvCmd). When
// a script reaches _TRAINER_BTL_SET and other players are in your room, the
// script waits (the hook returns false, which the engine treats as "not done
// yet, run me again next frame") while the overlay asks:
//
//   - Nobody is waiting for a partner against this trainer: [Solo] [Duo]
//       Solo: the battle runs normally.
//       Duo:  opens a 2-player lobby on the server for this trainer, posts a
//             message in everyone's in-game chat, and waits. Whoever walks up
//             to the same trainer gets asked to join. When they've joined and
//             both teams have arrived, both games start the battle as a 2v2
//             tag battle (team.cpp). B while waiting = battle solo instead.
//   - Someone is already waiting against this trainer: [Join <name>] [Solo]
//
// Main thread only, except GetPrompt / AnswerPrompt (overlay, render thread),
// which go through a mutex.

#include <cstdio>
#include <cstring>

#include "nn/result.h"
#include "exlaunch.hpp"
#include "nn/os.h"
#include "externals/Dpr/EvScript/EvCmdID.h"
#include "externals/Dpr/EvScript/EvDataManager.h"
#include "externals/EvData.h"
#include "externals/PlayerWork.h"

#include "coop.hpp"

namespace coop {

namespace {
constexpr uint8_t kBattleFree = 3;  // server lobby kind: no badge bookkeeping, the game gives the badge itself
constexpr uint64_t kQueryTimeoutMs = 1500;
constexpr uint64_t kLobbyTimeoutMs = 5000;
constexpr uint64_t kPartyWaitMs = 8000;

enum class Step { Idle, Query, Ask, HostOpening, HostWaiting, Joining, JoinWaiting, Go };

struct State {
    Step step = Step::Idle;
    int32_t trainer = 0;
    uint64_t since = 0;
    uint32_t duoSeq = 0, errSeq = 0;
    DuoAnswer duo;
    uint16_t lobby = 0;
    bool announced = false, readied = false, startSent = false;
    uint64_t startedAt = 0;
};
State gS;

nn::os::MutexType gPromptMutex;
volatile bool gPromptInit = false;
PromptView gPrompt;
volatile int gAnswer = -1;  // -1 none

void setPrompt(int kind, const char* title, const char* detail, const char* a = "", const char* b = "") {
    nn::os::LockMutex(&gPromptMutex);
    gPrompt.kind = kind;
    snprintf(gPrompt.title, sizeof(gPrompt.title), "%s", title);
    snprintf(gPrompt.detail, sizeof(gPrompt.detail), "%s", detail);
    snprintf(gPrompt.option[0], sizeof(gPrompt.option[0]), "%s", a);
    snprintf(gPrompt.option[1], sizeof(gPrompt.option[1]), "%s", b);
    gAnswer = -1;
    nn::os::UnlockMutex(&gPromptMutex);
}

void clearPrompt() { setPrompt(0, "", ""); }

int takeAnswer() {
    int a = gAnswer;
    if (a != -1) gAnswer = -1;
    return a;
}

int32_t argValue(EvData::Aregment::Object arg) {
    switch (static_cast<EvData::ArgType>(arg.fields.argType)) {
        case EvData::ArgType::Work:
            return PlayerWork::GetInt(arg.fields.data);
        case EvData::ArgType::Float: {
            float f;
            memcpy(&f, &arg.fields.data, sizeof(f));
            return static_cast<int32_t>(f);
        }
        default:
            return 0;
    }
}

// What kind of trainer this is, from the game's own trainer table
// (TrainerSystem.GetTrainerData -> SheetTrainerData.TypeID, Dpr.Trainer.TrainerType).
enum class Boss { None, GymLeader, EliteFour, Champion };

Boss bossKind(int32_t trainer) {
    constexpr uintptr_t kGetTrainerData = 0x2CC1530;  // TrainerSystem.GetTrainerData(TrainerID)
    constexpr size_t kTypeId = 0x10;                  // SheetTrainerData.TypeID
    using Fn = void* (*)(int32_t, const void*);
    void* data = reinterpret_cast<Fn>(exl::util::modules::GetTargetOffset(kGetTrainerData))(trainer, nullptr);
    if (data == nullptr) return Boss::None;
    int32_t type = *reinterpret_cast<int32_t*>(static_cast<uint8_t*>(data) + kTypeId);
    switch (type) {
        case 65: case 67: case 78: case 79: case 80: case 81: case 82: case 83:  // LEADER1..8
            return Boss::GymLeader;
        case 68: case 69: case 70: case 71:  // BIGFOUR1..4
            return Boss::EliteFour;
        case 72:  // CHAMPION
            return Boss::Champion;
        default:
            return Boss::None;
    }
}

const char* bossName(Boss b) {
    switch (b) {
        case Boss::GymLeader: return "the Gym Leader";
        case Boss::EliteFour: return "the Elite Four";
        case Boss::Champion: return "the Champion";
        default: return "this trainer";
    }
}

bool shouldAsk(int32_t trainer) {
    const Settings& s = GetSettings();
    if (s.duoAsk == 0 || trainer <= 0 || trainer > 0xFFFF) return false;
    if (s.duoAsk == 1) return true;
    if (s.duoAsk == 3) return bossKind(trainer) != Boss::None;
    for (int i = 0; i < s.duoTrainerCount; i++)
        if (s.duoTrainers[i] == trainer) return true;
    return false;
}

void goSolo(const char* note) {
    if (gS.lobby != 0) SendBattleLeave(gS.lobby);
    if (note && note[0]) ChatPush("", note);
    clearPrompt();
    gS.step = Step::Go;
}

// Runs once per frame while the script is parked on _TRAINER_BTL_SET.
// Returns true when the battle should go ahead (normally or as a duo).
bool step() {
    uint64_t now = NowMs();
    switch (gS.step) {
        case Step::Query: {
            DuoAnswer a;
            uint32_t seq = GetDuoAnswer(a);
            bool answered = seq != gS.duoSeq && a.trainer == static_cast<uint16_t>(gS.trainer);
            if (!answered && now - gS.since < kQueryTimeoutMs) return false;
            gS.duo = answered ? a : DuoAnswer{};
            char detail[160];
            const char* who = bossName(bossKind(gS.trainer));
            if (gS.duo.lobby != 0) {
                snprintf(detail, sizeof(detail), "%s is waiting for a partner against %s!", gS.duo.host, who);
                char join[24];
                snprintf(join, sizeof(join), "Join %.16s", gS.duo.host);
                setPrompt(1, "Team up?", detail, join, "Solo");
            } else {
                snprintf(detail, sizeof(detail), "Battle %s alone, or call your room for a 2v2 with a friend beside you.", who);
                setPrompt(1, "Solo or Duo?", detail, "Solo", "Duo");
            }
            gS.step = Step::Ask;
            return false;
        }
        case Step::Ask: {
            int a = takeAnswer();
            if (a == -1) return false;
            bool joinOffer = gS.duo.lobby != 0;
            bool wantsDuo = joinOffer ? a == 0 : a == 1;
            if (!wantsDuo) {
                goSolo("");
                return true;
            }
            gS.errSeq = GetBattleErrorSeq();
            gS.since = now;
            if (joinOffer) {
                SendBattleJoin(gS.duo.lobby);
                gS.lobby = gS.duo.lobby;
                gS.step = Step::Joining;
                setPrompt(2, "Joining...", "Hold on, joining your partner.");
            } else {
                SendBattleCreate(kBattleFree, static_cast<uint16_t>(gS.trainer), 2);
                gS.step = Step::HostOpening;
                setPrompt(2, "Calling your room...", "Opening a duo.");
            }
            return false;
        }
        case Step::HostOpening:
        case Step::Joining: {
            if (takeAnswer() == -2) {
                goSolo("Duo cancelled. Battling solo.");
                return true;
            }
            if (GetBattleErrorSeq() != gS.errSeq) {
                goSolo(gS.step == Step::Joining ? "Couldn't join (it may have started or filled up). Battling solo."
                                                 : "Couldn't open a duo. Battling solo.");
                return true;
            }
            LobbyView l = GetLobby();
            bool mine = l.id != 0 && (gS.step == Step::Joining ? l.id == gS.lobby : l.target == gS.trainer);
            if (!mine) {
                if (now - gS.since > kLobbyTimeoutMs) {
                    goSolo("The server didn't answer. Battling solo.");
                    return true;
                }
                return false;
            }
            gS.lobby = l.id;
            SendBattleReady(l.id, true);
            if (gS.step == Step::HostOpening) {
                char msg[160];
                Boss b = bossKind(gS.trainer);
                if (b == Boss::None)
                    snprintf(msg, sizeof(msg),
                             "[DUO] I'm about to battle trainer #%d and want a partner! Come talk to the same trainer to join me.",
                             gS.trainer);
                else
                    snprintf(msg, sizeof(msg), "[DUO] I'm about to battle %s and want a partner! Come talk to them to join me.",
                             bossName(b));
                SendChat(msg);
                setPrompt(2, "Waiting for a partner...", "Your room has been called in chat. Press B to battle solo instead.");
                gS.step = Step::HostWaiting;
            } else {
                setPrompt(2, "Joined!", "Waiting for both teams to arrive... Press B to battle solo instead.");
                gS.step = Step::JoinWaiting;
            }
            gS.since = now;
            return false;
        }
        case Step::HostWaiting:
        case Step::JoinWaiting: {
            if (takeAnswer() == -2) {
                goSolo("Duo cancelled. Battling solo.");
                return true;
            }
            LobbyView l = GetLobby();
            if (l.id != gS.lobby) {
                goSolo("Your partner left. Battling solo.");
                return true;
            }
            bool haveTeam = HasTeammateParty(l.id);
            if (gS.step == Step::HostWaiting && !gS.startSent && l.state == 0 && l.members >= 2 && l.allReady && haveTeam) {
                SendBattleStart(l.id);
                gS.startSent = true;
            }
            if (l.state == 1) {
                if (gS.startedAt == 0) gS.startedAt = now;
                if (haveTeam || now - gS.startedAt > kPartyWaitMs) {
                    ChatPush("", haveTeam ? "Duo battle starting!" : "Your partner's team didn't arrive; battling with the trainer's partner.");
                    clearPrompt();
                    gS.step = Step::Go;
                    return true;
                }
            }
            return false;
        }
        default:
            return true;
    }
}

HOOK_DEFINE_TRAMPOLINE(RunEvCmdDuo) {
    static bool Callback(Dpr::EvScript::EvDataManager::Object* __this, int32_t index) {
        if (index != static_cast<int32_t>(Dpr::EvScript::EvCmdID::NAME::_TRAINER_BTL_SET) || __this == nullptr) {
            return Orig(__this, index);
        }

        if (gS.step == Step::Idle) {
            auto* args = __this->fields._evArg;
            int32_t trainer = (args != nullptr && args->max_length > 1) ? argValue(args->m_Items[1]) : 0;
            // A finished duo whose partner hasn't reported yet: let it go so we can start a new one.
            LobbyView stale = GetLobby();
            if (stale.id != 0 && stale.id == LastReportedLobby()) SendBattleLeave(stale.id);
            // Already in a challenge started from the app, nobody around, or not wanted: battle as usual.
            if (!IsConnected() || OthersInRoom() == 0 || GetLobby().id != 0 || !shouldAsk(trainer)) {
                return Orig(__this, index);
            }
            gS = State{};
            gS.trainer = trainer;
            gS.since = NowMs();
            DuoAnswer ignored;
            gS.duoSeq = GetDuoAnswer(ignored);
            SendDuoQuery(static_cast<uint16_t>(trainer));
            gS.step = Step::Query;
            Log("[duo] trainer battle %d: asking Solo / Duo", trainer);
        }

        if (gS.step != Step::Go && !step()) return false;  // keep the script waiting

        bool done = Orig(__this, index);
        if (done) gS.step = Step::Idle;
        return done;
    }
};

}  // namespace

PromptView GetPrompt() {
    PromptView v;
    if (!gPromptInit) return v;
    nn::os::LockMutex(&gPromptMutex);
    v = gPrompt;
    nn::os::UnlockMutex(&gPromptMutex);
    return v;
}

void AnswerPrompt(int choice) { gAnswer = choice; }

void InstallDuoHooks() {
    static bool installed = false;
    if (installed) return;
    installed = true;
    nn::os::InitializeMutex(&gPromptMutex, false, 0);
    gPromptInit = true;
    // EvDataManager.RunEvCmd. Luminescent's own module hooks this too; installing
    // after its startup (we're called from the game's socket init) chains onto it.
    RunEvCmdDuo::InstallAtOffset(0x02c5b290);
}

}  // namespace coop
