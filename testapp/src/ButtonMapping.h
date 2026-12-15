#pragma once
#include <Windows.h>
#include <type_traits>
#include <ViGEm/Client.h>

enum LogicalBtn { LB_A, LB_B, LB_X, LB_Y, LB_LB, LB_RB, LB_MINUS, LB_PLUS, LB_LS, LB_RS, LB_ZL, LB_ZR, LB_COUNT };

static const USHORT XUSB_MASKS[LB_COUNT] = {
    XUSB_GAMEPAD_A, XUSB_GAMEPAD_B, XUSB_GAMEPAD_X, XUSB_GAMEPAD_Y,
    XUSB_GAMEPAD_LEFT_SHOULDER, XUSB_GAMEPAD_RIGHT_SHOULDER,
    XUSB_GAMEPAD_BACK, XUSB_GAMEPAD_START,
    XUSB_GAMEPAD_LEFT_THUMB, XUSB_GAMEPAD_RIGHT_THUMB,
};
// Physical Nintendo buttons in the positional DS4 layout. High-12 bits only,
// so the d-pad hat nibble is never touched.
static const USHORT DS4_MASKS[LB_COUNT] = {
    DS4_BUTTON_CIRCLE, DS4_BUTTON_CROSS, DS4_BUTTON_TRIANGLE, DS4_BUTTON_SQUARE,
    DS4_BUTTON_SHOULDER_LEFT, DS4_BUTTON_SHOULDER_RIGHT,
    DS4_BUTTON_SHARE, DS4_BUTTON_OPTIONS,
    DS4_BUTTON_THUMB_LEFT, DS4_BUTTON_THUMB_RIGHT,
    DS4_BUTTON_TRIGGER_LEFT, DS4_BUTTON_TRIGGER_RIGHT,
};

// Preserve persisted program IDs 10/11 for Capture and C in older installations.
constexpr int CaptureSlot = 10, ChatSlot = 11, GLSlot = 12, GRSlot = 13;
constexpr int ProgramSlot(int button) { return button < LB_ZL ? button : button + 4; }

template<class Report>
inline void RouteButtons(Report& r, const int (&mapping)[LB_COUNT], unsigned muted,
                         unsigned rear, const int (&paddles)[2]) {
    constexpr bool xbox = std::is_same_v<Report,XUSB_REPORT>;
    const auto* masks = xbox ? XUSB_MASKS : DS4_MASKS;
    auto& buttons = r.wButtons;
    USHORT out = buttons;
    for (int i=0; i<LB_COUNT; ++i) out &= ~masks[i];
    BYTE& left = [&]() -> BYTE& { if constexpr (xbox) return r.bLeftTrigger; else return r.bTriggerL; }();
    BYTE& right = [&]() -> BYTE& { if constexpr (xbox) return r.bRightTrigger; else return r.bTriggerR; }();
    BYTE lt=0,rt=0;
    auto emit = [&](int target) {
        if (target<0 || target>=LB_COUNT) return;
        out |= masks[target];
        if (target==LB_ZL) lt=255;
        if (target==LB_ZR) rt=255;
    };
    for (int i=0; i<LB_COUNT; ++i) {
        bool pressed = i==LB_ZL ? left!=0 : i==LB_ZR ? right!=0 : (buttons & masks[i])!=0;
        if (pressed && !(muted & (1u<<i))) emit(mapping[i]);
    }
    if (rear & 2) emit(paddles[0]);
    if (rear & 1) emit(paddles[1]);
    buttons=out;
    left=lt;
    right=rt;
}

template <typename MaskT>
static USHORT ApplyRemapMasks(USHORT buttons, const MaskT* masks, const int (&mapping)[LB_COUNT]) {
    USHORT out = buttons;
    for (int i = 0; i < LB_COUNT; i++) out &= ~masks[i];          // clear remappable bits
    for (int i = 0; i < LB_COUNT; i++)
        if (buttons & masks[i]) out |= masks[mapping[i]];         // set mapped bits
    return out;
}
