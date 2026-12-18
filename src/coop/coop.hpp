#pragma once
// Pokemon Co-op client (subsdk3).
//
// Stage 1: connect to the co-op server from inside the game and send where the
// player is (map + position) 20 times a second, and keep a list of the other
// players in the room.
// Stage 2a: show the other players on your map as marker figures (ghosts.cpp).
//
// Threads:
//   main game thread  -> game.cpp: per-frame hook reads the player (only place
//                        that touches game objects)
//   coop-send thread  -> net.cpp: connects, sends HELLO / state / pings
//   coop-recv thread  -> net.cpp: reads snapshots, metas, leaves, chat

#include <cstdint>
#include <cstddef>

namespace coop {

// ---------------------------------------------------------------- settings (config.cpp)
struct Settings {
    char host[64] = {};
    uint16_t port = 4100;
    char room[17] = {};
    char name[25] = {};
    char password[17] = {};
    bool tagBattles = true;      // tag_battles = on/off: teammates' teams join your trainer battles
    int32_t partnerTrainer = 0;  // partner_trainer = N: trainer ID whose look the partner uses (0 = player character, 487; Dawn is 490)
    int duoAsk = 3;              // duo_ask = bosses (3, default) / all (1) / off (0) / list of trainer IDs (2)
    int32_t duoTrainers[32] = {};
    int duoTrainerCount = 0;
    bool loaded = false;
};

// Reads rom:/coop/pokemon-coop.ini: the app's PLAY button writes it into the
// small PokemonCoopSettings Ryujinx mod (the game can't use the SD card).
bool LoadSettings(Settings& out);
// The settings the network thread loaded.
const Settings& GetSettings();

// Path to a writable file, or "" when there's nowhere to write (always, in
// this game: it has no SD card permission). Callers skip the file then.
void SdPath(char* out, size_t cap, const char* rel);

// ---------------------------------------------------------------- local player (game.cpp)
struct LocalState {
    bool inField = false;   // a field player exists right now
    int32_t zone = -1;
    float x = 0, y = 0, z = 0, yaw = 0, speed = 0;
    uint8_t form = 0;       // 0 walk, 1 run, 2 bike, 3 surf (best effort)
    uint8_t flags = 0;
    uint32_t frame = 0;     // increments every captured frame
    // Your look, sent when you join so friends see your trainer (ghosts.cpp).
    uint16_t fashion = 0;   // PlayerWork.playerFashion (outfit ID)
    uint8_t color = 0;      // PlayerWork.colorID (skin tone)
    uint8_t gender = 0;     // 0 male, 1 female
};

// Thread-safe copy of the latest captured local state.
LocalState GetLocalState();

// Installs the per-frame hook once the field player exists. Called by the send
// thread until it returns true.
bool TryInstallFieldHook();

// ---------------------------------------------------------------- remote players (net.cpp)
constexpr int kMaxRemote = 8;

struct RemotePlayer {
    bool active = false;
    uint16_t id = 0;
    char name[25] = {};
    int32_t zone = -1;
    float x = 0, y = 0, z = 0, yaw = 0, speed = 0;
    uint8_t form = 0, flags = 0;
    uint16_t fashion = 0;   // their outfit and skin tone, from PLAYER_META
    uint8_t color = 0, gender = 0;
    bool hasLook = false;
    bool hasPos = false;
    uint64_t lastUpdateTick = 0;
};

// Copies the current remote player table (for drawing them later).
int GetRemotePlayers(RemotePlayer* out, int max);

// Shows/moves/removes friends on your map as their own trainer (ghosts.cpp),
// or as a plain marker if their model can't be loaded.
// Main thread only.
void UpdateGhosts(int32_t myZone, float deltaTime);
void ClearGhosts();

// Screen spots for the overlay: a marker over your own head, a name over
// each friend's, and an arrow at the screen's edge for friends on your map
// who are off screen. Worked out on the main thread (UpdateNameplates, after
// UpdateGhosts) and drawn by the overlay (GetNameplates). Positions are 0..1
// across the screen, from the top-left.
struct Nameplate {
    char name[25];
    float x, y;
    bool self;
    bool edge;       // off screen: (x, y) is on the screen's edge, pointing along (dx, dy)
    float dx, dy;    // direction to them from the screen's centre (0..1 units)
    int32_t meters;  // how far they are from you
};
constexpr int kMaxNameplates = kMaxRemote + 1;
void UpdateNameplates(float myX, float myY, float myZ);
int GetNameplates(Nameplate* out, int max);  // empty if not refreshed in the last 0.25 s

// Legendary registry (legend.cpp). LegendTick runs on the main thread; the
// network thread takes catches from the queue and reports them.
void LegendTick();
void ResetLegendReports();
bool IsConnected();

// Legendary events waiting for the network thread.
enum class LegendEvent : uint8_t { FoundInParty, Escaped };
bool PopLegendEvent(uint16_t& species, LegendEvent& kind);

// Battle guard (net.cpp). Asks the server to reserve `species` for you and
// waits up to timeoutMs. Returns true if someone else owns it or is battling it.
// Main thread only (called from the Mega module's wild-battle hook via bridge.cpp).
bool CheckLegendForBattle(uint16_t species, int32_t timeoutMs);
// Set by CheckLegendForBattle when the server reserved a legendary for you, so
// legend.cpp can release it again if you don't end up catching it.
void NoteLegendBattle(uint16_t species);
// True for species on the one-of-each list (no server round trip needed to know).
bool IsTrackedLegend(uint16_t species);

// Team challenges (battle.cpp + net.cpp). Main thread only.
void OnTrainerBattleBegin(void* setupParam, int32_t enemyID0, int32_t enemyID1, int32_t partnerID, int32_t rule);
void BattleTick();
uint16_t LastReportedLobby();  // the lobby whose battle you already reported
// True if you're in a battle lobby the host has started.
bool GetStartedLobby(uint16_t& lobby, uint8_t& kind, uint16_t& target);
// Tells the server how your side of the team challenge went.
void SendBattleReport(uint16_t lobby, bool won, int32_t trainerID);

// Lobbies, duos and chat from inside the game (net.cpp).
struct LobbyView {
    uint16_t id = 0;
    uint16_t target = 0;
    uint8_t state = 0;  // 0 open, 1 battle started
    uint8_t members = 0;
    bool allReady = false;
    bool amHost = false;
};
struct DuoAnswer {
    uint16_t trainer = 0;
    uint16_t lobby = 0;  // 0 = nobody waiting
    char host[25] = {};
};
int OthersInRoom();

// Everyone in your room and the map they're on (from ROOM_ROSTER), one entry
// per name: the game's entry wins over the app's. zone < 0 means only their
// app is connected (the game isn't running or hasn't reached the field).
struct RosterEntry {
    char name[25];
    int32_t zone;
    bool self;
    uint16_t pid;  // their game's player ID (or the app's, if that's all there is)
};
constexpr int kMaxRoster = 8;
int GetRoster(RosterEntry* out, int max);

// Where everyone is, with map names (where.cpp). WhereTick runs on the main
// thread; the overlay reads the list.
struct WhereEntry {
    char name[25];
    char place[48];
    bool self, sameMap, inGame;
};
void WhereTick(int32_t myZone);
int GetWhere(WhereEntry* out, int max);

// Game text (UTF-16) to the plain ASCII the overlay font can draw: accents are
// dropped (é -> e), anything else unknown becomes '?'.
void Utf16ToAscii(const void* chars, int32_t len, char* out, size_t cap);
void StringToAscii(void* systemString, char* out, size_t cap);

// Room news (news.cpp): badges, the Hall of Fame, and shiny or legendary
// catches/hatches go to the room chat as "[NEWS] ..." lines. Main thread.
void NewsTick();

// Watching battles (watch.cpp). The battler's game sends a frame per battle
// phase; watchers press B to show a live battle card.
struct WatchMon {
    char name[13];
    uint8_t level;
    uint16_t hp, maxHp;
    bool shiny, fainted;
};
struct WatchView {
    char battler[25];
    char foe[25];
    uint16_t turn;
    bool over;
    uint8_t result;  // BtlResult when over: 0 lose, 1 win, 3 ran, 5 caught
    WatchMon mine[2], theirs[2];
    uint8_t mineCount, theirCount;
    uint8_t mineAlive, mineTotal, foeAlive, foeTotal;
    char log[8][64];
    int logCount;
};
void WatchPhase(void* generator, void* ins, bool turnStart);  // battle thread, from sync.cpp's hooks
void WatchFieldTick();                                          // main thread, field hook
void WatchReceive(uint16_t pid, const char* battlerName, const uint8_t* data, size_t len);  // net thread
const char* WatchCycle();  // B: next battle or stop; returns a line for chat
bool GetWatchView(WatchView& out);
void SendWatchFrame(const uint8_t* data, size_t len);
void PlayerName(uint16_t pid, char* out, size_t cap);  // from the room roster, or "A player"
bool SyncActive();  // a live duo battle is being synced (sync.cpp)

// Party copies (team.cpp): the game's own Pokémon bytes.
size_t SerializeParty(void* pokeParty, uint8_t* out, size_t cap);
int FillParty(void* pokeParty, const uint8_t* data, size_t len);

// Full battle watching (spectate.cpp): your game replays a friend's battle
// live, the way battle videos play, from their seed, parties and record.
bool IsSpectating();       // a replayed battle is being set up or shown
bool SpectateRequest();    // B: start watching the newest battle you can; false if none
void SpectateTick();       // main thread, field hook: launches the battle when the data is in
void SpectateReceive(uint16_t pid, uint8_t kind, const uint8_t* body, size_t len);  // net thread
void SpectateBattleOver(uint16_t pid);  // net thread
void InstallSpectateHooks();
void SendWatchJoin(uint16_t battlerPid);
uint16_t NewestLiveBattler(char* name, size_t cap);  // 0 if none
uint16_t MyPlayerId();
uint64_t BattleSeed();  // from BATTLE_START for your lobby
void SendBattleAction(uint16_t lobby, uint16_t turn, const uint8_t* data, size_t len);
// Copies the server's BATTLE_TURN for this turn number, if it has arrived (0 if not).
size_t GetBattleTurn(uint16_t turn, uint8_t* out, size_t cap);

// Live 2v2 (sync.cpp): both games play the identical battle.
void SyncBegin(void* setupParam, bool amHost);  // right after a duo battle is set up
void SyncEnd();
void InstallSyncHooks();  // battle phase + random seed hooks (sync.cpp)
LobbyView GetLobby();
uint32_t GetDuoAnswer(DuoAnswer& out);  // returns a counter that goes up with each answer
uint32_t GetBattleErrorSeq();
void SendDuoQuery(uint16_t trainer);
void SendBattleCreate(uint8_t kind, uint16_t target, uint8_t maxPlayers);
void SendBattleJoin(uint16_t lobby);
void SendBattleReady(uint16_t lobby, bool ready);
void SendBattleStart(uint16_t lobby);
void SendBattleLeave(uint16_t lobby);
void SendChat(const char* text);

// In-game chat log (chat.cpp). Safe from any thread once ChatInit has run.
void ChatInit();  // main thread, at startup
uint64_t NowMs();  // milliseconds since boot
void ChatPush(const char* name, const char* text);
struct ChatLine {
    char text[232];
    uint64_t tick;  // when it arrived (NowMs)
};
int ChatSnapshot(ChatLine* out, int max);  // newest last

// In-game overlay (overlay.cpp): draws chat + prompts, reads keyboard/controller.
void InstallOverlayHooks();
// Solo / Duo prompt shown by the overlay, answered by the player (duo.cpp).
struct PromptView {
    int kind = 0;  // 0 none, 1 choose between two options, 2 waiting (B cancels)
    char title[128] = {};
    char detail[160] = {};
    char option[2][24] = {};
};
PromptView GetPrompt();
void AnswerPrompt(int choice);  // 0 / 1 for options; -2 for "cancel" while waiting
void InstallDuoHooks();  // the script hook that asks Solo / Duo before trainer battles

// Tag battles with a teammate's real team (team.cpp + net.cpp).
void TeamTick();  // shares your party once your challenge starts
// Before the game sets up a trainer battle: turns it into a 2-vs-2 tag battle
// if a teammate's team is here. Returns true if it changed anything.
bool TagBattleOverride(int32_t enemyID0, int32_t* rule, int32_t* enemyID1, int32_t* partnerID);
// Right after setup: puts the teammate's Pokémon into the partner slot.
bool TagBattleAfterSetup(void* setupParam);
void SendPartyShare(uint16_t lobby, const uint8_t* data, size_t len);
bool HasTeammateParty(uint16_t lobby);
size_t CopyTeammateParty(uint8_t* out, size_t cap, uint16_t& fromPlayer);

// Starts the network threads once (safe to call more than once).
void StartNetwork();

// Co-op log (log.cpp): every line goes to Ryujinx's own log as "[coop] ...",
// which the app shows under PLAY. There's no file: the game can't write any.
void Log(const char* fmt, ...);
void Trace(const char* fmt, ...);  // Ryujinx log only, no SD card (safe anywhere)
void FlushLog();                   // network thread: write the log file
void WriteStatusFile(const char* text);

}  // namespace coop
