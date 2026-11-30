#include "ButtonMapping.h"
#include "ControllerShortcuts.h"
#include "JoyConDecoder.h"
#include <iostream>

static bool TestPhysicalButtons() {
    const uint8_t usbBits[] = {0x02, 0x01, 0x08, 0x04};
    int mapping[LB_COUNT]{};
    for (int i = 0; i < LB_COUNT; ++i) mapping[i] = i;
    for (int button = LB_A; button <= LB_Y; ++button) {
        std::vector<uint8_t> packet(64);
        packet[0] = 0x09;
        packet[3] = usbBits[button];
        auto ds4 = GenerateSwitch2ProReport(packet);
        auto xbox = GenerateSwitch2ProXboxReport(packet);
        if (!(ds4.Report.wButtons & DS4_MASKS[button]) || !(xbox.wButtons & XUSB_MASKS[button])) return false;
        mapping[button] = LB_PLUS;
        auto mapped = ApplyRemapMasks(ds4.Report.wButtons, DS4_MASKS, mapping);
        if (mapped != (DS4_BUTTON_OPTIONS | (ds4.Report.wButtons & 0x0F))) return false;
        if (ApplyRemapMasks(xbox.wButtons, XUSB_MASKS, mapping) != XUSB_GAMEPAD_START) return false;
        mapping[button] = button;
    }
    return true;
}

static bool TestSystemButtons() {
    for (bool nativeUsb : {false, true}) {
        for (unsigned mask = 0; mask < 8; ++mask) {
            std::vector<uint8_t> packet(64);
            packet[0] = nativeUsb ? 0x09 : 0x30;
            // Include rear paddles / ordinary +/- bits to catch accidental shortcuts.
            if (nativeUsb) packet[5] = 0x0c | (mask & 3) | ((mask & 4) << 2);
            else packet[5] = 3 | (mask << 4);
            if (DecodeSystemButtons(packet.data(), packet.size(), nativeUsb, true) != mask) return false;
            if (!nativeUsb) {
                auto classic = packet;
                classic[4] = 3 | (mask << 4);
                classic[5] = 0;
                if (DecodeSystemButtons(classic.data(), classic.size(), false, false) != (mask & 3)) return false;
            }
            if (DecodeSystemButtons(packet.data(), 4, nativeUsb, true)) return false;
            const auto ds4 = nativeUsb ? GenerateSwitch2ProReport(packet) : GenerateProControllerReport(packet);
            const auto xbox = nativeUsb ? GenerateSwitch2ProXboxReport(packet) : GenerateProControllerXboxReport(packet);
            const bool home = (mask & HomeButton) != 0;
            if (((xbox.wButtons & XUSB_GAMEPAD_GUIDE) != 0) != home ||
                ((ds4.Report.bSpecial & DS4_SPECIAL_BUTTON_PS) != 0) != home ||
                (ds4.Report.bSpecial & DS4_SPECIAL_BUTTON_TOUCHPAD)) return false;
        }
    }
    return true;
}

// Optional machine check: real ViGEm devices, no physical controller required.
static bool TestDriver() {
    auto client = vigem_alloc();
    if (!client) return false;
    bool ok = VIGEM_SUCCESS(vigem_connect(client));
    if (ok) {
        for (bool ds4 : {false, true, false}) {
            auto pad = ds4 ? vigem_target_ds4_alloc() : vigem_target_x360_alloc();
            if (!pad) { ok = false; break; }
            if (VIGEM_SUCCESS(vigem_target_add(client, pad))) {
                DS4_REPORT_EX dr{};
                DS4_REPORT_INIT(reinterpret_cast<PDS4_REPORT>(&dr.Report));
                XUSB_REPORT xr{};
                auto result = ds4 ? vigem_target_ds4_update_ex(client, pad, dr)
                                  : vigem_target_x360_update(client, pad, xr);
                ok = VIGEM_SUCCESS(result);
                ok = VIGEM_SUCCESS(vigem_target_remove(client, pad)) && ok;
            } else { ok = false; }
            vigem_target_free(pad);
            if (!ok) break;
        }
        vigem_disconnect(client);
    }
    vigem_free(client);
    return ok;
}

int main(int argc, char** argv) {
    for (unsigned byte = 0; byte <= 255; ++byte) {
        const int level = (byte % 64) / 4;
        if (Switch2BatteryLevel(static_cast<uint8_t>(byte)) != (level < 10 ? level : -1)) {
            std::cerr << "Switch 2 Power Info decoding failed\n";
            return 1;
        }
    }
    if (!TestSystemButtons()) { std::cerr << "System button mapping failed\n"; return 1; }
    if (!TestPhysicalButtons()) { std::cerr << "Physical button mapping failed\n"; return 1; }
    if (argc == 2 && std::string(argv[1]) == "--driver" && !TestDriver()) {
        std::cerr << "ViGEm device creation/update/removal failed\n";
        return 1;
    }
    std::cout << "Checks passed\n";
}
