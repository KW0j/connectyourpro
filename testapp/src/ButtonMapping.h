#pragma once
#include <Windows.h>
#include <ViGEm/Client.h>

enum LogicalBtn { LB_A, LB_B, LB_X, LB_Y, LB_LB, LB_RB, LB_MINUS, LB_PLUS, LB_LS, LB_RS, LB_COUNT };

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
};

template <typename MaskT>
static USHORT ApplyRemapMasks(USHORT buttons, const MaskT* masks, const int (&mapping)[LB_COUNT]) {
    USHORT out = buttons;
    for (int i = 0; i < LB_COUNT; i++) out &= ~masks[i];          // clear remappable bits
    for (int i = 0; i < LB_COUNT; i++)
        if (buttons & masks[i]) out |= masks[mapping[i]];         // set mapped bits
    return out;
}
