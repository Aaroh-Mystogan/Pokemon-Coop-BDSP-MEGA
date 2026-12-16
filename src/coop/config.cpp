// Reads sd:/config/pokemon-coop.ini, the same key = value file the app writes:
//   address  = 100.67.109.85:4100
//   room     = AAROH
//   name     = Aaroh
//   password =

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "nn/result.h"
#include "nn/fs.h"
#include "nx/nx.h"  // extern "C" wrapper: the svc calls are plain C symbols

#include "coop.hpp"

namespace coop {

namespace {
void trim(char* s) {
    size_t n = strlen(s);
    while (n && (isspace(static_cast<unsigned char>(s[n - 1])) || s[n - 1] == '"')) s[--n] = 0;
    size_t i = 0;
    while (s[i] && (isspace(static_cast<unsigned char>(s[i])) || s[i] == '"')) i++;
    if (i) memmove(s, s + i, strlen(s + i) + 1);
}

const char* gRoot = nullptr;

// The game has no permission to use the SD card (its main.npdm doesn't grant
// it; mounting fails with 0x320002), so there's nowhere to write files. The
// co-op log goes to Ryujinx's own log instead (Trace), and the settings come
// from the game's read-only files (see LoadSettings). Never ask the file
// system about a mount that doesn't exist: for an unknown mount name it
// aborts the whole game instead of returning an error.
const char* sdRoot() { return gRoot; }

void copyField(char* dst, size_t cap, const char* src) {
    strncpy(dst, src, cap - 1);
    dst[cap - 1] = 0;
}
}  // namespace

// Empty path if the SD card couldn't be mounted; callers skip the file then.
void SdPath(char* out, size_t cap, const char* rel) {
    const char* root = sdRoot();
    if (root == nullptr) {
        out[0] = 0;
        return;
    }
    snprintf(out, cap, "%s/%s", root, rel);
}

bool LoadSettings(Settings& out) {
    out = Settings{};
    nn::fs::FileHandle h{};
    char path[96];
    // The co-op app writes this file into a small Ryujinx mod
    // (mods/contents/0100000011d90000/PokemonCoopSettings/romfs/coop/), which
    // Ryujinx layers onto the game's files at launch. "rom:" is the game's own
    // mount of those files, so it always exists.
    snprintf(path, sizeof(path), "%s", "rom:/coop/pokemon-coop.ini");
    if (nn::Result(nn::fs::OpenFile(&h, path, nn::fs::OpenMode_Read)).isFailure()) {
        Log("No %s yet (press PLAY in the co-op app to create it)", path);
        return false;
    }
    long size = 0;
    nn::fs::GetFileSize(&size, h);
    static char buf[2048];
    if (size <= 0 || size >= static_cast<long>(sizeof(buf))) size = sizeof(buf) - 1;
    nn::fs::ReadFile(h, 0, buf, static_cast<ulong>(size));
    nn::fs::CloseFile(h);
    buf[size] = 0;

    char* next = buf;
    while (next && *next) {
        char* line = next;
        char* nl = strpbrk(line, "\r\n");
        if (nl) {
            *nl = 0;
            next = nl + 1;
        } else {
            next = nullptr;
        }
        if (static_cast<unsigned char>(line[0]) == 0xEF) line += 3;  // UTF-8 BOM
        trim(line);
        if (!line[0] || line[0] == '#' || line[0] == ';' || line[0] == '[') continue;
        char* eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char* key = line;
        char* val = eq + 1;
        trim(key);
        trim(val);
        for (char* k = key; *k; k++) *k = static_cast<char>(tolower(static_cast<unsigned char>(*k)));

        if (!strcmp(key, "address")) {
            char* colon = strrchr(val, ':');
            if (colon) {
                *colon = 0;
                int port = atoi(colon + 1);
                if (port > 0 && port < 65536) out.port = static_cast<uint16_t>(port);
            }
            copyField(out.host, sizeof(out.host), val);
        } else if (!strcmp(key, "room")) {
            copyField(out.room, sizeof(out.room), val);
        } else if (!strcmp(key, "name")) {
            copyField(out.name, sizeof(out.name), val);
        } else if (!strcmp(key, "password")) {
            copyField(out.password, sizeof(out.password), val);
        } else if (!strcmp(key, "tag_battles")) {
            out.tagBattles = !(!strcmp(val, "off") || !strcmp(val, "no") || !strcmp(val, "0") || !strcmp(val, "false"));
        } else if (!strcmp(key, "partner_trainer")) {
            out.partnerTrainer = atoi(val);
        } else if (!strcmp(key, "duo_ask")) {
            // bosses | all | off | comma-separated trainer IDs (only ask for these)
            if (!strcmp(val, "off") || !strcmp(val, "no") || !strcmp(val, "0")) {
                out.duoAsk = 0;
            } else if (!strcmp(val, "bosses") || !val[0]) {
                out.duoAsk = 3;
            } else if (!strcmp(val, "all")) {
                out.duoAsk = 1;
            } else {
                out.duoAsk = 2;
                out.duoTrainerCount = 0;
                for (char* p = val; *p && out.duoTrainerCount < 32;) {
                    int id = atoi(p);
                    if (id > 0) out.duoTrainers[out.duoTrainerCount++] = id;
                    while (*p && *p != ',') p++;
                    if (*p == ',') p++;
                }
            }
        }
    }
    out.loaded = out.host[0] && out.name[0];
    if (!out.loaded) Log("pokemon-coop.ini is missing the address or name");
    return out.loaded;
}

}  // namespace coop
