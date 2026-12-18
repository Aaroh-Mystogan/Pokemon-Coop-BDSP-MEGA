// In-game overlay: room chat, the Solo / Duo choice, a marker over your head
// and friends' names over theirs, drawn on top of the
// game every frame with Dear ImGui (the same NVN renderer Luminescent uses
// for its debug menu, src/common/imgui_backend).
//
//   Chat:   press T or Enter to type (needs Ryujinx's "Enable direct keyboard
//           access" so the game can see your keyboard), Enter sends, Esc
//           closes, Backspace deletes. New messages show for 12 seconds at
//           the bottom left; all recent ones show while typing.
//   Tab:    show/hide "Where is everyone" (also shown while chat is open).
//   B:      watch the newest Gym/Elite Four/Champion battle in your room: your
//           game plays it live (the card if it can't), B again for the card.
//   Prompt: Left/Right (D-pad, stick or arrow keys) to choose, A or Enter to
//           confirm, B or Esc for Solo / cancel. Keys 1 and 2 pick directly.
//
// While you're typing or a prompt is up, the game doesn't see your controller
// (so typing "wasd" doesn't walk you around).
//
// How it hooks in: nvnBootstrapLoader hands out the graphics API's function
// pointers; we wrap a few to learn the device/queue/command buffer and to
// draw right before each frame is presented. Runs on the game's render thread.

#include <cmath>
#include <cstdio>
#include <cstring>

#include "nn/result.h"
#include "exlaunch.hpp"
#include "nn/hid.h"
#include "nn/ro.h"

#include "imgui_backend/imgui_impl_nvn.hpp"
#include "memory/nn_allocator.h"
#include "nvn/nvn.h"
#include "nvn/nvn_Cpp.h"
#include "nvn/nvn_CppFuncPtrImpl.h"

#include "coop.hpp"

namespace coop {

namespace {

// ---------------------------------------------------------------- NVN plumbing

nvn::Device* gDevice = nullptr;
nvn::Queue* gQueue = nullptr;
nvn::CommandBuffer* gCmdBuf = nullptr;

nvn::DeviceGetProcAddressFunc gOrigGetProc = nullptr;
nvn::DeviceInitializeFunc gOrigDeviceInit = nullptr;
nvn::QueueInitializeFunc gOrigQueueInit = nullptr;
nvn::CommandBufferInitializeFunc gOrigCmdBufInit = nullptr;
nvn::QueuePresentTextureFunc gOrigPresent = nullptr;
nvn::TextureGetWidthFunc gTexWidth = nullptr;
nvn::TextureGetHeightFunc gTexHeight = nullptr;
nvn::WindowBuilderSetTexturesFunc gOrigSetTextures = nullptr;
nvn::WindowSetCropFunc gOrigSetCrop = nullptr;
nvn::CommandBufferSetTexturePoolFunc gOrigSetTexPool = nullptr;
nvn::CommandBufferSetSamplerPoolFunc gOrigSetSamplerPool = nullptr;

nvn::CommandBuffer* gLastCmdBuf = nullptr;
const nvn::TexturePool* gLastTexPool = nullptr;
const nvn::SamplerPool* gLastSamplerPool = nullptr;

bool gReady = false;  // ImGui + backend initialised
bool gTriedInit = false;

void frame();  // below

bool initImGui() {
    if (!gDevice || !gQueue || !gCmdBuf) return false;
    IMGUI_CHECKVERSION();
    ImGui::SetAllocatorFunctions([](size_t size, void*) { return nn_malloc(size); },
                                 [](void* ptr, void*) { nn_free(ptr); }, nullptr);
    ImGui::CreateContext();
    ImGui::StyleColorsDark();
    ImguiNvnBackend::NvnBackendInitInfo info = {.device = gDevice, .queue = gQueue, .cmdBuf = gCmdBuf};
    ImguiNvnBackend::InitBackend(info);
    ImGui::GetIO().MouseDrawCursor = false;
    nn::hid::InitializeKeyboard();
    Trace("[coop] in-game chat overlay ready");
    return true;
}

void setTexturePool(nvn::CommandBuffer* cmdBuf, const nvn::TexturePool* pool) {
    gLastCmdBuf = cmdBuf;
    gLastTexPool = pool;
    gOrigSetTexPool(cmdBuf, pool);
}

void setSamplerPool(nvn::CommandBuffer* cmdBuf, const nvn::SamplerPool* pool) {
    gLastSamplerPool = pool;
    gOrigSetSamplerPool(cmdBuf, pool);
}

void presentTexture(nvn::Queue* queue, nvn::Window* window, int texIndex) {
    static bool first = true;
    if (first) {
        first = false;
        Trace("[coop] first frame presented (overlay %s)", gReady ? "on" : "off");
    }
    if (gReady) {
        frame();
        // Put back the game's texture/sampler pools after our draw.
        if (gLastCmdBuf && gLastTexPool && gLastSamplerPool) {
            gLastCmdBuf->BeginRecording();
            gOrigSetTexPool(gLastCmdBuf, gLastTexPool);
            gOrigSetSamplerPool(gLastCmdBuf, gLastSamplerPool);
            auto handle = gLastCmdBuf->EndRecording();
            queue->SubmitCommands(1, &handle);
        }
    }
    gOrigPresent(queue, window, texIndex);
}

void windowBuilderSetTextures(nvn::WindowBuilder* builder, int count, nvn::Texture* const* textures) {
    gOrigSetTextures(builder, count, textures);
    if (gReady && count > 0 && gTexWidth && gTexHeight) {
        ImguiNvnBackend::getBackendData()->viewportSize = ImVec2(gTexWidth(textures[0]), gTexHeight(textures[0]));
    }
}

void setCrop(nvn::Window* window, int x, int y, int w, int h) {
    gOrigSetCrop(window, x, y, w, h);
    if (gReady) ImguiNvnBackend::getBackendData()->viewportSize = ImVec2(w, h);
}

NVNboolean deviceInit(nvn::Device* device, const nvn::DeviceBuilder* builder) {
    NVNboolean result = gOrigDeviceInit(device, builder);
    gDevice = device;
    nvn::nvnLoadCPPProcs(gDevice, gOrigGetProc);
    return result;
}

NVNboolean queueInit(nvn::Queue* queue, const nvn::QueueBuilder* builder) {
    NVNboolean result = gOrigQueueInit(queue, builder);
    if (gQueue == nullptr) gQueue = queue;
    return result;
}

NVNboolean cmdBufInit(nvn::CommandBuffer* buffer, nvn::Device* device) {
    NVNboolean result = gOrigCmdBufInit(buffer, device);
    gCmdBuf = buffer;
    if (!gTriedInit && gDevice && gQueue) {
        gTriedInit = true;
        Trace("[coop] graphics ready, starting overlay");
        gReady = initImGui();
    }
    return result;
}

nvn::GenericFuncPtrFunc getProc(nvn::Device* device, const char* name) {
    nvn::GenericFuncPtrFunc ptr = gOrigGetProc(device, name);
    if (!strcmp(name, "nvnQueueInitialize")) {
        gOrigQueueInit = (nvn::QueueInitializeFunc)ptr;
        return (nvn::GenericFuncPtrFunc)&queueInit;
    } else if (!strcmp(name, "nvnCommandBufferInitialize")) {
        gOrigCmdBufInit = (nvn::CommandBufferInitializeFunc)ptr;
        return (nvn::GenericFuncPtrFunc)&cmdBufInit;
    } else if (!strcmp(name, "nvnQueuePresentTexture")) {
        gOrigPresent = (nvn::QueuePresentTextureFunc)ptr;
        return (nvn::GenericFuncPtrFunc)&presentTexture;
    } else if (!strcmp(name, "nvnWindowBuilderSetTextures")) {
        gOrigSetTextures = (nvn::WindowBuilderSetTexturesFunc)ptr;
        return (nvn::GenericFuncPtrFunc)&windowBuilderSetTextures;
    } else if (!strcmp(name, "nvnTextureGetWidth")) {
        gTexWidth = (nvn::TextureGetWidthFunc)ptr;
    } else if (!strcmp(name, "nvnTextureGetHeight")) {
        gTexHeight = (nvn::TextureGetHeightFunc)ptr;
    } else if (!strcmp(name, "nvnWindowSetCrop")) {
        gOrigSetCrop = (nvn::WindowSetCropFunc)ptr;
        return (nvn::GenericFuncPtrFunc)&setCrop;
    } else if (!strcmp(name, "nvnCommandBufferSetTexturePool")) {
        gOrigSetTexPool = (nvn::CommandBufferSetTexturePoolFunc)ptr;
        return (nvn::GenericFuncPtrFunc)&setTexturePool;
    } else if (!strcmp(name, "nvnCommandBufferSetSamplerPool")) {
        gOrigSetSamplerPool = (nvn::CommandBufferSetSamplerPoolFunc)ptr;
        return (nvn::GenericFuncPtrFunc)&setSamplerPool;
    } else if (!strcmp(name, "nvnDeviceInitialize")) {
        gOrigDeviceInit = (nvn::DeviceInitializeFunc)ptr;
        return (nvn::GenericFuncPtrFunc)&deviceInit;
    } else if (!strcmp(name, "nvnDeviceGetProcAddress")) {
        gOrigGetProc = (nvn::DeviceGetProcAddressFunc)ptr;
        return (nvn::GenericFuncPtrFunc)&getProc;
    }
    return ptr;
}

HOOK_DEFINE_TRAMPOLINE(NvnBootstrap) {
    static void* Callback(const char* name) {
        void* result = Orig(name);
        Trace("[coop] nvnBootstrapLoader(%s)", name);
        if (!strcmp(name, "nvnDeviceInitialize")) {
            gOrigDeviceInit = (nvn::DeviceInitializeFunc)result;
            return (void*)&deviceInit;
        }
        if (!strcmp(name, "nvnDeviceGetProcAddress")) {
            gOrigGetProc = (nvn::DeviceGetProcAddressFunc)result;
            return (void*)&getProc;
        }
        return result;
    }
};

// ---------------------------------------------------------------- input

volatile bool gBlockGame = false;  // hide the controller from the game
volatile bool gOurRead = false;    // we're reading it ourselves right now

#define COOP_BLOCK_HOOK(type)                                                                     \
    HOOK_DEFINE_TRAMPOLINE(Block##type) {                                                         \
        static int Callback(int* out, nn::hid::Npad##type* states, int count, uint const& port) { \
            int result = Orig(out, states, count, port);                                          \
            if (gBlockGame && !gOurRead && states != nullptr) {                                   \
                for (int i = 0; i < count; i++) states[i] = nn::hid::Npad##type();                \
            }                                                                                     \
            return result;                                                                        \
        }                                                                                         \
    };

COOP_BLOCK_HOOK(FullKeyState)
COOP_BLOCK_HOOK(HandheldState)
COOP_BLOCK_HOOK(JoyDualState)
COOP_BLOCK_HOOK(JoyLeftState)
COOP_BLOCK_HOOK(JoyRightState)

struct Input {
    nn::hid::NpadBaseState pad{}, prevPad{};
    nn::hid::KeyboardState kb{}, prevKb{};
};
Input gIn;

void readPad(nn::hid::NpadBaseState* s) {
    const uint port = 0;
    nn::hid::NpadStyleSet style = nn::hid::GetNpadStyleSet(port);
    gOurRead = true;
    if (style.isBitSet(nn::hid::NpadStyleTag::NpadStyleFullKey)) {
        nn::hid::GetNpadState((nn::hid::NpadFullKeyState*)s, port);
    } else if (style.isBitSet(nn::hid::NpadStyleTag::NpadStyleJoyDual)) {
        nn::hid::GetNpadState((nn::hid::NpadJoyDualState*)s, port);
    } else {
        const uint handheld = 0x20;
        nn::hid::GetNpadState((nn::hid::NpadHandheldState*)s, handheld);
    }
    gOurRead = false;
}

void pollInput() {
    gIn.prevPad = gIn.pad;
    gIn.prevKb = gIn.kb;
    readPad(&gIn.pad);
    nn::hid::GetKeyboardState(&gIn.kb);
}

bool padPressed(nn::hid::NpadButton b) {
    return gIn.pad.mButtons.isBitSet(b) && !gIn.prevPad.mButtons.isBitSet(b);
}
bool keyPressed(nn::hid::KeyboardKey k) { return gIn.kb.keys.isBitSet(k) && !gIn.prevKb.keys.isBitSet(k); }
bool shiftHeld() { return gIn.kb.modifiers.isBitSet(nn::hid::KeyboardModifier::Shift); }
bool capsOn() { return gIn.kb.modifiers.isBitSet(nn::hid::KeyboardModifier::CapsLock); }

// US keyboard layout: key code -> character (0 = not a character key).
char keyChar(int code, bool shift, bool caps) {
    if (code >= 4 && code <= 29) {  // A..Z
        bool upper = shift != caps;
        return static_cast<char>((upper ? 'A' : 'a') + (code - 4));
    }
    if (code >= 30 && code <= 39) {  // 1..9, 0
        static const char plain[] = "1234567890";
        static const char shifted[] = "!@#$%^&*()";
        return shift ? shifted[code - 30] : plain[code - 30];
    }
    switch (code) {
        case 44: return ' ';
        case 45: return shift ? '_' : '-';
        case 46: return shift ? '+' : '=';
        case 47: return shift ? '{' : '[';
        case 48: return shift ? '}' : ']';
        case 49: return shift ? '|' : '\\';
        case 51: return shift ? ':' : ';';
        case 52: return shift ? '"' : '\'';
        case 53: return shift ? '~' : '`';
        case 54: return shift ? '<' : ',';
        case 55: return shift ? '>' : '.';
        case 56: return shift ? '?' : '/';
        default: return 0;
    }
}

// ---------------------------------------------------------------- chat + prompt state (render thread)

bool gChatOpen = false;
char gTyped[201] = {};
int gTypedLen = 0;
int gSel = 0;           // highlighted prompt option
int gLastPromptKind = 0;

bool gWhereShown = false;  // Tab: pin the "where is everyone" panel

void handleChatInput() {
    using K = nn::hid::KeyboardKey;
    if (keyPressed(K::Tab)) gWhereShown = !gWhereShown;
    if (!gChatOpen) {
        if (keyPressed(K::B) && !IsSpectating()) {
            // Watch the newest boss battle in the room in your own game; if
            // there's none to replay, the live card cycles/stops instead.
            if (!SpectateRequest()) {
                const char* note = WatchCycle();
                if (note) ChatPush("", note);
            }
        }
        if (keyPressed(K::T) || keyPressed(K::Return) || keyPressed(K::Slash)) {
            gChatOpen = true;
            gTypedLen = 0;
            gTyped[0] = 0;
            if (keyPressed(K::Slash)) {
                gTyped[gTypedLen++] = '/';
                gTyped[gTypedLen] = 0;
            }
        }
        return;
    }
    if (keyPressed(K::Escape)) {
        gChatOpen = false;
        return;
    }
    if (keyPressed(K::Return) || keyPressed(K::NumPadEnter)) {
        if (gTypedLen > 0) SendChat(gTyped);
        gChatOpen = false;
        return;
    }
    if (keyPressed(K::Backspace) && gTypedLen > 0) {
        gTyped[--gTypedLen] = 0;
    }
    bool shift = shiftHeld(), caps = capsOn();
    for (int code = 4; code <= 56; code++) {
        if (!keyPressed(static_cast<K>(code))) continue;
        char c = keyChar(code, shift, caps);
        if (c && gTypedLen < 200) {
            gTyped[gTypedLen++] = c;
            gTyped[gTypedLen] = 0;
        }
    }
}

void handlePromptInput(const PromptView& p) {
    using K = nn::hid::KeyboardKey;
    using B = nn::hid::NpadButton;
    if (p.kind != gLastPromptKind) {
        gSel = 0;
        gLastPromptKind = p.kind;
    }
    if (p.kind == 1) {
        if (padPressed(B::Left) || padPressed(B::StickLLeft) || keyPressed(K::LeftArrow)) gSel = 0;
        if (padPressed(B::Right) || padPressed(B::StickLRight) || keyPressed(K::RightArrow)) gSel = 1;
        if (keyPressed(K::D1)) AnswerPrompt(0);
        else if (keyPressed(K::D2)) AnswerPrompt(1);
        else if (padPressed(B::A) || keyPressed(K::Return)) AnswerPrompt(gSel);
        else if (padPressed(B::B) || keyPressed(K::Escape)) AnswerPrompt(!strcmp(p.option[0], "Solo") ? 0 : 1);
    } else if (p.kind == 2) {
        if (padPressed(B::B) || keyPressed(K::Escape)) AnswerPrompt(-2);
    }
}

// ---------------------------------------------------------------- drawing (1280 x 720 coordinates)

constexpr float kChatSize = 21.0f;
constexpr float kLineH = 25.0f;
constexpr uint64_t kShowMs = 12000, kFadeMs = 2000;

ImU32 rgba(int r, int g, int b, float a) { return IM_COL32(r, g, b, static_cast<int>(a * 255.0f)); }

void drawShadowText(ImDrawList* dl, float size, ImVec2 pos, ImU32 col, const char* text, float alpha, float wrap = 0) {
    ImFont* font = ImGui::GetFont();
    dl->AddText(font, size, ImVec2(pos.x + 1.5f, pos.y + 1.5f), rgba(0, 0, 0, 0.8f * alpha), text, nullptr, wrap);
    dl->AddText(font, size, pos, col, text, nullptr, wrap);
}

void drawChat(ImDrawList* dl) {
    static ChatLine lines[40];
    int n = ChatSnapshot(lines, 40);
    uint64_t now = NowMs();
    int maxShown = gChatOpen ? 12 : 8;
    float bottom = 620.0f;
    float left = 18.0f, width = 640.0f;

    if (gChatOpen) {
        dl->AddRectFilled(ImVec2(left - 8, bottom - maxShown * kLineH - 8), ImVec2(left + width, bottom + 46),
                          rgba(0, 0, 0, 0.45f), 6.0f);
    }
    int shown = 0;
    for (int i = n - 1; i >= 0 && shown < maxShown; i--) {
        uint64_t age = now - lines[i].tick;
        float alpha = 1.0f;
        if (!gChatOpen) {
            if (age > kShowMs) break;  // older ones are older still
            if (age > kShowMs - kFadeMs) alpha = static_cast<float>(kShowMs - age) / kFadeMs;
        }
        shown++;
        float y = bottom - shown * kLineH;
        bool isDuo = !strncmp(strchr(lines[i].text, '>') ? strchr(lines[i].text, '>') + 2 : lines[i].text, "[DUO]", 5);
        bool isNews = !strncmp(lines[i].text, "* ", 2);
        ImU32 col = isNews  ? rgba(255, 190, 60, alpha)
                    : isDuo ? rgba(255, 214, 90, alpha)
                            : (lines[i].text[0] == '<' ? rgba(255, 255, 255, alpha) : rgba(150, 220, 255, alpha));
        drawShadowText(dl, kChatSize, ImVec2(left, y), col, lines[i].text, alpha);
    }
    if (gChatOpen) {
        char line[220];
        bool caret = (now / 500) % 2 == 0;
        snprintf(line, sizeof(line), "> %s%s", gTyped, caret ? "_" : "");
        drawShadowText(dl, kChatSize, ImVec2(left, bottom + 12), rgba(255, 255, 255, 1), line, 1);
    } else if (IsConnected() && n == 0) {
        drawShadowText(dl, 16.0f, ImVec2(left, bottom + 18), rgba(200, 200, 200, 0.6f), "T: chat", 0.6f);
    }
}

void drawPrompt(ImDrawList* dl, const PromptView& p) {
    if (p.kind == 0) return;
    ImVec2 c(640, 330);
    float w = 600, h = p.kind == 1 ? 230 : 170;
    ImVec2 a(c.x - w / 2, c.y - h / 2), b(c.x + w / 2, c.y + h / 2);
    dl->AddRectFilled(a, b, rgba(20, 24, 40, 0.92f), 12.0f);
    dl->AddRect(a, b, rgba(255, 214, 90, 1), 12.0f, 0, 3.0f);
    drawShadowText(dl, 30.0f, ImVec2(a.x + 24, a.y + 18), rgba(255, 255, 255, 1), p.title, 1);
    drawShadowText(dl, 21.0f, ImVec2(a.x + 24, a.y + 62), rgba(210, 220, 235, 1), p.detail, 1, w - 48);
    if (p.kind == 1) {
        for (int i = 0; i < 2; i++) {
            ImVec2 oa(a.x + 40 + i * 270, b.y - 82), ob(oa.x + 250, oa.y + 50);
            bool sel = gSel == i;
            dl->AddRectFilled(oa, ob, sel ? rgba(255, 214, 90, 1) : rgba(60, 70, 100, 1), 10.0f);
            ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(26.0f, 1000, 0, p.option[i]);
            dl->AddText(ImGui::GetFont(), 26.0f, ImVec2(oa.x + (250 - ts.x) / 2, oa.y + 12),
                        sel ? rgba(20, 24, 40, 1) : rgba(255, 255, 255, 1), p.option[i]);
        }
        drawShadowText(dl, 16.0f, ImVec2(a.x + 24, b.y - 26), rgba(170, 180, 200, 1),
                       "Left/Right choose   A / Enter confirm   B / Esc: Solo", 1);
    } else {
        char dots[8];
        snprintf(dots, sizeof(dots), "%.*s", static_cast<int>((NowMs() / 400) % 4), "...");
        drawShadowText(dl, 26.0f, ImVec2(a.x + 24, b.y - 50), rgba(255, 214, 90, 1), dots, 1);
    }
}

// ---------------------------------------------------------------- battle card

ImU32 hpColor(float f) {
    if (f > 0.5f) return rgba(90, 220, 110, 1);
    if (f > 0.2f) return rgba(245, 200, 60, 1);
    return rgba(240, 80, 70, 1);
}

// One Pokémon: name, level, HP bar.
void drawMonRow(ImDrawList* dl, float x, float y, float w, const WatchMon& m) {
    char label[48];
    snprintf(label, sizeof(label), "%s%s  Lv%d", m.name, m.shiny ? " *" : "", m.level);
    drawShadowText(dl, 18.0f, ImVec2(x, y), m.shiny ? rgba(255, 214, 90, 1) : rgba(240, 240, 240, 1), label, 1);
    float f = m.maxHp ? static_cast<float>(m.hp) / m.maxHp : 0;
    if (f < 0) f = 0;
    if (f > 1) f = 1;
    float by = y + 22, bw = w - 70;
    dl->AddRectFilled(ImVec2(x, by), ImVec2(x + bw, by + 9), rgba(40, 40, 40, 0.9f), 4.0f);
    if (f > 0) dl->AddRectFilled(ImVec2(x, by), ImVec2(x + bw * f, by + 9), hpColor(f), 4.0f);
    char hp[24];
    if (m.fainted)
        snprintf(hp, sizeof(hp), "fainted");
    else
        snprintf(hp, sizeof(hp), "%d/%d", m.hp, m.maxHp);
    drawShadowText(dl, 15.0f, ImVec2(x + bw + 8, by - 4), rgba(220, 220, 220, 1), hp, 1);
}

// Little balls: one per Pokémon, filled while it can still fight.
void drawBalls(ImDrawList* dl, float x, float y, int alive, int total) {
    for (int i = 0; i < total && i < 12; i++) {
        ImVec2 c(x + i * 14.0f, y);
        if (i < alive)
            dl->AddCircleFilled(c, 5.0f, rgba(240, 80, 70, 1));
        else
            dl->AddCircle(c, 5.0f, rgba(160, 160, 160, 1), 0, 1.5f);
    }
}

// The live battle card you get with B: top centre.
void drawWatch(ImDrawList* dl) {
    static WatchView v;
    if (!GetWatchView(v)) return;
    ImVec2 screen = ImGui::GetIO().DisplaySize;
    const float w = 520.0f;
    float x = (screen.x - w) / 2, y = 14;
    int rowsTheirs = v.theirCount > 0 ? v.theirCount : 1, rowsMine = v.mineCount > 0 ? v.mineCount : 1;
    int logShown = v.logCount < 5 ? v.logCount : 5;
    float h = 40 + rowsTheirs * 40 + 18 + rowsMine * 40 + 10 + logShown * 20 + 12;
    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), rgba(10, 14, 24, 0.78f), 10.0f);
    dl->AddRect(ImVec2(x, y), ImVec2(x + w, y + h), rgba(255, 214, 90, 0.6f), 10.0f, 0, 1.5f);

    char title[96];
    if (v.over)
        snprintf(title, sizeof(title), "%s vs %s  -  battle over", v.battler, v.foe);
    else
        snprintf(title, sizeof(title), "LIVE  %s vs %s  -  turn %d", v.battler, v.foe, v.turn);
    drawShadowText(dl, 19.0f, ImVec2(x + 14, y + 10), rgba(255, 214, 90, 1), title, 1);
    if (!v.over) dl->AddCircleFilled(ImVec2(x + w - 20, y + 20), 5.0f, rgba(240, 70, 70, (NowMs() / 500) % 2 ? 1.0f : 0.35f));

    float cy = y + 40;
    // Their side on top, like the game.
    drawBalls(dl, x + w - 14 - 14.0f * (v.foeTotal < 12 ? v.foeTotal : 12), cy + 4, v.foeAlive, v.foeTotal);
    for (int i = 0; i < v.theirCount; i++, cy += 40) drawMonRow(dl, x + 14, cy, w - 28, v.theirs[i]);
    if (v.theirCount == 0) cy += 40;
    cy += 8;
    dl->AddLine(ImVec2(x + 14, cy), ImVec2(x + w - 14, cy), rgba(255, 255, 255, 0.15f));
    cy += 10;
    drawBalls(dl, x + w - 14 - 14.0f * (v.mineTotal < 12 ? v.mineTotal : 12), cy + 4, v.mineAlive, v.mineTotal);
    for (int i = 0; i < v.mineCount; i++, cy += 40) drawMonRow(dl, x + 14, cy, w - 28, v.mine[i]);
    if (v.mineCount == 0) cy += 40;
    cy += 10;
    for (int i = v.logCount - logShown; i < v.logCount; i++, cy += 20) {
        bool newest = i == v.logCount - 1;
        drawShadowText(dl, 16.0f, ImVec2(x + 14, cy), newest ? rgba(255, 255, 255, 1) : rgba(190, 190, 190, 1), v.log[i], 1);
    }
}

// "Where is everyone": top right, while chat is open or after Tab.
void drawWhere(ImDrawList* dl) {
    if (!gWhereShown && !gChatOpen) return;
    static WhereEntry list[kMaxRoster];
    int n = GetWhere(list, kMaxRoster);
    if (n == 0) return;
    ImVec2 screen = ImGui::GetIO().DisplaySize;
    const float title = 18.0f, size = 18.0f, lineH = 24.0f, w = 470.0f;
    float x = screen.x - w - 18, y = 18;
    float h = 34 + n * lineH;
    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), rgba(0, 0, 0, 0.5f), 8.0f);
    drawShadowText(dl, title, ImVec2(x + 12, y + 8), rgba(255, 214, 90, 1), gWhereShown ? "Where is everyone  (Tab: hide)" : "Where is everyone  (Tab: keep open)", 1);
    for (int i = 0; i < n; i++) {
        const WhereEntry& e = list[i];
        float ly = y + 34 + i * lineH;
        char line[96];
        snprintf(line, sizeof(line), "%s%s", e.name, e.self ? " (you)" : "");
        ImU32 nameCol = e.self ? rgba(255, 214, 90, 1) : rgba(150, 220, 255, 1);
        drawShadowText(dl, size, ImVec2(x + 12, ly), nameCol, line, 1);
        float nameW = ImGui::GetFont()->CalcTextSizeA(size, 1000, 0, line).x;
        float px = x + 12 + (nameW + 14 > 140 ? nameW + 14 : 140);
        ImU32 placeCol = !e.inGame ? rgba(170, 170, 170, 1) : (e.sameMap ? rgba(140, 240, 140, 1) : rgba(235, 235, 235, 1));
        snprintf(line, sizeof(line), "%s%s", e.place, e.sameMap ? "  (here)" : "");
        drawShadowText(dl, size, ImVec2(px, ly), placeCol, line, 1);
    }
}

// A friend on your map who's off screen: an arrow on the edge pointing at
// them, with their name and distance next to it (kept on screen).
void drawEdgeArrow(ImDrawList* dl, const Nameplate& pl, float x, float y, ImVec2 screen) {
    float vx = pl.dx * screen.x, vy = pl.dy * screen.y;
    float len = sqrtf(vx * vx + vy * vy);
    if (len < 1e-3f) return;
    vx /= len, vy /= len;
    float px = -vy, py = vx;  // perpendicular
    ImVec2 tip(x + vx * 14, y + vy * 14);
    ImVec2 l(x - vx * 10 + px * 11, y - vy * 10 + py * 11), r(x - vx * 10 - px * 11, y - vy * 10 - py * 11);
    dl->AddTriangleFilled(ImVec2(tip.x + 1.5f, tip.y + 1.5f), ImVec2(l.x + 1.5f, l.y + 1.5f), ImVec2(r.x + 1.5f, r.y + 1.5f),
                          rgba(0, 0, 0, 0.5f));
    dl->AddTriangleFilled(tip, l, r, rgba(150, 220, 255, 1));
    dl->AddTriangle(tip, l, r, rgba(20, 60, 90, 1), 2.0f);

    char label[48];
    snprintf(label, sizeof(label), "%s %dm", pl.name, static_cast<int>(pl.meters));
    const float size = 18.0f;
    ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(size, 1000, 0, label);
    // Put the label on the inside of the arrow, clamped to the screen.
    float cx = x - vx * (28 + ts.x / 2), cy = y - vy * (24 + ts.y / 2);
    float lx = cx - ts.x / 2, ly = cy - ts.y / 2;
    if (lx < 6) lx = 6;
    if (ly < 6) ly = 6;
    if (lx + ts.x > screen.x - 6) lx = screen.x - 6 - ts.x;
    if (ly + ts.y > screen.y - 6) ly = screen.y - 6 - ts.y;
    dl->AddRectFilled(ImVec2(lx - 6, ly - 2), ImVec2(lx + ts.x + 6, ly + ts.y + 2), rgba(0, 0, 0, 0.45f), 7.0f);
    drawShadowText(dl, size, ImVec2(lx, ly), rgba(150, 220, 255, 1), label, 1);
}

// Your marker (a bobbing yellow arrow over your head), friends' names over
// theirs, and edge arrows for friends off screen. Spots come from the
// field's camera (ghosts.cpp).
void drawNameplates(ImDrawList* dl) {
    static Nameplate plates[kMaxNameplates];
    int n = GetNameplates(plates, kMaxNameplates);
    if (n == 0) return;
    ImVec2 screen = ImGui::GetIO().DisplaySize;
    float bob = 4.0f * sinf(static_cast<float>(NowMs() % 1200) / 1200.0f * 6.2832f);
    for (int i = 0; i < n; i++) {
        float x = plates[i].x * screen.x, y = plates[i].y * screen.y;
        if (plates[i].self) {
            float tip = y - 6.0f + bob;
            ImVec2 a(x - 11, tip - 18), b(x + 11, tip - 18), c(x, tip);
            dl->AddTriangleFilled(ImVec2(a.x + 1.5f, a.y + 1.5f), ImVec2(b.x + 1.5f, b.y + 1.5f),
                                  ImVec2(c.x + 1.5f, c.y + 1.5f), rgba(0, 0, 0, 0.5f));
            dl->AddTriangleFilled(a, b, c, rgba(255, 214, 90, 1));
            dl->AddTriangle(a, b, c, rgba(120, 80, 0, 1), 2.0f);
            continue;
        }
        if (plates[i].edge) {
            drawEdgeArrow(dl, plates[i], x, y, screen);
            continue;
        }
        const float size = 20.0f;
        ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(size, 1000, 0, plates[i].name);
        ImVec2 at(x - ts.x / 2, y - ts.y - 4);
        dl->AddRectFilled(ImVec2(at.x - 8, at.y - 3), ImVec2(at.x + ts.x + 8, at.y + ts.y + 3), rgba(0, 0, 0, 0.45f), 8.0f);
        drawShadowText(dl, size, at, rgba(150, 220, 255, 1), plates[i].name, 1);
    }
}

void frame() {
    pollInput();
    PromptView p = GetPrompt();
    if (p.kind != 0) {
        gChatOpen = false;
        handlePromptInput(p);
    } else {
        handleChatInput();
    }
    gBlockGame = gChatOpen || p.kind != 0;

    ImguiNvnBackend::newFrame();
    ImGui::NewFrame();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    drawNameplates(dl);
    drawWatch(dl);
    drawWhere(dl);
    drawChat(dl);
    drawPrompt(dl, p);
    ImGui::Render();
    ImguiNvnBackend::renderDrawData(ImGui::GetDrawData());
}

template <typename Hook>
bool installIfPresent(const char* symbol) {
    uintptr_t address = 0;
    if (nn::Result(nn::ro::LookupSymbol(&address, symbol)).isFailure() || address == 0) return false;
    Hook::InstallAtPtr(address);
    return true;
}

}  // namespace

void InstallOverlayHooks() {
    if (!installIfPresent<NvnBootstrap>("nvnBootstrapLoader")) {
        Trace("[coop] no nvnBootstrapLoader: overlay off");
        return;  // no overlay, everything else still works
    }
    Trace("[coop] overlay graphics hook installed");
    installIfPresent<BlockFullKeyState>("_ZN2nn3hid6detail13GetNpadStatesEPiPNS0_16NpadFullKeyStateEiRKj");
    installIfPresent<BlockHandheldState>("_ZN2nn3hid6detail13GetNpadStatesEPiPNS0_17NpadHandheldStateEiRKj");
    installIfPresent<BlockJoyDualState>("_ZN2nn3hid6detail13GetNpadStatesEPiPNS0_16NpadJoyDualStateEiRKj");
    installIfPresent<BlockJoyLeftState>("_ZN2nn3hid6detail13GetNpadStatesEPiPNS0_16NpadJoyLeftStateEiRKj");
    installIfPresent<BlockJoyRightState>("_ZN2nn3hid6detail13GetNpadStatesEPiPNS0_17NpadJoyRightStateEiRKj");
}

}  // namespace coop
