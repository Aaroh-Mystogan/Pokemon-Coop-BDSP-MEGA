// In-game overlay: room chat and the Solo / Duo choice, drawn on top of the
// game every frame with Dear ImGui (the same NVN renderer Luminescent uses
// for its debug menu, src/common/imgui_backend).
//
//   Chat:   press T or Enter to type (needs Ryujinx's "Enable direct keyboard
//           access" so the game can see your keyboard), Enter sends, Esc
//           closes, Backspace deletes. New messages show for 12 seconds at
//           the bottom left; all recent ones show while typing.
//   Quick chat (controller): hold ZL and press a D-pad direction to send a
//           ready-made message. Your character stands still while ZL is held.
//   Prompt: Left/Right (D-pad, stick or arrow keys) to choose, A or Enter to
//           confirm, B or Esc for Solo / cancel. Keys 1 and 2 pick directly.
//
// While you're typing or a prompt is up, the game doesn't see your controller
// (so typing "wasd" doesn't walk you around).
//
// How it hooks in: nvnBootstrapLoader hands out the graphics API's function
// pointers; we wrap a few to learn the device/queue/command buffer and to
// draw right before each frame is presented. Runs on the game's render thread.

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
bool gQuickOpen = false;  // ZL held: quick chat wheel showing

const char* const kQuick[4] = {"Duo? Meet me at the Gym!", "On my way!", "Wait for me!", "GG!"};  // up, right, left, down

void handleQuickChat() {
    using B = nn::hid::NpadButton;
    gQuickOpen = IsConnected() && gIn.pad.mButtons.isBitSet(B::ZL);
    if (!gQuickOpen) return;
    int pick = -1;
    if (padPressed(B::Up)) pick = 0;
    else if (padPressed(B::Right)) pick = 1;
    else if (padPressed(B::Left)) pick = 2;
    else if (padPressed(B::Down)) pick = 3;
    if (pick >= 0) SendChat(kQuick[pick]);
}
char gTyped[201] = {};
int gTypedLen = 0;
int gSel = 0;           // highlighted prompt option
int gLastPromptKind = 0;

void handleChatInput() {
    using K = nn::hid::KeyboardKey;
    if (!gChatOpen) {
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
        ImU32 col = isDuo ? rgba(255, 214, 90, alpha) : (lines[i].text[0] == '<' ? rgba(255, 255, 255, alpha) : rgba(150, 220, 255, alpha));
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

void drawQuickChat(ImDrawList* dl) {
    if (!gQuickOpen) return;
    ImVec2 c(1080, 520);
    dl->AddCircleFilled(c, 120, rgba(20, 24, 40, 0.80f), 32);
    dl->AddCircle(c, 120, rgba(255, 214, 90, 1), 32, 2.5f);
    struct Spot { float dx, dy; const char* arrow; } spots[4] = {{0, -78, "^"}, {78, 0, ">"}, {-78, 0, "<"}, {0, 78, "v"}};
    for (int i = 0; i < 4; i++) {
        char line[64];
        snprintf(line, sizeof(line), "%s %s", spots[i].arrow, kQuick[i]);
        ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(17.0f, 1000, 0, line);
        float x = c.x + spots[i].dx - ts.x / 2;
        if (x + ts.x > 1270) x = 1270 - ts.x;
        drawShadowText(dl, 17.0f, ImVec2(x, c.y + spots[i].dy - 9), rgba(255, 255, 255, 1), line, 1);
    }
    drawShadowText(dl, 15.0f, ImVec2(c.x - 52, c.y - 8), rgba(255, 214, 90, 1), "Quick chat", 1);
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

void frame() {
    pollInput();
    PromptView p = GetPrompt();
    if (p.kind != 0) {
        gChatOpen = false;
        handlePromptInput(p);
    } else {
        handleChatInput();
        if (!gChatOpen) handleQuickChat();
    }
    gBlockGame = gChatOpen || gQuickOpen || p.kind != 0;

    ImguiNvnBackend::newFrame();
    ImGui::NewFrame();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    drawChat(dl);
    drawQuickChat(dl);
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
