// Connection to the co-op server: one thread sends (HELLO, 20 Hz position,
// pings, map changes), one thread receives (snapshots, player info, chat).

#include <cstdio>
#include <cstring>

#include "nn/result.h"
#include "exlaunch.hpp"
#include "nn/os.h"
#include "nn/socket.h"

#include "coop.hpp"
#include "protocol.hpp"

namespace coop {

namespace {
using namespace proto;

constexpr int kAfInet = 2, kSockStream = 1, kIpProtoTcp = 6, kTcpNoDelay = 1;
constexpr s64 kMs = 1000000;  // nanoseconds per millisecond
constexpr uint64_t kTicksPerSec = 19200000;  // Switch system tick rate
constexpr int32_t kAppZone = 100;            // the co-op app joins on this map (launcher/player.go)

Settings gSettings;
volatile int gFd = -1;
volatile bool gConnected = false;
uint16_t gMyId = 0;
uint16_t gSeq = 0;
char gLastError[96] = "starting";

nn::os::MutexType gSendMutex, gRemoteMutex;
RemotePlayer gRemote[kMaxRemote];

// Legendary owners in this room (for the status file).
struct LegendOwner {
    uint16_t species = 0;
    uint8_t state = 0;  // 0 free, 1 being battled, 2 owned
    char owner[25] = {};
};
LegendOwner gLegends[40];

// Your battle lobby, if any (from BATTLE_LOBBY / BATTLE_START / BATTLE_END).
volatile uint16_t gLobbyId = 0;
volatile uint8_t gLobbyKind = 0, gLobbyState = 0;
volatile uint16_t gLobbyTarget = 0;
volatile uint16_t gLobbyHost = 0;
volatile uint8_t gLobbyMembers = 0;
volatile bool gLobbyAllReady = false;

// Battle sync: the seed from BATTLE_START and the latest BATTLE_TURN (guarded by gRemoteMutex).
volatile uint64_t gBattleSeed = 0;
uint8_t gTurnBuf[1024];
size_t gTurnLen = 0;
volatile uint16_t gTurnNo = 0;
volatile uint32_t gTurnSeq = 0;

// Other players in the room (distinct names other than yours), from ROOM_ROSTER.
volatile int gRoomOthers = 0;
RosterEntry gRoster[kMaxRoster];  // guarded by gRemoteMutex
int gRosterCount = 0;

// Reconnecting: when we last heard from the server (any packet; it answers
// our ping every 2 s), whether we've ever joined, and when the current outage
// began (0 = connected).
volatile uint64_t gLastRecvTick = 0;
bool gEverJoined = false;
uint64_t gOutageStart = 0;
bool gToldStillTrying = false;
volatile bool gRefused = false;  // the server said no (password, full...): retry slowly

// Latest DUO_INFO answer, and the latest battle error.
volatile uint32_t gDuoSeq = 0;
DuoAnswer gDuo;
volatile uint32_t gBattleErrSeq = 0;
volatile uint8_t gBattleErrCode = 0;

// The first teammate's shared team for your lobby (guarded by gRemoteMutex).
uint8_t gTeam[3072];
size_t gTeamLen = 0;
uint16_t gTeamLobby = 0, gTeamFrom = 0;
int gBadges = 0;  // gyms/E4/Champion recorded by the server for you

// Latest LEGEND_RESERVE_ACK per species, so the battle guard can wait for it.
constexpr int kMaxSpecies = 1024;
volatile uint8_t gAckStatus[kMaxSpecies];
volatile uint32_t gAckSeq[kMaxSpecies];
// Reserves sent because the species turned up in your party: confirm as caught.
volatile bool gFoundPending[kMaxSpecies];

void setLegend(uint16_t species, uint8_t state, const char* owner) {
    LegendOwner* slot = nullptr;
    for (auto& l : gLegends) {
        if (l.species == species) slot = &l;  // existing entry wins
    }
    for (auto& l : gLegends) {
        if (slot == nullptr && l.species == 0) slot = &l;  // else first free one
    }
    if (slot == nullptr) return;
    slot->species = species;
    slot->state = state;
    strncpy(slot->owner, owner, sizeof(slot->owner) - 1);
}

nn::os::ThreadType gSendThread, gRecvThread;
alignas(0x1000) uint8_t gSendStack[0x8000];
alignas(0x1000) uint8_t gRecvStack[0x8000];
bool gStarted = false;

void setError(const char* fmt, const char* arg = "") {
    snprintf(gLastError, sizeof(gLastError), fmt, arg);
}

bool sendAll(int fd, const uint8_t* p, size_t n) {
    while (n > 0) {
        s32 r = nn::socket::Send(fd, p, n, 0);
        if (r <= 0) return false;
        p += r;
        n -= static_cast<size_t>(r);
    }
    return true;
}

bool recvAll(int fd, uint8_t* p, size_t n) {
    while (n > 0) {
        s32 r = nn::socket::Recv(fd, p, n, 0);
        if (r <= 0) return false;
        p += r;
        n -= static_cast<size_t>(r);
    }
    return true;
}

bool sendPacket(Writer& w, uint8_t type) {
    nn::os::LockMutex(&gSendMutex);
    bool ok = false;
    int fd = gFd;
    if (fd >= 0) {
        size_t len = w.finish(type, ++gSeq);
        ok = sendAll(fd, w.buf, len);
    }
    nn::os::UnlockMutex(&gSendMutex);
    return ok;
}

void disconnect(const char* why) {
    nn::os::LockMutex(&gSendMutex);
    if (gFd >= 0) {
        nn::socket::Close(gFd);
        gFd = -1;
    }
    bool was = gConnected;
    gConnected = false;
    nn::os::UnlockMutex(&gSendMutex);

    nn::os::LockMutex(&gRemoteMutex);
    for (auto& r : gRemote) r = RemotePlayer{};
    for (auto& l : gLegends) l = LegendOwner{};
    gRosterCount = 0;
    nn::os::UnlockMutex(&gRemoteMutex);
    gLobbyId = 0;
    gLobbyState = 0;
    gLobbyMembers = 0;
    gRoomOthers = 0;
    nn::os::LockMutex(&gRemoteMutex);
    gTeamLen = 0;
    nn::os::UnlockMutex(&gRemoteMutex);
    ResetLegendReports();
    if (was) {
        Log("Disconnected: %s", why);
        char note[160];
        snprintf(note, sizeof(note), "Lost connection to the co-op server (%s). Reconnecting...", why);
        ChatPush("", note);
        gOutageStart = svcGetSystemTick();
        gToldStillTrying = false;
    }
    setError("%s", why);
}

RemotePlayer* findRemote(uint16_t id, bool create) {
    RemotePlayer* free = nullptr;
    for (auto& r : gRemote) {
        if (r.active && r.id == id) return &r;
        if (!r.active && free == nullptr) free = &r;
    }
    if (create && free != nullptr) {
        *free = RemotePlayer{};
        free->active = true;
        free->id = id;
        return free;
    }
    return nullptr;
}

// ---------------------------------------------------------------- connect + HELLO

bool connectAndHello(const LocalState& st) {
    int fd = nn::socket::Socket(kAfInet, kSockStream, 0);
    if (fd < 0) {
        setError("couldn't create a socket");
        return false;
    }
    int one = 1;
    nn::socket::SetSockOpt(fd, kIpProtoTcp, kTcpNoDelay, &one, sizeof(one));

    in_addr addr{};
    if (nn::socket::InetAton(gSettings.host, &addr) == 0) {
        nn::socket::Close(fd);
        setError("address '%s' must be an IP like 100.67.109.85", gSettings.host);
        return false;
    }
    sockaddr sa{};
    sa.family = kAfInet;
    sa.port = nn::socket::InetHtons(gSettings.port);
    sa.address = addr;
    if (nn::socket::Connect(fd, &sa, sizeof(sa)) != 0) {
        nn::socket::Close(fd);
        setError("can't reach %s (is the host's server running?)", gSettings.host);
        return false;
    }

    // HELLO_REQ: room[16] name[24] fashion u16 color u8 gender u8 species u16 form u8 shiny u8 zone i32 password[16]
    Writer w;
    w.str(gSettings.room, 16);
    w.str(gSettings.name, 24);
    w.put<uint16_t>(st.fashion);
    w.put<uint8_t>(st.color);
    w.put<uint8_t>(st.gender);
    w.put<uint16_t>(0);
    w.put<uint8_t>(0);
    w.put<uint8_t>(0);
    w.put<int32_t>(st.zone);
    w.str(gSettings.password, 16);
    size_t len = w.finish(HelloReq, 1);
    if (!sendAll(fd, w.buf, len)) {
        nn::socket::Close(fd);
        setError("connection dropped during hello");
        return false;
    }

    // Wait for HELLO_ACK (skip anything else).
    uint8_t hdr[kHeaderSize];
    static uint8_t payload[kMaxPayload];
    for (int tries = 0; tries < 8; tries++) {
        if (!recvAll(fd, hdr, sizeof(hdr))) break;
        uint16_t magic, plen;
        memcpy(&magic, hdr, 2);
        memcpy(&plen, hdr + 4, 2);
        if (magic != kMagic || plen > kMaxPayload || !recvAll(fd, payload, plen)) break;
        if (hdr[3] != HelloAck) continue;
        Reader r(payload, plen);
        uint16_t id = r.get<uint16_t>();
        r.get<uint8_t>();  // tick rate
        uint8_t status = r.get<uint8_t>();
        if (status != StatusOK) {
            static const char* why[] = {"ok", "room is full", "wrong password", "server is a different version", "server is full", "bad room code"};
            setError("server refused: %s", status < 6 ? why[status] : "unknown reason");
            Log("Join refused: %s", gLastError);
            gRefused = true;
            nn::socket::Close(fd);
            return false;
        }
        nn::os::LockMutex(&gSendMutex);
        gFd = fd;
        gMyId = id;
        gSeq = 1;
        gConnected = true;
        nn::os::UnlockMutex(&gSendMutex);
        Log("Joined room %s on %s:%d as #%d", gSettings.room, gSettings.host, gSettings.port, id);
        gLastRecvTick = svcGetSystemTick();
        gRefused = false;
        {
            char note[96];
            if (gEverJoined)
                snprintf(note, sizeof(note), "Reconnected to room %s.", gSettings.room);
            else
                snprintf(note, sizeof(note), "Joined room %s. Press T or Enter to chat, Tab to see where everyone is.", gSettings.room);
            ChatPush("", note);
        }
        gEverJoined = true;
        gOutageStart = 0;
        setError("%s", "");
        return true;
    }
    nn::socket::Close(fd);
    setError("no answer from the server");
    return false;
}

// ---------------------------------------------------------------- receive thread

void handlePacket(uint8_t type, const uint8_t* p, size_t n) {
    Reader r(p, n);
    switch (type) {
        case WorldSnapshot: {
            r.get<uint32_t>();  // server time
            int32_t zone = r.get<int32_t>();
            uint8_t count = r.get<uint8_t>();
            nn::os::LockMutex(&gRemoteMutex);
            for (int i = 0; i < count && r.ok; i++) {
                uint16_t id = r.get<uint16_t>();
                StateBody b = r.get<StateBody>();
                if (!r.ok) break;
                if (RemotePlayer* rp = findRemote(id, true)) {
                    rp->zone = b.zone ? b.zone : zone;
                    rp->x = b.x, rp->y = b.y, rp->z = b.z, rp->yaw = b.yaw, rp->speed = b.speed;
                    rp->form = b.form, rp->flags = b.flags;
                    rp->hasPos = true;
                    rp->lastUpdateTick = svcGetSystemTick();
                }
            }
            nn::os::UnlockMutex(&gRemoteMutex);
            break;
        }
        case PlayerMeta: {
            uint16_t id = r.get<uint16_t>();
            int32_t zone = r.get<int32_t>();
            char name[25];
            r.str(name, 24, sizeof(name));
            if (!r.ok) break;
            // Appearance after the name: fashion u16, color u8, gender u8.
            uint16_t fashion = r.get<uint16_t>();
            uint8_t color = r.get<uint8_t>();
            uint8_t gender = r.get<uint8_t>();
            bool hasLook = r.ok;
            nn::os::LockMutex(&gRemoteMutex);
            if (RemotePlayer* rp = findRemote(id, true)) {
                bool isNew = rp->name[0] == 0;
                strncpy(rp->name, name, sizeof(rp->name) - 1);
                rp->zone = zone;
                if (hasLook) rp->fashion = fashion, rp->color = color, rp->gender = gender, rp->hasLook = true;
                if (isNew) Log("%s is on your map (#%d, map %d)", name, id, zone);
            }
            nn::os::UnlockMutex(&gRemoteMutex);
            break;
        }
        case PlayerLeave: {
            uint16_t id = r.get<uint16_t>();
            uint8_t reason = r.get<uint8_t>();
            nn::os::LockMutex(&gRemoteMutex);
            if (RemotePlayer* rp = findRemote(id, false)) {
                Log("%s %s", rp->name, reason == 0 ? "went to another map" : "left");
                *rp = RemotePlayer{};
            }
            nn::os::UnlockMutex(&gRemoteMutex);
            break;
        }
        case Chat: {
            uint16_t id = r.get<uint16_t>();
            char name[25];
            r.str(name, 24, sizeof(name));
            if (!r.ok) break;
            char text[201];
            size_t tl = n - r.off < 200 ? n - r.off : 200;
            memcpy(text, p + r.off, tl);
            text[tl] = 0;
            Log("[chat] %s: %s", id == 0 ? "server" : name, text);
            if (!strncmp(text, "[WATCH] ", 8)) {
                // "* Aaroh is battling Roark: press B to watch" (not shown to the battler)
                if (id != gMyId) {
                    char line[220];
                    snprintf(line, sizeof(line), "[NEWS] %s: press B to watch", text + 8);
                    ChatPush(name, line);
                }
                break;
            }
            ChatPush(id == 0 ? "server" : name, text);
            break;
        }
        case WatchFrame: {
            uint16_t id = r.get<uint16_t>();
            if (!r.ok || n <= r.off) break;
            char name[25];
            PlayerName(id, name, sizeof(name));
            WatchReceive(id, name, p + r.off, n - r.off);
            break;
        }
        case RoomRoster: {
            uint8_t count = r.get<uint8_t>();
            int others = 0;
            char seen[8][25] = {};
            RosterEntry roster[kMaxRoster];
            uint16_t rosterPid[kMaxRoster];
            uint8_t rosterCount[kMaxRoster];
            int rc = 0;
            for (uint8_t i = 0; i < count && r.ok; i++) {
                uint16_t pid = r.get<uint16_t>();
                int32_t zone = r.get<int32_t>();
                char name[25];
                r.str(name, 24, sizeof(name));
                if (!r.ok) break;
                // Each player can be in twice: their co-op app (which joins
                // on map 100, kAppZone) and their game. The game connects
                // after the app, so the highest player ID per name is the
                // game; a name with only an entry on map 100 is app-only.
                int k = 0;
                while (k < rc && strcmp(roster[k].name, name) != 0) k++;
                if (k == rc && rc < kMaxRoster) {
                    strncpy(roster[k].name, name, sizeof(roster[k].name) - 1);
                    roster[k].name[sizeof(roster[k].name) - 1] = 0;
                    roster[k].zone = -1;
                    roster[k].self = !strcmp(name, gSettings.name);
                    rosterPid[k] = 0;
                    rosterCount[k] = 0;
                    rc++;
                }
                if (k < rc) {
                    rosterCount[k]++;
                    if (pid == gMyId || (pid > rosterPid[k] && rosterPid[k] != gMyId)) {
                        rosterPid[k] = pid;
                        roster[k].zone = zone;
                        roster[k].pid = pid;
                    }
                }
                if (!strcmp(name, gSettings.name)) continue;  // you (game or app)
                bool dup = false;
                for (int j = 0; j < others; j++) dup |= !strcmp(seen[j], name);
                if (!dup && others < 8) strcpy(seen[others++], name);
            }
            for (int k = 0; k < rc; k++) {
                if (rosterCount[k] == 1 && roster[k].zone == kAppZone && rosterPid[k] != gMyId) roster[k].zone = -1;
            }
            if (r.ok) {
                gRoomOthers = others;
                nn::os::LockMutex(&gRemoteMutex);
                memcpy(gRoster, roster, sizeof(RosterEntry) * rc);
                gRosterCount = rc;
                nn::os::UnlockMutex(&gRemoteMutex);
            }
            break;
        }
        case DuoInfo: {
            DuoAnswer a;
            a.trainer = r.get<uint16_t>();
            a.lobby = r.get<uint16_t>();
            r.get<uint16_t>();  // host id
            r.str(a.host, 24, sizeof(a.host));
            if (!r.ok) break;
            gDuo = a;
            gDuoSeq = gDuoSeq + 1;
            break;
        }
        case BattleError: {
            uint16_t id = r.get<uint16_t>();
            uint8_t code = r.get<uint8_t>();
            if (!r.ok) break;
            gBattleErrCode = code;
            gBattleErrSeq = gBattleErrSeq + 1;
            Log("Battle lobby %d error %d", id, code);
            break;
        }
        case LegendReserveAck: {
            uint16_t species = r.get<uint16_t>();
            uint8_t status = r.get<uint8_t>();
            char holder[25];
            r.str(holder, 24, sizeof(holder));
            if (!r.ok) break;
            bool found = species < kMaxSpecies && gFoundPending[species];
            if (species < kMaxSpecies) {
                gFoundPending[species] = false;
                gAckStatus[species] = status;
                __atomic_add_fetch(&gAckSeq[species], 1, __ATOMIC_SEQ_CST);
            }
            if (status == 0 && found) {  // it's in your party and nobody else has it: confirm the catch
                Writer w;
                w.put<uint16_t>(species);
                w.put<uint8_t>(0);  // caught
                sendPacket(w, LegendResult);
                Log("Legendary #%d is now yours in room %s", species, gSettings.room);
            } else if (status == 0) {
                Log("Legendary #%d reserved for your battle", species);
            } else if (status == 1) {
                Log("%s already owns legendary #%d in this room: yours won't count", holder, species);
            } else if (status == 2) {
                Log("%s is battling legendary #%d right now", holder, species);
            }
            break;
        }
        case LegendUpdate: {
            uint16_t species = r.get<uint16_t>();
            uint8_t state = r.get<uint8_t>();
            char owner[25];
            r.str(owner, 24, sizeof(owner));
            if (!r.ok) break;
            nn::os::LockMutex(&gRemoteMutex);
            setLegend(species, state, owner);
            nn::os::UnlockMutex(&gRemoteMutex);
            break;
        }
        case BattleLobby: {
            uint16_t id = r.get<uint16_t>();
            uint8_t kind = r.get<uint8_t>();
            uint16_t target = r.get<uint16_t>();
            uint16_t host = r.get<uint16_t>();
            uint8_t state = r.get<uint8_t>();
            r.get<uint8_t>();  // max players
            uint8_t count = r.get<uint8_t>();
            if (!r.ok) break;
            bool allReady = count > 0;
            for (uint8_t i = 0; i < count; i++) {
                r.get<uint16_t>();  // player
                uint8_t ready = r.get<uint8_t>();
                r.get<uint8_t>();  // completed
                r.get<uint8_t>();  // report
                if (!ready) allReady = false;
            }
            bool started = state == 1 && (gLobbyId != id || gLobbyState != 1);
            gLobbyMembers = count, gLobbyAllReady = allReady, gLobbyHost = host;
            gLobbyId = id, gLobbyKind = kind, gLobbyTarget = target, gLobbyState = state;
            if (started) Log("Your team challenge started (lobby %d): your next trainer battle counts", id);
            break;
        }
        case BattleStart: {
            uint16_t id = r.get<uint16_t>();
            uint32_t lo = r.get<uint32_t>(), hi = r.get<uint32_t>();
            if (r.ok && id == gLobbyId) gBattleSeed = static_cast<uint64_t>(hi) << 32 | lo;
            if (r.ok && id == gLobbyId && gLobbyState != 1) {
                gLobbyState = 1;
                Log("Your team challenge started (lobby %d): your next trainer battle counts", id);
            }
            break;
        }
        case BattleEnd: {
            uint16_t id = r.get<uint16_t>();
            uint8_t outcome = r.get<uint8_t>();
            if (!r.ok) break;
            if (id == gLobbyId) {
                gLobbyId = 0;
                gLobbyState = 0;
            }
            nn::os::LockMutex(&gRemoteMutex);
            if (gTeamLobby == id) gTeamLen = 0;
            nn::os::UnlockMutex(&gRemoteMutex);
            Log(outcome == 0 ? "Team challenge WON! Badges recorded for the team" : "Team challenge lost. Try again!");
            ChatPush("", outcome == 0 ? "Duo battle: your team WON!" : "Duo battle: your team lost. Try again!");
            break;
        }
        case PartyData: {
            uint16_t lobby = r.get<uint16_t>();
            uint16_t from = r.get<uint16_t>();
            if (!r.ok || r.off >= r.n) break;
            size_t len = r.n - r.off;
            if (len > sizeof(gTeam)) break;
            nn::os::LockMutex(&gRemoteMutex);
            // Keep the first teammate's team (multi battles have room for one partner).
            bool take = gTeamLen == 0 || gTeamLobby != lobby || gTeamFrom == from;
            if (take) {
                memcpy(gTeam, r.p + r.off, len);
                gTeamLen = len, gTeamLobby = lobby, gTeamFrom = from;
            }
            nn::os::UnlockMutex(&gRemoteMutex);
            if (take) Log("Got player #%d's team (%d Pokémon) for tag battles", from, r.p[r.off]);
            break;
        }
        case BattleTurn: {
            uint16_t id = r.get<uint16_t>();
            uint16_t turn = r.get<uint16_t>();
            if (!r.ok || id != gLobbyId || n > sizeof(gTurnBuf)) break;
            nn::os::LockMutex(&gRemoteMutex);
            memcpy(gTurnBuf, p, n);
            gTurnLen = n;
            gTurnNo = turn;
            gTurnSeq = gTurnSeq + 1;
            nn::os::UnlockMutex(&gRemoteMutex);
            break;
        }
        case Progress: {
            uint8_t count = r.get<uint8_t>();
            if (r.ok) gBadges = count;
            break;
        }
        default:
            break;  // PONG, roster, lobbies: handled by the app for now
    }
}

// Receives without ever blocking. Ryujinx can't run a blocking receive and a
// send on the same socket at once: while this thread sat in a blocking Recv,
// the send thread's packets stalled, the server heard nothing for 5 seconds
// and dropped us ("Lost connection... reconnecting" every few seconds). So we
// ask for whatever has arrived (MSG_DONTWAIT), take out complete packets, and
// nap briefly when there's nothing.
constexpr int kMsgDontWait = 0x80;  // BSD value; Ryujinx maps it to a non-blocking receive

void recvThreadMain(void*) {
    static uint8_t buf[kHeaderSize + kMaxPayload + 4096];
    size_t have = 0;
    int bufFd = -1;
    for (;;) {
        int fd = gFd;
        if (!gConnected || fd < 0) {
            have = 0;
            svcSleepThread(50 * kMs);
            continue;
        }
        if (fd != bufFd) {  // new connection: forget leftovers from the old one
            bufFd = fd;
            have = 0;
        }
        s32 r = nn::socket::Recv(fd, buf + have, sizeof(buf) - have, kMsgDontWait);
        if (r == 0) {
            if (gFd == fd) disconnect("the server closed the connection");
            continue;
        }
        if (r < 0) {  // nothing waiting (or an error the send side will notice)
            svcSleepThread(5 * kMs);
            continue;
        }
        have += static_cast<size_t>(r);
        gLastRecvTick = svcGetSystemTick();

        size_t off = 0;
        bool bad = false;
        while (have - off >= kHeaderSize) {
            const uint8_t* hdr = buf + off;
            uint16_t magic, plen;
            memcpy(&magic, hdr, 2);
            memcpy(&plen, hdr + 4, 2);
            if (magic != kMagic || plen > kMaxPayload) {
                bad = true;
                break;
            }
            if (have - off < kHeaderSize + plen) break;  // rest of this packet hasn't arrived yet
            handlePacket(hdr[3], hdr + kHeaderSize, plen);
            off += kHeaderSize + plen;
        }
        if (bad) {
            have = 0;
            if (gFd == fd) disconnect("bad data from server");
            continue;
        }
        if (off > 0) {
            memmove(buf, buf + off, have - off);
            have -= off;
        }
    }
}

// ---------------------------------------------------------------- send thread

void writeStatus(const LocalState& st, bool fresh) {
    static char buf[1536];
    int n = snprintf(buf, sizeof(buf),
                     "state: %s\nserver: %s:%d\nroom: %s\nyou: #%d %s\nmap: %d  pos (%.1f, %.1f, %.1f)  %s\nnote: %s\nplayers:\n",
                     gConnected ? "connected" : "not connected", gSettings.host, gSettings.port, gSettings.room, gMyId,
                     gSettings.name, st.zone, st.x, st.y, st.z, fresh ? "in field" : "not in field (menu/battle/loading)",
                     gLastError[0] ? gLastError : "-");
    nn::os::LockMutex(&gRemoteMutex);
    for (auto& r : gRemote) {
        if (!r.active || n <= 0 || n >= static_cast<int>(sizeof(buf)) - 96) continue;
        n += snprintf(buf + n, sizeof(buf) - n, "  #%d %s  map %d  (%.1f, %.1f)\n", r.id, r.name[0] ? r.name : "?", r.zone,
                      r.x, r.z);
    }
    if (n > 0 && n < static_cast<int>(sizeof(buf)) - 64) {
        if (gLobbyId != 0)
            n += snprintf(buf + n, sizeof(buf) - n, "team challenge: lobby %d %s\n", gLobbyId,
                          gLobbyState == 1 ? "started: your next trainer battle counts" : "waiting in lobby");
        n += snprintf(buf + n, sizeof(buf) - n, "badges/wins recorded: %d\nlegendaries:\n", gBadges);
    }
    for (auto& l : gLegends) {
        if (l.species == 0 || l.state == 0 || n <= 0 || n >= static_cast<int>(sizeof(buf)) - 64) continue;
        n += snprintf(buf + n, sizeof(buf) - n, "  #%d %s %s\n", l.species, l.state == 2 ? "owned by" : "being battled by", l.owner);
    }
    nn::os::UnlockMutex(&gRemoteMutex);
    WriteStatusFile(buf);
}

void sendThreadMain(void*) {
    Log("Co-op client started");
    bool told = false;
    while (!LoadSettings(gSettings)) {
        FlushLog();
        if (!told) {
            told = true;
            ChatPush("", "No co-op settings found: start the game with PLAY in the co-op app.");
        }
        setError("%s", "waiting for rom:/coop/pokemon-coop.ini (start the game with PLAY in the app)");
        svcSleepThread(5000 * kMs);
    }
    Log("Settings: server %s:%d room %s name %s", gSettings.host, gSettings.port, gSettings.room, gSettings.name);

    bool hooked = false;
    uint32_t lastFrame = 0;
    int staleTicks = 0, tick = 0, backoff = 0;
    int32_t lastZone = -1;

    for (;; tick++) {
        svcSleepThread(50 * kMs);  // 20 Hz
        if (tick % 10 == 0) FlushLog();
        if (!hooked && tick % 10 == 0) hooked = TryInstallFieldHook();

        LocalState st = GetLocalState();
        bool fresh = st.frame != lastFrame;
        staleTicks = fresh ? 0 : staleTicks + 1;
        lastFrame = st.frame;
        bool inField = st.inField && staleTicks < 20;  // no new frame for 1 s = menu/battle/loading

        if (tick % 40 == 0) writeStatus(st, inField);

        if (!gConnected) {
            if (backoff > 0) {
                backoff--;
                continue;
            }
            // The first time, join once you're actually walking around. After
            // a drop, rejoin right away (also mid-menu or mid-battle) using
            // where you last were.
            if (!inField && !(gEverJoined && st.frame != 0)) continue;
            if (!connectAndHello(st)) {
                Log("Connect failed: %s", gLastError);
                // Retry quickly after a drop (1 s, then every 5 s); slowly if
                // the server refused us (wrong password, room full...).
                bool justDropped = gOutageStart != 0 && svcGetSystemTick() - gOutageStart < 3 * kTicksPerSec;
                backoff = gRefused ? 600 : (justDropped ? 20 : 100);
                if (gEverJoined && !gToldStillTrying && gOutageStart != 0 &&
                    svcGetSystemTick() - gOutageStart > 30 * kTicksPerSec) {
                    gToldStillTrying = true;
                    char note[160];
                    snprintf(note, sizeof(note), "Still can't reach the co-op server (%s). Still trying...", gLastError);
                    ChatPush("", note);
                }
                continue;
            }
            lastZone = st.zone;
        } else if (svcGetSystemTick() - gLastRecvTick > 8 * kTicksPerSec) {
            // Nothing from the server for 8 s although it answers our ping
            // every 2 s: the link is dead even if the socket hasn't noticed
            // (Wi-Fi drop, Tailscale reconnect, sleeping host).
            disconnect("the server stopped answering");
            backoff = 20;
            continue;
        }

        if (inField) {
            if (st.zone != lastZone) {
                Writer w;
                w.put<int32_t>(lastZone);
                w.put<int32_t>(st.zone);
                w.put<float>(st.x);
                w.put<float>(st.y);
                w.put<float>(st.z);
                w.put<float>(st.yaw);
                if (!sendPacket(w, ZoneChange)) {
                    disconnect("send failed");
                    continue;
                }
                Log("Map %d -> %d", lastZone, st.zone);
                lastZone = st.zone;
            }
            Writer w;
            StateBody b{st.zone, st.x, st.y, st.z, st.yaw, st.speed, 0, st.form, st.flags};
            w.put(b);
            if (!sendPacket(w, PlayerState)) {
                disconnect("send failed");
                continue;
            }
        }
        uint16_t species;
        LegendEvent kind;
        while (gConnected && PopLegendEvent(species, kind)) {
            Writer w;
            w.put<uint16_t>(species);
            if (kind == LegendEvent::FoundInParty) {
                if (species < kMaxSpecies) gFoundPending[species] = true;
                if (!sendPacket(w, LegendReserve)) break;
            } else {
                w.put<uint8_t>(1);  // escaped: fled, fainted it, or lost
                if (!sendPacket(w, LegendResult)) break;
                Log("Legendary #%d released for others", species);
            }
        }
        if (tick % 40 == 0) {  // keep-alive every 2 s, also while in menus/battles
            Writer w;
            w.put<uint32_t>(static_cast<uint32_t>(tick * 50));
            if (!sendPacket(w, Ping)) disconnect("send failed");
        }
    }
}
}  // namespace

bool IsConnected() { return gConnected; }

bool GetStartedLobby(uint16_t& lobby, uint8_t& kind, uint16_t& target) {
    if (!gConnected || gLobbyId == 0 || gLobbyState != 1) return false;
    lobby = gLobbyId, kind = gLobbyKind, target = gLobbyTarget;
    return true;
}

const Settings& GetSettings() { return gSettings; }

uint16_t MyPlayerId() { return gMyId; }
uint64_t BattleSeed() { return gBattleSeed; }

void SendBattleAction(uint16_t lobby, uint16_t turn, const uint8_t* data, size_t len) {
    Writer w;
    w.put<uint16_t>(lobby);
    w.put<uint16_t>(turn);
    w.bytes(data, len);
    sendPacket(w, BattleAction);
}

size_t GetBattleTurn(uint16_t turn, uint8_t* out, size_t cap) {
    nn::os::LockMutex(&gRemoteMutex);
    size_t n = (gTurnNo == turn && gTurnLen <= cap) ? gTurnLen : 0;
    if (n) memcpy(out, gTurnBuf, n);
    nn::os::UnlockMutex(&gRemoteMutex);
    return n;
}

int OthersInRoom() { return gConnected ? gRoomOthers : 0; }

LobbyView GetLobby() {
    LobbyView v;
    v.id = gLobbyId;
    v.target = gLobbyTarget;
    v.state = gLobbyState;
    v.members = gLobbyMembers;
    v.allReady = gLobbyAllReady;
    v.amHost = gLobbyHost == gMyId;
    return v;
}

uint32_t GetDuoAnswer(DuoAnswer& out) {
    out = gDuo;
    return gDuoSeq;
}

uint32_t GetBattleErrorSeq() { return gBattleErrSeq; }

static void sendU16(uint8_t type, uint16_t v) {
    Writer w;
    w.put<uint16_t>(v);
    sendPacket(w, type);
}

void SendDuoQuery(uint16_t trainer) { sendU16(DuoQuery, trainer); }
void SendBattleJoin(uint16_t lobby) { sendU16(BattleJoin, lobby); }
void SendBattleStart(uint16_t lobby) { sendU16(BattleStart, lobby); }

void SendBattleCreate(uint8_t kind, uint16_t target, uint8_t maxPlayers) {
    Writer w;
    w.put<uint8_t>(kind);
    w.put<uint16_t>(target);
    w.put<uint8_t>(maxPlayers);
    sendPacket(w, BattleCreate);
}

void SendBattleReady(uint16_t lobby, bool ready) {
    Writer w;
    w.put<uint16_t>(lobby);
    w.put<uint8_t>(ready ? 1 : 0);
    sendPacket(w, BattleReady);
}

void SendBattleLeave(uint16_t lobby) {
    sendU16(BattleLeave, lobby);
    if (gLobbyId == lobby) {
        gLobbyId = 0;
        gLobbyState = 0;
        gLobbyMembers = 0;
    }
}

void SendChat(const char* text) {
    size_t n = strnlen(text, 200);
    if (n == 0) return;
    Writer w;
    w.bytes(text, n);
    if (!sendPacket(w, Chat)) ChatPush("co-op", "Not connected: message not sent");
}

void SendPartyShare(uint16_t lobby, const uint8_t* data, size_t len) {
    Writer w;
    w.put<uint16_t>(lobby);
    if (!w.bytes(data, len)) {
        Log("Your team is too big to share (%d bytes)", static_cast<int>(len));
        return;
    }
    sendPacket(w, PartyShare);
}

bool HasTeammateParty(uint16_t lobby) {
    nn::os::LockMutex(&gRemoteMutex);
    bool has = gTeamLen > 0 && gTeamLobby == lobby;
    nn::os::UnlockMutex(&gRemoteMutex);
    return has;
}

size_t CopyTeammateParty(uint8_t* out, size_t cap, uint16_t& fromPlayer) {
    nn::os::LockMutex(&gRemoteMutex);
    size_t n = gTeamLen <= cap ? gTeamLen : 0;
    if (n) memcpy(out, gTeam, n);
    fromPlayer = gTeamFrom;
    nn::os::UnlockMutex(&gRemoteMutex);
    return n;
}

void SendBattleReport(uint16_t lobby, bool won, int32_t trainerID) {
    Writer w;
    w.put<uint16_t>(lobby);
    w.put<uint8_t>(won ? 0 : 1);  // 0 win, 1 loss
    w.put<int32_t>(trainerID);
    if (sendPacket(w, BattleReport)) Log("Reported your battle: %s", won ? "won" : "lost");
}

bool CheckLegendForBattle(uint16_t species, int32_t timeoutMs) {
    // Ordinary wild Pokemon never wait on the network.
    if (!gConnected || species >= kMaxSpecies || !IsTrackedLegend(species)) return false;
    uint32_t before = gAckSeq[species];
    Writer w;
    w.put<uint16_t>(species);
    if (!sendPacket(w, LegendReserve)) return false;
    // Short wait on the main thread; if the server is slow, don't hold up the game.
    for (int waited = 0; waited < timeoutMs && gAckSeq[species] == before; waited += 10) svcSleepThread(10 * kMs);
    if (gAckSeq[species] == before) {
        Log("No answer about legendary #%d in time; battle allowed", species);
        return false;
    }
    uint8_t status = gAckStatus[species];
    if (status == 0) NoteLegendBattle(species);  // reserved for you: release later if not caught
    bool blocked = status == 1 || status == 2;   // owned by / being battled by someone else
    if (blocked) Log("Legendary #%d belongs to someone else in your room: no Poke Balls this battle", species);
    return blocked;
}

void PlayerName(uint16_t pid, char* out, size_t cap) {
    snprintf(out, cap, "A player");
    nn::os::LockMutex(&gRemoteMutex);
    for (int i = 0; i < gRosterCount; i++) {
        if (gRoster[i].pid == pid) snprintf(out, cap, "%s", gRoster[i].name);
    }
    for (const auto& rp : gRemote) {
        if (rp.id == pid && rp.name[0]) snprintf(out, cap, "%s", rp.name);
    }
    nn::os::UnlockMutex(&gRemoteMutex);
}

void SendWatchJoin(uint16_t battlerPid) {
    Writer w;
    w.put<uint16_t>(battlerPid);
    sendPacket(w, WatchJoin);
}

void SendWatchFrame(const uint8_t* data, size_t len) {
    Writer w;
    if (!w.bytes(data, len)) return;
    sendPacket(w, WatchFrame);
}

int GetRoster(RosterEntry* out, int max) {
    nn::os::LockMutex(&gRemoteMutex);
    int n = gRosterCount < max ? gRosterCount : max;
    memcpy(out, gRoster, sizeof(RosterEntry) * n);
    nn::os::UnlockMutex(&gRemoteMutex);
    return n;
}

int GetRemotePlayers(RemotePlayer* out, int max) {
    int n = 0;
    nn::os::LockMutex(&gRemoteMutex);
    for (auto& r : gRemote) {
        if (r.active && n < max) out[n++] = r;
    }
    nn::os::UnlockMutex(&gRemoteMutex);
    return n;
}

void StartNetwork() {
    if (gStarted) return;
    gStarted = true;
    Trace("[coop] game started networking: starting co-op");
    ChatInit();
    InstallDuoHooks();
    Trace("[coop] solo/duo hook installed");
    InstallSyncHooks();
    Trace("[coop] battle sync hooks installed");
    InstallSpectateHooks();
    Trace("[coop] battle watching hooks installed");
    nn::os::InitializeMutex(&gSendMutex, false, 0);
    nn::os::InitializeMutex(&gRemoteMutex, false, 0);
    // nn::os priorities run 0 (highest) to 31 (lowest); the game's threads use
    // the default, 16. 24 keeps ours below the game so it never stutters.
    // (The kernel's 0-63 scale doesn't apply here: 44 aborted the game.)
    constexpr int kThreadPriority = 24;
    if (nn::Result(nn::os::CreateThread(&gSendThread, sendThreadMain, nullptr, gSendStack, sizeof(gSendStack), kThreadPriority)).isSuccess()) {
        nn::os::SetThreadNamePointer(&gSendThread, "coop-send");
        nn::os::StartThread(&gSendThread);
    } else {
        Trace("[coop] couldn't create the send thread");
    }
    if (nn::Result(nn::os::CreateThread(&gRecvThread, recvThreadMain, nullptr, gRecvStack, sizeof(gRecvStack), kThreadPriority)).isSuccess()) {
        nn::os::SetThreadNamePointer(&gRecvThread, "coop-recv");
        nn::os::StartThread(&gRecvThread);
    } else {
        Trace("[coop] couldn't create the receive thread");
    }
    Trace("[coop] network threads started");
}

}  // namespace coop
