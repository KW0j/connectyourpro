#include "ButtonMapping.h"
#include "MotionView.h"
#include "UpdateCheck.h"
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
    HomePress home;
    if (home.update(true,true,true,0,1000) || home.consumed) return false;
    if (home.update(true,true,false,1100,1110) || home.consumed) return false;
    home.update(true,false,false,1100,1120);
    if (!home.update(true,true,true,1150,1200) || !home.consumed) return false;
    if (home.update(true,true,false,0,1210) || !home.consumed) return false;
    home.update(true,false,false,0,1220);
    if (home.consumed || home.update(true,true,true,1150,2000)) return false;
    if (home.update(false,true,true,2010,2020) || home.consumed) return false;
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

static bool TestExtendedMapping() {
    static_assert(ProgramSlot(LB_RS)==9 && CaptureSlot==10 && ChatSlot==11 &&
                  ProgramSlot(LB_ZL)==14 && ProgramSlot(LB_ZR)==15);
    int map[LB_COUNT]{};
    for (int i=0;i<LB_COUNT;++i) map[i]=i;
    int rear[2]{LB_LB,LB_ZR};
    for (int source=0;source<LB_COUNT;++source) {
        for (int target=0;target<LB_COUNT;++target) {
            map[source]=target;
            XUSB_REPORT x{};
            DS4_REPORT_EX d{};
            x.wButtons=XUSB_MASKS[source]|XUSB_GAMEPAD_DPAD_RIGHT;
            d.Report.wButtons=DS4_MASKS[source]|DS4_BUTTON_DPAD_EAST;
            x.bLeftTrigger=d.Report.bTriggerL=source==LB_ZL ? 255 : 0;
            x.bRightTrigger=d.Report.bTriggerR=source==LB_ZR ? 255 : 0;
            RouteButtons(x,map,0,0,rear);
            RouteButtons(d.Report,map,0,0,rear);
            if (x.wButtons!=(XUSB_MASKS[target]|XUSB_GAMEPAD_DPAD_RIGHT) ||
                d.Report.wButtons!=(DS4_MASKS[target]|DS4_BUTTON_DPAD_EAST) ||
                x.bLeftTrigger!=(target==LB_ZL ? 255 : 0) || x.bRightTrigger!=(target==LB_ZR ? 255 : 0) ||
                x.bLeftTrigger!=d.Report.bTriggerL || x.bRightTrigger!=d.Report.bTriggerR) return false;
        }
        map[source]=source;
    }
    XUSB_REPORT x{};
    x.bLeftTrigger=255;
    RouteButtons(x,map,1u<<LB_ZL,3,rear);
    if (x.bLeftTrigger || x.bRightTrigger!=255 || x.wButtons!=XUSB_GAMEPAD_LEFT_SHOULDER) return false;
    DS4_REPORT_EX d{};
    d.Report.bTriggerL=255;
    RouteButtons(d.Report,map,0,1,rear);
    return d.Report.bTriggerL==255 && d.Report.bTriggerR==255 &&
           d.Report.wButtons==(DS4_BUTTON_TRIGGER_LEFT|DS4_BUTTON_TRIGGER_RIGHT);
}

static bool TestMotionView() {
    MotionView view;
    InputTuning tuning;
    for (int i=0;i<=100;++i) {
        tuning.swapAxes=i>=50;
        DsuMotionSample m{0,0,0,0,90,0};
        tuning.adjust(m);
        view.update(m,tuning.swapAxes,10000ull*(i+1));
    }
    auto a=view.normal.rotate({1,0,0});
    auto b=view.swapped.rotate({1,0,0});
    if (std::abs(a.z-1)>.001f || std::abs(b.y-1)>.001f) return false;
    view.update({0,0,0,0,90,0},false,2000000);
    if (std::abs(view.normal.rotate({1,0,0}).z-1)>.001f) return false;
    for (bool swap : {false,true}) {
        MotionView steering, vertical, sideways;
        for (int i=0;i<=100;++i) {
            steering.update({0,0,0,0,90,0},swap,10000ull*(i+1));
            vertical.update({0,0,0,90,0,0},swap,10000ull*(i+1));
            sideways.update({0,0,0,0,0,90},swap,10000ull*(i+1));
        }
        auto h=(swap ? steering.swapped : steering.normal).rotate({0,0,-1});
        auto v=(swap ? vertical.swapped : vertical.normal).rotate({0,0,-1});
        auto grip=(swap ? sideways.swapped : sideways.normal).rotate({1,0,0});
        // Swapping moves the source yaw correction to the other preview axis.
        if (std::abs(grip.y-(swap ? 1.f : -1.f))>.001f || std::abs(grip.z)>.001f) return false;
        if (std::abs(h.x-(swap ? -1.f : 1.f))>.001f || std::abs(v.y-1)>.001f) return false;
    }
    return true;
}

static bool TestTuning() {
    InputTuning t;
    // Stick bytes from the physical USB sample in dsu_tests.cpp. Both offsets
    // are between 8 and 9 percent before centering.
    const uint8_t sample[] = {0xd5,0x87,0x8a,0x93,0xa8,0x85};
    const auto sticks = ReadSticks(sample,false);
    for (int i=0; i<2; ++i) {
        if (t.zone[i]!=10 || t.filter(sticks[i],i,1.4f).radius()!=0) return false;
        auto precise=t;
        precise.zone[i]=8;
        if (precise.filter(sticks[i],i,1.4f).radius()<=0) return false;
    }
    t.zone[1]=0;
    if (t.filter({},1,1.4f).radius()!=0 || t.filter({.06f,.06f},0,1.4f).radius()!=0) return false;
    auto edge=t.filter({1,1},0,1.4f);
    if (std::abs(edge.radius()-1)>.0001f || edge.x!=edge.y) return false;
    StickMonitor monitor;
    Sticks raw{{{.14f,0},{0,0}}};
    for (int i=0; i<=2000; i+=10) monitor.update(raw,t,1.4f,i);
    if (monitor.drift(2000)!=1 || monitor.ready(2350)) return false;
    monitor.recenter(t);
    monitor.update(raw,t,1.4f,2010);
    if (monitor.drift(2010) || monitor.output[0].radius()!=0) return false;
    raw[1].y=.5f;
    monitor.update(raw,t,1.4f,2020);
    if (monitor.ready(2020)) return false;
    for (int i=2030;i<5000;i+=10) monitor.update(raw,t,1.4f,i);
    if (monitor.ready(5000) || monitor.drift(5000)) return false;

    std::vector<uint8_t> b(64);
    for (unsigned mask=0; mask<4; ++mask) {
        b[5]=uint8_t(0x13|(mask<<2)); b[7]=uint8_t(0x10|mask);
        if (RearButtons(b.data(),64,true)!=mask || RearButtons(b.data(),64,false)!=mask) return false;
    }
    for (int offset : {6,10}) {
        b[offset]=0; b[offset+1]=8; b[offset+2]=0xc0;
        b[offset+3]=0; b[offset+4]=8; b[offset+5]=0x80;
        auto pair=ReadSticks(&b[offset],false);
        if (pair[0].x || pair[0].y<.49f || pair[1].radius()) return false;
        auto x=offset==6 ? GenerateSwitch2ProXboxReport(b,&pair) : GenerateProControllerXboxReport(b,&pair);
        auto d=offset==6 ? GenerateSwitch2ProReport(b,MotionProfile::Raw,&pair) :
                          GenerateProControllerReport(b,MotionProfile::Raw,&pair);
        if (x.sThumbLY<16380 || d.Report.bThumbLY!=64 || x.sThumbRY || d.Report.bThumbRY!=128) return false;
    }
    GyroMonitor gyro;
    DsuMotionSample m{0,1,0,1,-1,2};
    for (int i=0;i<=2000;i+=10) gyro.update(m,i);
    if (!gyro.ready(2000)) return false;
    t.bias=gyro.bias();
    t.swapAxes=true;
    t.sensitivity=150;
    std::stringstream settings;
    t.write(settings);
    InputTuning restored;
    restored.read(settings);
    if (restored.zone[1] || std::abs(restored.center[0].x-.14f)>.001f) return false;
    restored.adjust(m);
    if (m.pitch || m.yaw || m.roll || m.accelY!=1) return false;
    m.pitch=20;
    gyro.update(m,2010);
    if (gyro.ready(2010)) return false;
    std::istringstream bad("99 0 0 0 0 0 0 0 0 0 0");
    restored.read(bad);
    return restored.zone[0]==10 && restored.sensitivity==150 && restored.swapAxes;
}

int main(int argc, char** argv) {
    if (updates::parse("1.3.1\r\n")!=updates::installed ||
        updates::parse("1.3.0")>=updates::installed || updates::parse("1.10.0")<=updates::installed ||
        updates::parse("1.3.2")<=updates::installed || updates::parse("2.0.0-beta") ||
        updates::parse("1.3") || updates::parse("1.3.1.html") || updates::parse("")) return 1;
    if (!TestExtendedMapping()) { std::cerr << "Extended mapping failed\n"; return 1; }
    if (!TestMotionView()) { std::cerr << "Motion preview failed\n"; return 1; }
    if (!TestTuning()) { std::cerr << "Input tuning failed\n"; return 1; }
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
