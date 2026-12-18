// In-game chat log: messages from the server (and a few local notes) kept in
// a small ring, read by the overlay to draw on screen.

#include <cstdio>
#include <cstring>

#include "nn/result.h"
#include "exlaunch.hpp"
#include "nn/os.h"

#include "coop.hpp"

namespace coop {

namespace {
constexpr int kLines = 40;
ChatLine gLines[kLines];
int gHead = 0;   // next slot to write
int gCount = 0;
nn::os::MutexType gChatMutex;
volatile bool gInit = false;
}  // namespace

uint64_t NowMs() {
    uint64_t tick;
    __asm__ __volatile__("mrs %0, cntpct_el0" : "=r"(tick));
    return tick / 19200;  // the Switch's system counter runs at 19.2 MHz
}

void ChatInit() {
    if (gInit) return;
    nn::os::InitializeMutex(&gChatMutex, false, 0);
    gInit = true;
}

void ChatPush(const char* name, const char* text) {
    if (!gInit) return;
    nn::os::LockMutex(&gChatMutex);
    ChatLine& l = gLines[gHead];
    if (name && name[0] && text && !strncmp(text, "[NEWS] ", 7))
        snprintf(l.text, sizeof(l.text), "* %s %s", name, text + 7);  // room news: "* Aaroh caught Dialga!"
    else if (name && name[0])
        snprintf(l.text, sizeof(l.text), "<%s> %s", name, text ? text : "");
    else
        snprintf(l.text, sizeof(l.text), "%s", text ? text : "");
    // Only plain ASCII renders in the overlay font; swap anything else for '?'.
    for (char* c = l.text; *c; c++) {
        if (static_cast<unsigned char>(*c) >= 0x80 || static_cast<unsigned char>(*c) < 0x20) *c = '?';
    }
    l.tick = NowMs();
    gHead = (gHead + 1) % kLines;
    if (gCount < kLines) gCount++;
    nn::os::UnlockMutex(&gChatMutex);
}

int ChatSnapshot(ChatLine* out, int max) {
    if (!gInit) return 0;
    nn::os::LockMutex(&gChatMutex);
    int n = gCount < max ? gCount : max;
    for (int i = 0; i < n; i++) {
        int idx = (gHead - n + i + kLines) % kLines;
        out[i] = gLines[idx];
    }
    nn::os::UnlockMutex(&gChatMutex);
    return n;
}

}  // namespace coop
