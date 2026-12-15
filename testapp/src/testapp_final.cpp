// testapp_final.cpp — connectyourpro: Nintendo Pro Controller → PC bridge
//
// Supports:
//  - Switch 2 Pro Controller (USB): built-in procon2tool "step 1" — opens the
//    vendor bulk interface (MI_01) via WinUSB and sends the exact init sequence
//    from handheldlegend.github.io/procon2tool. No browser needed.
//  - Switch 1 Pro Controller (USB, beta): classic Nintendo HID handshake.
//  - Output as Xbox 360 (XInput) or DualShock 4 via ViGEmBus.
//  - Controller-mockup button remapping, on/off toggle, settings persisted
//    to connectyourpro.ini.
//
// The previous experimental version is preserved unchanged in testapp.cpp
// (built as testapp_old.exe).

#define NOMINMAX
#include <Windows.h>
#include <mmsystem.h>
extern "C" {
#include <hidsdi.h>
#include <hidpi.h>
}
#include <winusb.h>
#include <usb.h>
#include <setupapi.h>
#include <shellapi.h>
#include <commdlg.h>
#include <appmodel.h>
#include <roapi.h>
#include <d3d11.h>
#include <dxgi.h>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Gaming.UI.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.Devices.Bluetooth.h>
#include <winrt/Windows.Devices.Bluetooth.Advertisement.h>
#include <winrt/Windows.Devices.Bluetooth.GenericAttributeProfile.h>

#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <fstream>
#include <filesystem>
#include <shlobj.h>
#include <KnownFolders.h>
#include <iomanip>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "JoyConDecoder.h"
#include "DsuServer.h"
#include "ButtonMapping.h"
#include "PadPreview.h"
#include "UpdateCheck.h"
#include "ControllerShortcuts.h"
#include "RawPadReader.h"
#include "resource.h"
#include <ViGEm/Client.h>
#include <ViGEm/Common.h>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

// ─── Constants ───────────────────────────────────────────────────────────────

constexpr USHORT SWITCH_VID    = 0x057E;
constexpr USHORT PROCON2_PID   = 0x2069;   // Switch 2 Pro Controller (USB)
constexpr USHORT PROCON1_PID   = 0x2009;   // Switch 1 Pro Controller (USB)

// ─── App state ───────────────────────────────────────────────────────────────

enum class AppScreen       { Setup, Connecting, Running, Disconnecting };
enum class ControllerModel { ProCon2, ProCon1 };
enum class ConnectionMode  { Usb, Bluetooth };
enum class EmulationTarget { Xbox360, DualShock4 };
// Hid    = HID class device (hid.dll ReadFile)
// RawHid = HID interface (MI_00) bound to WinUSB (e.g. by Zadig) — interrupt pipe
// Bulk   = vendor interface (MI_01) bulk IN pipe
// Ble    = Bluetooth LE GATT notifications (no read thread — event driven)
enum class InputSource     { None, Hid, RawHid, Bulk, Ble };

static std::atomic<AppScreen> g_screen     = AppScreen::Setup;
static ControllerModel g_model      = ControllerModel::ProCon2;
static ConnectionMode  g_connMode   = ConnectionMode::Usb;
static EmulationTarget g_target     = EmulationTarget::Xbox360;
static bool            g_dsuEnabled = false;

static PVIGEM_CLIENT g_vigem = nullptr;
static PVIGEM_TARGET g_pad   = nullptr;
static std::mutex    g_padMutex;   // guards g_pad/g_target swaps vs. input threads
static DsuServer     g_dsuServer;

static HANDLE            g_hidDevice = INVALID_HANDLE_VALUE;
static std::atomic<bool> g_running       {false};
static std::atomic<bool> g_emulationOn   {true};
static std::thread       g_readThread;
static std::string       g_connectError;
static std::thread g_connectThread;
static std::thread g_disconnectThread;
static std::atomic<bool> g_cancelConnect{false};
static std::atomic<bool> g_transportLost{false};
static std::mutex g_statusMutex;
static std::string g_statusMsg = "Ready.";
static std::string g_statusNotice;
static void SetStatus(std::string message, std::string notice = {}) {
    std::lock_guard lock(g_statusMutex);
    g_statusMsg = std::move(message);
    g_statusNotice = std::move(notice);
}
static std::string GetStatus() {
    std::lock_guard lock(g_statusMutex);
    return g_statusMsg;
}
static std::string GetStatusNotice() {
    std::lock_guard lock(g_statusMutex);
    return g_statusNotice;
}
static std::atomic<ULONGLONG> g_lastMotionTick{0};
static InputSource       g_inputSource = InputSource::None;

// Rumble: motor state written by ViGEm callbacks, consumed by the rumble thread
static std::atomic<bool>    g_rumbleEnabled = true;   // persisted setting
static std::atomic<uint8_t> g_rumbleLarge{0};
static std::atomic<uint8_t> g_rumbleSmall{0};
static std::atomic<bool>    g_rumbleTest{false};   // in-app tester bypasses the enable switch
static std::thread          g_rumbleThread;

// Native Switch 2 gauge level (0..9). -1 means no valid reading this session.
static std::atomic<int>     g_batteryLevel{-1};

// Windows 10's BLE stack caps notification polling around ~20 Hz (Win11: ~70 Hz)
static bool IsWindows11OrNewer() {
    typedef LONG(WINAPI* RtlGetVersionPtr)(PRTL_OSVERSIONINFOW);
    RTL_OSVERSIONINFOW v{}; v.dwOSVersionInfoSize = sizeof(v);
    auto f = (RtlGetVersionPtr)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    return f && f(&v) == 0 && v.dwBuildNumber >= 22000;
}

static ImFont* g_fontBig = nullptr;

// ─── Button remapping ────────────────────────────────────────────────────────
// Trigger destinations are shared by both virtual controller types.
static const char* LOGICAL_NAMES[LB_COUNT] =
    { "A", "B", "X", "Y", "L (LB)", "R (RB)", "Minus (Back)", "Plus (Start)", "L-Stick click", "R-Stick click", "ZL (LT)", "ZR (RT)" };
static const char* SHORT_NAMES[LB_COUNT] =
    { "A", "B", "X", "Y", "L", "R", "-", "+", "L3", "R3", "ZL", "ZR" };

static int g_remap[LB_COUNT] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, LB_ZL, LB_ZR};
static int g_paddles[2]{-1,-1};
static KeyChord g_paddleKeys[2]{};
static std::atomic<unsigned> g_rear{};
static std::array<std::filesystem::path, 16> g_programs;
static std::vector<std::filesystem::path> g_pendingPrograms;
static std::string g_launchError;
static HomePress g_home;
static std::atomic<ULONGLONG> g_overlaySeen{}, g_closeOverlay{};
static std::atomic<bool> g_overlayBusy{};

static bool ProgramPathAllowed(const std::filesystem::path& path) {
    if (!path.is_absolute()) return false;
    const auto ext = path.extension().wstring();
    return !_wcsicmp(ext.c_str(), L".exe") || !_wcsicmp(ext.c_str(), L".lnk");
}

static bool QueueProgram(int slot) {
    const auto& path = g_programs[slot];
    if (path.empty()) return false;
    if (std::find(g_pendingPrograms.begin(), g_pendingPrograms.end(), path) == g_pendingPrograms.end())
        g_pendingPrograms.push_back(path);
    return true;
}

static bool WindowBelongsToGameBar(HWND window) {
    DWORD pid = 0;
    if (!window || !GetWindowThreadProcessId(window, &pid)) return false;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    wchar_t family[PACKAGE_FAMILY_NAME_MAX_LENGTH + 1]{};
    UINT32 length = ARRAYSIZE(family);
    const LONG result = GetPackageFamilyName(process, &length, family);
    CloseHandle(process);
    return result == ERROR_SUCCESS && (!_wcsicmp(family, L"Microsoft.XboxGamingOverlay_8wekyb3d8bbwe") ||
                                       !_wcsicmp(family, L"Microsoft.XboxGameOverlay_8wekyb3d8bbwe"));
}

static bool GameBarHasFocus() {
    const HWND foreground = GetForegroundWindow();
    if (!foreground) return false;
    if (WindowBelongsToGameBar(foreground)) return true;
    GUITHREADINFO info{sizeof(info)};
    if (GetGUIThreadInfo(GetWindowThreadProcessId(foreground, nullptr), &info) &&
        info.hwndFocus != foreground && WindowBelongsToGameBar(info.hwndFocus)) return true;
    // Some overlays redirect input while the game's window stays in the foreground.
    try { return winrt::Windows::Gaming::UI::GameBar::IsInputRedirected(); }
    catch (const winrt::hresult_error&) { return false; }
}

// Windows can block during Game Bar activation. Never query WinRT, inspect
// other processes or inject Escape under the input lock. At most one probe
// can be outstanding, and neither the UI nor disconnect waits for it.
static void CALLBACK ProbeOverlay(PTP_CALLBACK_INSTANCE, void*) noexcept {
    const auto started=GetTickCount64();
    const auto request=g_closeOverlay.exchange(0);
    const HRESULT hr=RoInitialize(RO_INIT_MULTITHREADED);
    const auto foreground=GetForegroundWindow();
    const bool active=GameBarHasFocus() && foreground==GetForegroundWindow();
    const auto now=GetTickCount64();
    if (active && request && now-request<250 && g_running && g_emulationOn) {
        INPUT esc[2]{};
        for (auto& event : esc) { event.type=INPUT_KEYBOARD; event.ki.wVk=VK_ESCAPE; }
        esc[1].ki.dwFlags=KEYEVENTF_KEYUP;
        SendInput(2,esc,sizeof(INPUT));
        g_overlaySeen=0;
    } else {
        g_overlaySeen=active && now-started<150 ? started : 0;
    }
    if (SUCCEEDED(hr)) RoUninitialize();
    g_overlayBusy=false;
}

static void RefreshOverlay() {
    static ULONGLONG next=0;
    if (g_screen!=AppScreen::Running || !g_emulationOn || g_target!=EmulationTarget::Xbox360) {
        g_overlaySeen=0;
        g_closeOverlay=0;
        return;
    }
    const auto now=GetTickCount64();
    if ((now<next && !g_closeOverlay) || g_overlayBusy.exchange(true)) return;
    next=now+150;
    if (!TrySubmitThreadpoolCallback(ProbeOverlay,nullptr,nullptr)) g_overlayBusy=false;
}

static void RemapReset()      { for (int i = 0; i < LB_COUNT; i++) g_remap[i] = i; }
static void RemapNintendoAB() { g_remap[LB_A] = LB_B; g_remap[LB_B] = LB_A; g_remap[LB_X] = LB_Y; g_remap[LB_Y] = LB_X; }
static void ApplyMapping(auto& report) {
    unsigned muted=0;
    for (int i=0; i<LB_COUNT; ++i)
        if (!g_programs[ProgramSlot(i)].empty()) muted |= 1u<<i;
    RouteButtons(report,g_remap,muted,g_rear.load(),g_paddles);
}
static void ApplyRemapX(XUSB_REPORT& r) {
    if (g_home.consumed) r.wButtons &= ~XUSB_GAMEPAD_GUIDE;
    ApplyMapping(r);
}
static void ApplyRemapDS4(DS4_REPORT_EX& r) { ApplyMapping(r.Report); }

// ─── Live input state (drives the mockup highlight/test view) ────────────────
// Captured from every decoded report BEFORE remapping, so the schematic shows
// the physical button being pressed.

constexpr uint32_t LIVE_DPAD_UP    = 1u << 16;
constexpr uint32_t LIVE_DPAD_DOWN  = 1u << 17;
constexpr uint32_t LIVE_DPAD_LEFT  = 1u << 18;
constexpr uint32_t LIVE_DPAD_RIGHT = 1u << 19;

struct LiveInput {
    std::atomic<uint32_t> buttons{0};
    std::atomic<int> lx{0}, ly{0}, rx{0}, ry{0};   // -32767..32767, Y up = positive
    std::atomic<int> lt{0}, rt{0};                 // 0..255
};
static LiveInput g_live;
static std::atomic<uint8_t> g_systemButtons{0};
static KeyChord g_captureShortcut = DefaultCapture, g_chatShortcut{};
static PressedKeys g_chatKeys, g_captureKeys;
constexpr uint8_t actionBits=CaptureButton | ChatButton | 8 | 16;
static uint8_t g_previousSystem = actionBits;
static uint8_t g_held=0;

// Called under g_padMutex, before target-specific remapping.
static void UpdateSystemButtons(uint8_t buttons, bool enabled) {
    buttons = (buttons & 7) | (g_rear.load()<<3);
    g_systemButtons = buttons;
    const auto rising = buttons & ~g_previousSystem;
    g_previousSystem = buttons;
    if (!enabled) g_closeOverlay=0;
    if (g_home.update(enabled && g_target==EmulationTarget::Xbox360, buttons & HomeButton,
                      rising & HomeButton, g_overlaySeen.load(), GetTickCount64()))
        g_closeOverlay=GetTickCount64();
    g_captureKeys.release();
    g_held &= enabled ? buttons : 0;
    constexpr int bits[]{ChatButton,16,8};
    for (int i=0; i<3; ++i)
        if (enabled && (rising & bits[i]) && !QueueProgram(ChatSlot+i)) g_held |= bits[i];
    g_chatKeys.sync({(g_held & ChatButton) ? g_chatShortcut : KeyChord{},
                     (g_held & 16) ? g_paddleKeys[0] : KeyChord{},
                     (g_held & 8) ? g_paddleKeys[1] : KeyChord{}});
    if (!enabled) return;
    if ((rising & CaptureButton) && !QueueProgram(CaptureSlot)) {
        g_captureKeys.press(g_captureShortcut, g_chatKeys);
        g_captureKeys.release();
    }

}

static void PublishLiveButtons(uint32_t buttons) {
    const auto rising = buttons & ~g_live.buttons.exchange(buttons);
    if (!g_emulationOn) return;
    for (int i = 0; i < LB_COUNT; ++i)
        if (rising & (1u << i)) QueueProgram(ProgramSlot(i));
}

// Protected by g_padMutex while connected. Profiles follow model and transport.
static InputTuning g_profiles[4];
static InputTuning& Tuning() { return g_profiles[int(g_model)*2+int(g_connMode)]; }
static StickMonitor g_sticks;
static GyroMonitor g_gyro;
static MotionView g_view;
static const Sticks& MonitorInput(const std::vector<uint8_t>& b, bool nativeUsb, bool classic) {
    g_rear = classic ? 0 : RearButtons(b.data(), b.size(), nativeUsb);
    const auto raw = ReadSticks(b.data() + (nativeUsb || classic ? 6 : 10), classic);
    g_sticks.update(raw,Tuning(),classic ? 1.35f : 1.4f,GetTickCount64());
    return g_sticks.output;
}

static void StreamMotion(const DS4_REPORT_EX& report, DsuMotionSample sample, bool wired) {
    const auto now=GetTickCount64();
    g_gyro.update(sample,now);
    Tuning().adjust(sample);
    const auto us=std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    g_view.update(sample,Tuning().swapAxes,us);
    g_dsuServer.UpdateController(0,report,true,&sample,wired);
    g_lastMotionTick=now;
}

static void ClearLive() {
    g_rear=0;
    g_sticks={};
    g_gyro={}; g_view={};
    g_live.buttons = 0;
    g_live.lx = g_live.ly = g_live.rx = g_live.ry = 0;
    g_live.lt = g_live.rt = 0;
}

static void UpdateLiveX(const XUSB_REPORT& r) {
    uint32_t b = 0;
    for (int i = 0; i < LB_COUNT; i++)
        if (r.wButtons & XUSB_MASKS[i]) b |= 1u << i;
    if (r.wButtons & XUSB_GAMEPAD_DPAD_UP)    b |= LIVE_DPAD_UP;
    if (r.wButtons & XUSB_GAMEPAD_DPAD_DOWN)  b |= LIVE_DPAD_DOWN;
    if (r.wButtons & XUSB_GAMEPAD_DPAD_LEFT)  b |= LIVE_DPAD_LEFT;
    if (r.wButtons & XUSB_GAMEPAD_DPAD_RIGHT) b |= LIVE_DPAD_RIGHT;
    if (r.bLeftTrigger) b |= 1u<<LB_ZL;
    if (r.bRightTrigger) b |= 1u<<LB_ZR;
    PublishLiveButtons(b);
    g_live.lx = r.sThumbLX; g_live.ly = r.sThumbLY;
    g_live.rx = r.sThumbRX; g_live.ry = r.sThumbRY;
    g_live.lt = r.bLeftTrigger; g_live.rt = r.bRightTrigger;
}

static void UpdateLiveDS4(const DS4_REPORT_EX& r) {
    uint32_t b = 0;
    for (int i = 0; i < LB_COUNT; i++)
        if (r.Report.wButtons & DS4_MASKS[i]) b |= 1u << i;
    switch (r.Report.wButtons & 0xF) {   // hat nibble
        case DS4_BUTTON_DPAD_NORTH:     b |= LIVE_DPAD_UP; break;
        case DS4_BUTTON_DPAD_NORTHEAST: b |= LIVE_DPAD_UP | LIVE_DPAD_RIGHT; break;
        case DS4_BUTTON_DPAD_EAST:      b |= LIVE_DPAD_RIGHT; break;
        case DS4_BUTTON_DPAD_SOUTHEAST: b |= LIVE_DPAD_DOWN | LIVE_DPAD_RIGHT; break;
        case DS4_BUTTON_DPAD_SOUTH:     b |= LIVE_DPAD_DOWN; break;
        case DS4_BUTTON_DPAD_SOUTHWEST: b |= LIVE_DPAD_DOWN | LIVE_DPAD_LEFT; break;
        case DS4_BUTTON_DPAD_WEST:      b |= LIVE_DPAD_LEFT; break;
        case DS4_BUTTON_DPAD_NORTHWEST: b |= LIVE_DPAD_UP | LIVE_DPAD_LEFT; break;
        default: break;
    }
    if (r.Report.bTriggerL) b |= 1u<<LB_ZL;
    if (r.Report.bTriggerR) b |= 1u<<LB_ZR;
    PublishLiveButtons(b);
    g_live.lx = ((int)r.Report.bThumbLX - 128) * 257;
    g_live.ly = (128 - (int)r.Report.bThumbLY) * 257;
    g_live.rx = ((int)r.Report.bThumbRX - 128) * 257;
    g_live.ry = (128 - (int)r.Report.bThumbRY) * 257;
    g_live.lt = r.Report.bTriggerL; g_live.rt = r.Report.bTriggerR;
}

// ─── Settings persistence (connectyourpro.ini next to the exe) ──────────────

static void AppLog(const std::string& s);
static std::filesystem::path g_settingsPath;
static std::string g_settingsError;

static void InitSettingsPath() {
    PWSTR local = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local))) {
        g_settingsError = "Could not locate the settings directory.";
        return;
    }
    auto dir = std::filesystem::path(local) / L"connectyourpro";
    CoTaskMemFree(local);
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        g_settingsError = "Could not create the settings directory.";
        return;
    }
    g_settingsPath = dir / L"connectyourpro.ini";
    if (std::filesystem::exists(g_settingsPath, ec)) return;
    wchar_t exe[32768]{};
    GetModuleFileNameW(nullptr, exe, ARRAYSIZE(exe));
    for (const auto& legacy : {std::filesystem::path(L"connectyourpro.ini"),
                               std::filesystem::path(exe).parent_path() / L"connectyourpro.ini"}) {
        if (!std::filesystem::is_regular_file(legacy, ec)) continue;
        std::filesystem::copy_file(legacy, g_settingsPath, ec);
        if (ec) g_settingsError = "Could not import previous settings.";
        break;
    }
}

static void SaveSettings() {
    if (g_settingsPath.empty()) return;
    auto temp = g_settingsPath;
    temp += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    std::ofstream f(temp, std::ios::trunc);
    f << "model="  << (int)g_model    << "\n";
    f << "conn="   << (int)g_connMode << "\n";
    f << "target=" << (int)g_target   << "\n";
    f << "dsu="    << (g_dsuEnabled ? 1 : 0) << "\n";
    f << "rumble=" << (g_rumbleEnabled ? 1 : 0) << "\n";
    for (int i=0; i<4; ++i) {
        f << "tuning." << i << '=';
        g_profiles[i].write(f);
        f << '\n';
    }
    f << "remap=";
    for (int i = 0; i < LB_COUNT; i++) f << g_remap[i] << (i + 1 < LB_COUNT ? "," : "\n");
    for (int i=0; i<2; ++i)
        f << "rear." << i << '=' << g_paddles[i] << ' ' << g_paddleKeys[i].key << ' ' << g_paddleKeys[i].mods << '\n';
    f << "captureShortcut=" << (g_captureShortcut.mods * 256 + g_captureShortcut.key) << "\n";
    f << "chatShortcut=" << (g_chatShortcut.mods * 256 + g_chatShortcut.key) << "\n";
    for (size_t i = 0; i < g_programs.size(); ++i)
        if (!g_programs[i].empty()) f << "program." << i << '=' << winrt::to_string(g_programs[i].wstring()) << '\n';
    f.close();
    if (!f || !MoveFileExW(temp.c_str(), g_settingsPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        g_settingsError = "Could not save settings in LocalAppData."; AppLog(g_settingsError);
    } else { g_settingsError.clear(); }
}

static void LoadSettings() {
    std::ifstream f(g_settingsPath);
    if (!f) return;
    std::string line;
    while (std::getline(f, line)) {
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        try {
            if      (k == "model")  g_model      = (ControllerModel)std::clamp(std::stoi(v), 0, 1);
            else if (k == "conn")   g_connMode   = (ConnectionMode)std::clamp(std::stoi(v), 0, 1);
            else if (k == "target") g_target     = (EmulationTarget)std::clamp(std::stoi(v), 0, 1);
            else if (k == "dsu")    g_dsuEnabled = (v == "1");
            else if (k == "rumble") g_rumbleEnabled = (v == "1");
            else if (k.starts_with("tuning.")) {
                auto i = std::stoul(k.substr(7));
                std::istringstream input(v);
                if (i<4) g_profiles[i].read(input);
            }
            else if (k=="rear.0" || k=="rear.1") {
                int i=k.back()-'0',target,key,mods;
                std::istringstream input(v);
                if (input>>target>>key>>mods && target>=-1 && target<LB_COUNT &&
                    (key==0 || (key>=VK_BACK && key<255)) && mods>=0 && mods<=15) {
                    g_paddles[i]=target;
                    if (target<0) g_paddleKeys[i]={key,mods};
                }
            }
            else if (k == "captureShortcut" || k == "chatShortcut") {
                const int id = std::stoi(v);
                if (id == 0 || (id >= 0 && id <= 0xfff && (id & 255) >= VK_BACK && (id & 255) < 255))
                    (k == "captureShortcut" ? g_captureShortcut : g_chatShortcut) = {id & 255, id >> 8};
            } else if (k.starts_with("program.")) {
                const auto slot = std::stoul(k.substr(8));
                const std::filesystem::path path{std::wstring(winrt::to_hstring(v))};
                if (slot < g_programs.size() && ProgramPathAllowed(path)) g_programs[slot] = path;
            } else if (k == "remap") {
                std::stringstream ss(v);
                std::string tok;
                for (int i = 0; i < LB_COUNT && std::getline(ss, tok, ','); i++)
                    g_remap[i] = std::clamp(std::stoi(tok), 0, LB_COUNT - 1);
            }
        } catch (...) {}
    }
}

// ─── WinUSB state (ProCon2 vendor bulk interface, MI_01) ────────────────────

static HANDLE                  g_usbFile      = INVALID_HANDLE_VALUE;
static WINUSB_INTERFACE_HANDLE g_usbDev       = nullptr;  // handle from WinUsb_Initialize
static WINUSB_INTERFACE_HANDLE g_usbIface     = nullptr;  // interface that owns the bulk pipes
static bool                    g_usbIfaceIsAssociated = false;
static BYTE                    g_pipeIn       = 0;
static BYTE                    g_pipeOut      = 0;

// WinUSB-bound HID interface (MI_00 with Zadig/WinUSB driver) — interrupt pipes.
// When Windows' HID stack doesn't own MI_00, input reports arrive here instead.
static HANDLE                  g_rawFile    = INVALID_HANDLE_VALUE;
static WINUSB_INTERFACE_HANDLE g_rawDev     = nullptr;
static BYTE                    g_rawPipeIn  = 0;
static BYTE                    g_rawPipeOut = 0;   // interrupt OUT (haptics), 0 if absent

// ─── Logging ─────────────────────────────────────────────────────────────────

static std::mutex               g_logMutex;
static std::vector<std::string> g_logLines;

static void AppLog(const std::string& s) {
    printf("[LOG] %s\n", s.c_str());
    fflush(stdout);
    OutputDebugStringA(("[connectyourpro] " + s + "\n").c_str());
    std::lock_guard<std::mutex> lk(g_logMutex);
    g_logLines.push_back(s);
    if (g_logLines.size() > 400) g_logLines.erase(g_logLines.begin());
}

static std::string HexDump(const uint8_t* d, size_t n, size_t maxBytes = 16) {
    std::ostringstream o;
    for (size_t i = 0; i < n && i < maxBytes; i++)
        o << std::hex << std::setw(2) << std::setfill('0') << (int)d[i] << " ";
    if (n > maxBytes) o << "...";
    return o.str();
}

// ─── WinUSB vendor interface discovery (ProCon2) ─────────────────────────────
//
// procon2tool works in Chrome because the controller's interface 1 (vendor,
// class 0xFF) is bound to winusb.sys. We find that interface natively:
//   A) read DeviceInterfaceGUID(s) from the registry of every present devnode
//      matching VID_057E&PID_2069 (covers MS-OS-descriptor installs and Zadig),
//   B) fall back to the generic USB device interface GUID.
// Every candidate path is opened and validated: it must expose bulk IN + OUT.

// VID/PID substring the discovery pass filters device paths by. Set by
// OpenVendorInterface() so the same code serves both controller models.
static std::string g_vendorPidFilter = "PID_2069";

static bool ParseGUIDStr(const WCHAR* s, GUID& g) {
    unsigned a, b, c, d[8];
    if (swscanf_s(s, L"{%8X-%4X-%4X-%2X%2X-%2X%2X%2X%2X%2X%2X}",
                  &a, &b, &c, &d[0], &d[1], &d[2], &d[3], &d[4], &d[5], &d[6], &d[7]) != 11)
        return false;
    g.Data1 = a; g.Data2 = (USHORT)b; g.Data3 = (USHORT)c;
    for (int i = 0; i < 8; i++) g.Data4[i] = (BYTE)d[i];
    return true;
}

// Locate bulk IN/OUT pipes on an interface handle. Returns true if both found.
static bool FindBulkPipes(WINUSB_INTERFACE_HANDLE iface, BYTE& pipeIn, BYTE& pipeOut) {
    USB_INTERFACE_DESCRIPTOR ifDesc = {};
    if (!WinUsb_QueryInterfaceSettings(iface, 0, &ifDesc)) return false;
    pipeIn = 0; pipeOut = 0;
    for (BYTE e = 0; e < ifDesc.bNumEndpoints; e++) {
        WINUSB_PIPE_INFORMATION pipe = {};
        if (!WinUsb_QueryPipe(iface, 0, e, &pipe)) continue;
        if (pipe.PipeType != UsbdPipeTypeBulk) continue;
        if (pipe.PipeId & 0x80) pipeIn = pipe.PipeId;
        else                    pipeOut = pipe.PipeId;
    }
    return pipeIn != 0 && pipeOut != 0;
}

// Locate interrupt pipes (HID-style interface bound to WinUSB).
// Returns true when an interrupt IN exists; OUT is optional (used for haptics).
static bool FindInterruptPipes(WINUSB_INTERFACE_HANDLE iface, BYTE& pipeIn, BYTE& pipeOut) {
    USB_INTERFACE_DESCRIPTOR ifDesc = {};
    if (!WinUsb_QueryInterfaceSettings(iface, 0, &ifDesc)) return false;
    pipeIn = 0; pipeOut = 0;
    for (BYTE e = 0; e < ifDesc.bNumEndpoints; e++) {
        WINUSB_PIPE_INFORMATION pipe = {};
        if (!WinUsb_QueryPipe(iface, 0, e, &pipe)) continue;
        if (pipe.PipeType != UsbdPipeTypeInterrupt) continue;
        if (pipe.PipeId & 0x80) pipeIn = pipe.PipeId;
        else                    pipeOut = pipe.PipeId;
    }
    return pipeIn != 0;
}

// Try to open one device path as the vendor bulk interface.
// On success fills all g_usb* globals and returns true.
static bool TryOpenVendorPath(const char* path) {
    HANDLE h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        AppLog("[USB] CreateFile failed err=" + std::to_string(GetLastError()));
        return false;
    }
    WINUSB_INTERFACE_HANDLE dev = nullptr;
    if (!WinUsb_Initialize(h, &dev)) {
        AppLog("[USB] WinUsb_Initialize failed err=" + std::to_string(GetLastError()));
        CloseHandle(h);
        return false;
    }

    // Case 1: this handle IS the vendor function (MI_01 opened directly)
    BYTE in = 0, out = 0;
    if (FindBulkPipes(dev, in, out)) {
        g_usbFile = h; g_usbDev = dev; g_usbIface = dev;
        g_usbIfaceIsAssociated = false;
        g_pipeIn = in; g_pipeOut = out;
        return true;
    }

    // Case 2: whole composite device (e.g. Zadig on the parent) — walk
    // associated interfaces until we find the one with bulk pipes.
    for (UCHAR idx = 0; idx < 4; idx++) {
        WINUSB_INTERFACE_HANDLE assoc = nullptr;
        if (!WinUsb_GetAssociatedInterface(dev, idx, &assoc)) break;
        if (FindBulkPipes(assoc, in, out)) {
            g_usbFile = h; g_usbDev = dev; g_usbIface = assoc;
            g_usbIfaceIsAssociated = true;
            g_pipeIn = in; g_pipeOut = out;
            return true;
        }
        WinUsb_Free(assoc);
    }

    // Case 3: HID interface (MI_00) taken over by WinUSB/Zadig — has an
    // interrupt IN pipe. Windows HID won't see it, so input reports must be
    // read from here. Keep it as the raw-HID input candidate.
    BYTE intIn = 0, intOut = 0;
    if (g_rawDev == nullptr && FindInterruptPipes(dev, intIn, intOut)) {
        AppLog("[USB] Interrupt IN pipe found — keeping as raw HID input source (WinUSB driver on HID interface)");
        g_rawFile = h; g_rawDev = dev; g_rawPipeIn = intIn; g_rawPipeOut = intOut;
        return false; // keep searching for the vendor bulk interface
    }

    AppLog("[USB] Path opened but no usable pipes — skipping");
    WinUsb_Free(dev);
    CloseHandle(h);
    return false;
}

// Enumerate device interface paths for a given interface GUID, filtered to our
// VID/PID, and try each one.
static bool TryGuid(const GUID& ifGuid, const char* label) {
    HDEVINFO di = SetupDiGetClassDevs(&ifGuid, nullptr, nullptr,
                                      DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (di == INVALID_HANDLE_VALUE) return false;

    bool ok = false;
    SP_DEVICE_INTERFACE_DATA ifd = {}; ifd.cbSize = sizeof(ifd);
    for (DWORD j = 0; !ok && SetupDiEnumDeviceInterfaces(di, nullptr, &ifGuid, j, &ifd); j++) {
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetail(di, &ifd, nullptr, 0, &need, nullptr);
        if (!need) continue;
        auto* det = (PSP_DEVICE_INTERFACE_DETAIL_DATA)malloc(need);
        det->cbSize = sizeof(*det);
        if (SetupDiGetDeviceInterfaceDetail(di, &ifd, det, need, nullptr, nullptr)) {
            std::string p(det->DevicePath);
            std::string up = p;
            for (auto& c : up) c = (char)toupper((unsigned char)c);
            if (up.find("VID_057E") != std::string::npos &&
                up.find(g_vendorPidFilter) != std::string::npos) {
                AppLog(std::string("[USB] Candidate (") + label + "): " + p.substr(0, 90));
                if (TryOpenVendorPath(det->DevicePath)) {
                    AppLog("[USB] Vendor bulk interface opened!");
                    ok = true;
                }
            }
        }
        free(det);
    }
    SetupDiDestroyDeviceInfoList(di);
    return ok;
}

// Main discovery entry point. `pid` selects the controller model; on return
// g_usb* hold the vendor bulk interface (ProCon2) and/or g_raw* hold a
// WinUSB-bound HID interface (either model). Returns true only for the former.
static bool OpenVendorInterface(USHORT pid) {
    { std::ostringstream o; o << "PID_" << std::uppercase << std::hex << pid;
      g_vendorPidFilter = o.str(); }
    // A) Registry DeviceInterfaceGUID(s) of every present 057E:2069 devnode.
    //    This is how both MS OS descriptor installs and Zadig register paths.
    HDEVINFO di = SetupDiGetClassDevs(nullptr, "USB", nullptr,
                                      DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (di != INVALID_HANDLE_VALUE) {
        SP_DEVINFO_DATA dd = {}; dd.cbSize = sizeof(dd);
        for (DWORD i = 0; SetupDiEnumDeviceInfo(di, i, &dd); i++) {
            char instId[512] = {};
            if (!SetupDiGetDeviceInstanceIdA(di, &dd, instId, sizeof(instId), nullptr)) continue;
            char upper[512]; strncpy_s(upper, instId, 511);
            for (char* p = upper; *p; p++) *p = (char)toupper((unsigned char)*p);
            if (!strstr(upper, "VID_057E") || !strstr(upper, g_vendorPidFilter.c_str())) continue;
            AppLog("[USB] Devnode: " + std::string(instId));

            HKEY key = SetupDiOpenDevRegKey(di, &dd, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
            if (key == INVALID_HANDLE_VALUE) continue;
            WCHAR guidBuf[512] = {};
            DWORD type = 0, sz = sizeof(guidBuf);
            LSTATUS ls = RegQueryValueExW(key, L"DeviceInterfaceGUIDs", nullptr, &type, (LPBYTE)guidBuf, &sz);
            if (ls != ERROR_SUCCESS) {
                sz = sizeof(guidBuf);
                ls = RegQueryValueExW(key, L"DeviceInterfaceGUID", nullptr, &type, (LPBYTE)guidBuf, &sz);
            }
            RegCloseKey(key);
            if (ls != ERROR_SUCCESS) { AppLog("[USB]   (no DeviceInterfaceGUID)"); continue; }

            // May be REG_MULTI_SZ — walk every string in the buffer
            for (const WCHAR* g = guidBuf; *g; g += wcslen(g) + 1) {
                GUID ifGuid;
                char ga[80] = {};
                WideCharToMultiByte(CP_UTF8, 0, g, -1, ga, 80, nullptr, nullptr);
                AppLog("[USB]   DeviceInterfaceGUID = " + std::string(ga));
                if (ParseGUIDStr(g, ifGuid) && TryGuid(ifGuid, "registry")) {
                    SetupDiDestroyDeviceInfoList(di);
                    return true;
                }
                if (type != REG_MULTI_SZ) break;
            }
        }
        SetupDiDestroyDeviceInfoList(di);
    }

    // B) Generic USB device interface GUID (winusb.sys / hub-registered paths)
    static const GUID GUID_DEVINTERFACE_USB_DEVICE_LOCAL =
        {0xA5DCBF10, 0x6530, 0x11D2, {0x90, 0x1F, 0x00, 0xC0, 0x4F, 0xB9, 0x51, 0xED}};
    if (TryGuid(GUID_DEVINTERFACE_USB_DEVICE_LOCAL, "usb-device")) return true;

    // C) Zadig "USBDevice" setup-class interface GUID
    static const GUID ZADIG_WINUSB_GUID =
        {0x88BAE032, 0x5A81, 0x49F0, {0xBC, 0x3D, 0xA4, 0xFF, 0x13, 0x82, 0x16, 0xD6}};
    if (TryGuid(ZADIG_WINUSB_GUID, "usbdevice-class")) return true;

    return false;
}

static void CloseVendorInterface() {
    if (g_usbIface && g_usbIfaceIsAssociated) WinUsb_Free(g_usbIface);
    g_usbIface = nullptr;
    g_usbIfaceIsAssociated = false;
    if (g_usbDev) { WinUsb_Free(g_usbDev); g_usbDev = nullptr; }
    if (g_usbFile != INVALID_HANDLE_VALUE) { CloseHandle(g_usbFile); g_usbFile = INVALID_HANDLE_VALUE; }
    g_pipeIn = g_pipeOut = 0;

    if (g_rawDev) { WinUsb_Free(g_rawDev); g_rawDev = nullptr; }
    if (g_rawFile != INVALID_HANDLE_VALUE) { CloseHandle(g_rawFile); g_rawFile = INVALID_HANDLE_VALUE; }
    g_rawPipeIn = g_rawPipeOut = 0;
}

// ─── procon2tool initialization sequence (built-in "step 1") ─────────────────
//
// Byte-for-byte the commands procon2tool sends over the bulk OUT endpoint when
// you click "Enable HID Output" in the browser. After command 1 the controller
// starts HID output at 4ms intervals. 0xFF blocks are console-MAC/LTK
// placeholders — the tool sends them as 0xFF and the controller accepts that.

static const std::vector<std::vector<uint8_t>> PROCON2_INIT_SEQ = {
    /* 1  Init 0x03 — starts HID output @4ms  */
    {0x03,0x91,0x00,0x0d,0x00,0x08, 0x00,0x00,0x01,0x00, 0xFF,0xFF,0xFF,0xFF,0xFF,0xFF},
    /* 2  Unknown 0x07                        */
    {0x07,0x91,0x00,0x01, 0x00,0x00,0x00,0x00},
    /* 3  Unknown 0x16                        */
    {0x16,0x91,0x00,0x01, 0x00,0x00,0x00,0x00},
    /* 4  Request controller MAC 0x15/0x01    */
    {0x15,0x91,0x00,0x01,0x00,0x0e, 0x00,0x00,0x00,0x02,
     0xFF,0xFF,0xFF,0xFF,0xFF,0xFF, 0xFF, 0xFF,0xFF,0xFF,0xFF,0xFF},
    /* 5  LTK request 0x15/0x02               */
    {0x15,0x91,0x00,0x02,0x00,0x11, 0x00,0x00,0x00,
     0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF, 0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF},
    /* 6  Unknown 0x15/0x03                   */
    {0x15,0x91,0x00,0x03,0x00,0x01, 0x00,0x00,0x00},
    /* 7  Unknown 0x09                        */
    {0x09,0x91,0x00,0x07,0x00,0x08, 0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
    /* 8  IMU config 0x0C/0x02 (no ACK)       */
    {0x0c,0x91,0x00,0x02,0x00,0x04, 0x00,0x00,0x27, 0x00,0x00,0x00},
    /* 9  OUT unknown 0x11                    */
    {0x11,0x91,0x00,0x03, 0x00,0x00,0x00,0x00},
    /* 10 Unknown 0x0A                        */
    {0x0a,0x91,0x00,0x08,0x00,0x14, 0x00,0x00,0x01,
     0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff, 0x35,0x00,0x46, 0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
    /* 11 IMU config 0x0C/0x04                */
    {0x0c,0x91,0x00,0x04,0x00,0x04, 0x00,0x00,0x27, 0x00,0x00,0x00},
    /* 12 Enable haptics 0x03/0x0A            */
    {0x03,0x91,0x00,0x0a,0x00,0x04, 0x00,0x00,0x09, 0x00,0x00,0x00},
    /* 13 OUT unknown 0x10 (no ACK)           */
    {0x10,0x91,0x00,0x01, 0x00,0x00,0x00,0x00},
    /* 14 OUT unknown 0x01                    */
    {0x01,0x91,0x00,0x0c, 0x00,0x00,0x00,0x00},
    /* 15 OUT unknown 0x03                    */
    {0x03,0x91,0x00,0x01, 0x00,0x00,0x00},
    /* 16 OUT unknown 0x0A alt                */
    {0x0a,0x91,0x00,0x02,0x00,0x04, 0x00,0x00,0x03, 0x00,0x00},
    /* 17 Set player LED (player 1)           */
    {0x09,0x91,0x00,0x07,0x00,0x08, 0x00,0x00, 0x01, 0x00,0x00,0x00,0x00,0x00,0x00,0x00},
};

// Send the full sequence. Mirrors procon2tool: write → ~10ms → read response.
static bool SendProcon2InitSequence() {
    // Short read timeout so no-ACK commands don't stall the sequence
    ULONG timeout = 150;
    WinUsb_SetPipePolicy(g_usbIface, g_pipeIn, PIPE_TRANSFER_TIMEOUT, sizeof(timeout), &timeout);

    AppLog("[INIT] Sending procon2tool init sequence (" +
           std::to_string(PROCON2_INIT_SEQ.size()) + " commands)...");

    int sent = 0;
    for (size_t i = 0; i < PROCON2_INIT_SEQ.size() && !g_cancelConnect; i++) {
        const auto& cmd = PROCON2_INIT_SEQ[i];
        ULONG written = 0;
        if (!WinUsb_WritePipe(g_usbIface, g_pipeOut,
                              const_cast<uint8_t*>(cmd.data()), (ULONG)cmd.size(),
                              &written, nullptr)) {
            AppLog("[INIT] cmd " + std::to_string(i + 1) + " write FAILED err=" +
                   std::to_string(GetLastError()));
            continue;
        }
        sent++;
        Sleep(10);

        uint8_t resp[64] = {};
        ULONG got = 0;
        if (WinUsb_ReadPipe(g_usbIface, g_pipeIn, resp, sizeof(resp), &got, nullptr) && got > 0)
            AppLog("[INIT] cmd " + std::to_string(i + 1) + " -> ACK " +
                   std::to_string(got) + "B: " + HexDump(resp, got));
        else
            AppLog("[INIT] cmd " + std::to_string(i + 1) + " -> (no response)");
    }

    AppLog("[INIT] Init sequence done (" + std::to_string(sent) + "/" +
           std::to_string(PROCON2_INIT_SEQ.size()) + " sent) — controller should now stream input");
    return sent > 0;
}

// ─── HID interface ───────────────────────────────────────────────────────────

static USHORT g_hidInputReportLen  = 64;
static USHORT g_hidOutputReportLen = 64;
// True when the HID handle was opened with no sharing, which keeps every other
// process (games included) from reading the physical controller.
static bool   g_hidExclusive       = false;
static std::string g_hidPath;

static HANDLE FindHidDevice(USHORT pid) {
    GUID hidGuid;
    HidD_GetHidGuid(&hidGuid);

    HDEVINFO devInfo = SetupDiGetClassDevs(&hidGuid, nullptr, nullptr,
                                           DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (devInfo == INVALID_HANDLE_VALUE) {
        AppLog("[HID] SetupDiGetClassDevs failed err=" + std::to_string(GetLastError()));
        return INVALID_HANDLE_VALUE;
    }

    HANDLE      found = INVALID_HANDLE_VALUE;
    std::string foundPath;
    SP_DEVICE_INTERFACE_DATA ifData = {}; ifData.cbSize = sizeof(ifData);

    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(devInfo, nullptr, &hidGuid, i, &ifData); i++) {
        DWORD needed = 0;
        SetupDiGetDeviceInterfaceDetail(devInfo, &ifData, nullptr, 0, &needed, nullptr);
        if (!needed) continue;
        auto* detail = (PSP_DEVICE_INTERFACE_DETAIL_DATA)malloc(needed);
        if (!detail) continue;
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA);

        if (SetupDiGetDeviceInterfaceDetail(devInfo, &ifData, detail, needed, nullptr, nullptr)) {
            HANDLE h = CreateFile(detail->DevicePath, GENERIC_READ | GENERIC_WRITE,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                HIDD_ATTRIBUTES attrs = {}; attrs.Size = sizeof(attrs);
                if (HidD_GetAttributes(h, &attrs) &&
                    attrs.VendorID == SWITCH_VID && attrs.ProductID == pid) {
                    PHIDP_PREPARSED_DATA pp = nullptr;
                    if (HidD_GetPreparsedData(h, &pp)) {
                        HIDP_CAPS caps = {};
                        if (HidP_GetCaps(pp, &caps) == HIDP_STATUS_SUCCESS) {
                            g_hidInputReportLen  = caps.InputReportByteLength;
                            g_hidOutputReportLen = caps.OutputReportByteLength;
                            AppLog("[HID] Found controller (PID=0x" +
                                   [&]{ std::ostringstream o; o << std::hex << pid; return o.str(); }() +
                                   "). InputLen=" + std::to_string(caps.InputReportByteLength) +
                                   " OutputLen=" + std::to_string(caps.OutputReportByteLength));
                        }
                        HidD_FreePreparsedData(pp);
                    }
                    found     = h;
                    foundPath = detail->DevicePath;
                    free(detail);
                    break;
                }
                CloseHandle(h);
            }
        }
        free(detail);
    }

    SetupDiDestroyDeviceInfoList(devInfo);
    if (found == INVALID_HANDLE_VALUE) return found;

    // Reopen with no sharing. While we hold the device exclusively Windows lets
    // no other process read it, so games see only the virtual pad instead of
    // flip-flopping between it and the physical controller. Not always
    // grantable — when the OS gamepad stack already holds a handle we keep
    // shared access and both devices stay visible to games.
    CloseHandle(found);
    g_hidPath = foundPath;
    found = CreateFile(foundPath.c_str(), GENERIC_READ | GENERIC_WRITE,
                       0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (found != INVALID_HANDLE_VALUE) {
        g_hidExclusive = true;
        AppLog("[HID] Opened exclusively — physical controller hidden from other apps.");
        return found;
    }

    AppLog("[HID] Exclusive open refused (err=" + std::to_string(GetLastError()) +
           ") — falling back to shared access. Games will also see the physical controller.");
    g_hidExclusive = false;
    found = CreateFile(foundPath.c_str(), GENERIC_READ | GENERIC_WRITE,
                       FILE_SHARE_READ | FILE_SHARE_WRITE,
                       nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (found == INVALID_HANDLE_VALUE)
        AppLog("[HID] Shared reopen failed err=" + std::to_string(GetLastError()));
    return found;
}

// Keep the event, buffer and OVERLAPPED alive until the driver completes the request.
static DWORD FinishIo(HANDLE file, OVERLAPPED& ov, BOOL started, DWORD timeout, DWORD& bytes) {
    if (!started && GetLastError() != ERROR_IO_PENDING) return GetLastError();
    DWORD wait = WaitForSingleObject(ov.hEvent, timeout);
    if (wait != WAIT_OBJECT_0) CancelIoEx(file, &ov);
    if (GetOverlappedResult(file, &ov, &bytes, TRUE)) return ERROR_SUCCESS;
    DWORD error = GetLastError();
    return wait == WAIT_TIMEOUT && error == ERROR_OPERATION_ABORTED ? ERROR_TIMEOUT : error;
}

static bool ProbeInput(HANDLE file, WINUSB_INTERFACE_HANDLE iface, BYTE pipe, DWORD size, DWORD timeout) {
    std::vector<uint8_t> buf(size);
    OVERLAPPED ov{};
    ov.hEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);
    if (!ov.hEvent) return false;
    DWORD bytes = 0;
    BOOL started = iface ? WinUsb_ReadPipe(iface, pipe, buf.data(), size, nullptr, &ov)
                         : ReadFile(file, buf.data(), size, nullptr, &ov);
    DWORD error = FinishIo(file, ov, started, timeout, bytes);
    CloseHandle(ov.hEvent);
    return error == ERROR_SUCCESS && bytes > 0;
}
static bool WaitForHidInput(HANDLE file, int timeout) {
    return ProbeInput(file, nullptr, 0, std::max<USHORT>(64, g_hidInputReportLen), timeout);
}
static bool WaitForRawInput(int timeout) {
    return g_rawDev && g_rawPipeIn && ProbeInput(g_rawFile, g_rawDev, g_rawPipeIn, 64, timeout);
}

// ─── ProCon1 (Switch 1) USB handshake — beta ─────────────────────────────────
//
// Classic, well-documented Nintendo protocol: USB commands via report 0x80,
// then subcommands via report 0x01 to enable full 0x30 reports + IMU.

static bool ProCon1WriteReport(HANDLE hDev, const uint8_t* data, size_t len) {
    // WinUSB path: the HID class driver isn't bound, so there is no file handle
    // to WriteFile to — reports go out over the interrupt OUT pipe, or a control
    // SET_REPORT when the interface exposes no OUT endpoint.
    if (g_rawDev) {
        uint8_t rep[64] = {0};
        memcpy(rep, data, std::min(len, sizeof(rep)));
        ULONG w = 0;
        BOOL ok;
        if (g_rawPipeOut) {
            ok = WinUsb_WritePipe(g_rawDev, g_rawPipeOut, rep, sizeof(rep), &w, nullptr);
        } else {
            WINUSB_SETUP_PACKET sp = {};
            sp.RequestType = 0x21;                            // host→device, class, interface
            sp.Request     = 0x09;                            // SET_REPORT
            sp.Value       = (USHORT)(0x0200 | rep[0]);       // output report, id from the payload
            sp.Index       = 0;
            sp.Length      = sizeof(rep);
            ok = WinUsb_ControlTransfer(g_rawDev, sp, rep, sizeof(rep), &w, nullptr);
        }
        if (!ok) AppLog("[PC1] WinUSB write failed err=" + std::to_string(GetLastError()));
        return ok != FALSE;
    }

    std::vector<uint8_t> buf(std::max((USHORT)64, g_hidOutputReportLen), 0);
    memcpy(buf.data(), data, std::min(len, buf.size()));
    OVERLAPPED ov = {}; ov.hEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);
    BOOL ok = WriteFile(hDev, buf.data(), (DWORD)buf.size(), nullptr, &ov);
    if (!ok && GetLastError() == ERROR_IO_PENDING) {
        DWORD d = 0; ok = FinishIo(hDev, ov, FALSE, 1000, d) == ERROR_SUCCESS;
    }
    CloseHandle(ov.hEvent);
    if (!ok) AppLog("[PC1] write failed err=" + std::to_string(GetLastError()));
    return ok != FALSE;
}

static void ProCon1Handshake(HANDLE hDev, bool overUsb) {
    AppLog(overUsb ? "[PC1] Sending Switch 1 Pro Controller USB handshake..."
                   : "[PC1] Sending Switch 1 Pro Controller subcommands (Bluetooth)...");
    static uint8_t timer = 0;
    auto subcmd = [&](uint8_t id, uint8_t arg) {
        // report 0x01, timer, neutral rumble x2, subcommand, argument
        uint8_t b[12] = {0x01, (uint8_t)(timer++ & 0x0F),
                         0x00, 0x01, 0x40, 0x40, 0x00, 0x01, 0x40, 0x40, id, arg};
        ProCon1WriteReport(hDev, b, sizeof(b));
        Sleep(50);
    };

    if (overUsb) {
        // 0x80-report commands exist only on the USB transport
        const uint8_t handshake[2] = {0x80, 0x02};
        const uint8_t hidOnly[2]   = {0x80, 0x04};
        ProCon1WriteReport(hDev, handshake, 2); Sleep(50);
        ProCon1WriteReport(hDev, hidOnly, 2);   Sleep(50);
    }

    subcmd(0x03, 0x30); // full input reports (0x30)
    subcmd(0x40, 0x01); // enable IMU
    subcmd(0x30, 0x01); // player 1 LED
    AppLog("[PC1] Handshake done — expecting 0x30 reports");
}

// ─── Bluetooth LE (ProCon2 wireless) ─────────────────────────────────────────
//
// Ported from the original joycon2cpp BLE implementation (git HEAD). The
// controller advertises Nintendo manufacturer data; input arrives as GATT
// notifications whose payload uses the same layout as the 0x30 report family
// (buttons at [3..8], sticks at [10..15], IMU further in) — so the existing
// decoders work unchanged.

namespace WBT = winrt::Windows::Devices::Bluetooth;
namespace WBA = winrt::Windows::Devices::Bluetooth::Advertisement;
namespace WGA = winrt::Windows::Devices::Bluetooth::GenericAttributeProfile;
namespace WSS = winrt::Windows::Storage::Streams;

constexpr uint16_t NINTENDO_MFG_ID = 1363;
static const std::vector<uint8_t> NINTENDO_MFG_PREFIX = {0x01, 0x00, 0x03, 0x7E};
static const wchar_t* BLE_INPUT_UUID = L"ab7de9be-89fe-49ad-828f-118f09df7fd2";
// Both Pro-specific reports have Power Info at offset 1 (no report ID on BLE).
static const wchar_t* BLE_POWER_UUID = L"7492866c-ec3e-4619-8258-32755ffcc0f9";
static const wchar_t* BLE_PRO_REPORT_UUID = L"7492866c-ec3e-4619-8258-32755ffcc0f8";
static const wchar_t* BLE_WRITE_UUID = L"649d4ac9-8eb7-4e6c-af44-1ea54fe5f005";
// Pro Controller 2 vibration characteristic (protocol research: Switch2Connect)
static const wchar_t* BLE_VIB_UUID   = L"cc483f51-9258-427d-a939-630c31f72b05";

static WBT::BluetoothLEDevice  g_bleDevice{nullptr};
static WGA::GattCharacteristic g_bleInput{nullptr};
static WGA::GattCharacteristic g_blePower{nullptr};
static std::jthread            g_batteryThread;
static WGA::GattCharacteristic g_bleWrite{nullptr};
static WGA::GattCharacteristic g_bleVib{nullptr};
static winrt::event_token      g_bleToken{};
static winrt::event_token      g_bleLinkToken{};
static std::atomic<unsigned>   g_bleGeneration{0};
static std::atomic<bool>       g_bleNeutralSent{false};

// Scan for a Switch 2 controller in pairing mode and grab its GATT chars.
static bool BleConnect() {
    auto setStatus = [](const std::string& s) { SetStatus(s); AppLog("[BLE] " + s); };

    struct ScanResult {
        std::mutex mutex;
        std::condition_variable ready;
        uint64_t address = 0;
    };
    auto scan = std::make_shared<ScanResult>();
    WBA::BluetoothLEAdvertisementWatcher watcher;
    auto subscription = watcher.Received(winrt::auto_revoke, [scan](auto const&, auto const& args) {
        for (auto const& section : args.Advertisement().ManufacturerData()) {
            if (section.CompanyId() != NINTENDO_MFG_ID) continue;
            auto reader = WSS::DataReader::FromBuffer(section.Data());
            std::vector<uint8_t> data(reader.UnconsumedBufferLength());
            reader.ReadBytes(data);
            if (data.size() < NINTENDO_MFG_PREFIX.size() ||
                !std::equal(NINTENDO_MFG_PREFIX.begin(), NINTENDO_MFG_PREFIX.end(), data.begin())) continue;
            std::lock_guard lock(scan->mutex);
            if (!scan->address) scan->address = args.BluetoothAddress();
            scan->ready.notify_one();
            break;
        }
    });
    watcher.ScanningMode(WBA::BluetoothLEScanningMode::Active);
    watcher.Start();
    setStatus("Scanning... hold the SYNC button on the controller");
    uint64_t address;
    {
        std::unique_lock lock(scan->mutex);
        auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (!scan->address && !g_cancelConnect && std::chrono::steady_clock::now() < end)
            scan->ready.wait_for(lock, std::chrono::milliseconds(100));
        address = scan->address;
    }
    watcher.Stop();
    if (!address || g_cancelConnect) return false;
    auto device = WBT::BluetoothLEDevice::FromBluetoothAddressAsync(address).get();
    if (!device || g_cancelConnect) return false;

    setStatus("Controller found, fetching GATT services...");
    WGA::GattDeviceServicesResult sr{nullptr};
    for (int att = 1; att <= 10 && !g_cancelConnect; ++att) {
        sr = device.GetGattServicesAsync(WBT::BluetoothCacheMode::Uncached).get();
        if (sr.Status() == WGA::GattCommunicationStatus::Success) break;
        setStatus("Retrying GATT (" + std::to_string(att) + "/10)...");
        Sleep(500);
    }
    if (!sr || sr.Status() != WGA::GattCommunicationStatus::Success) {
        setStatus("Failed to get GATT services — remove the device in Windows Bluetooth settings and retry.");
        return false;
    }

    WGA::GattCharacteristic inputCh{nullptr}, writeCh{nullptr}, vibCh{nullptr};
    WGA::GattCharacteristic powerCh{nullptr}, proReportCh{nullptr};
    for (auto svc : sr.Services()) {
        auto cr = svc.GetCharacteristicsAsync().get();
        if (cr.Status() != WGA::GattCommunicationStatus::Success) continue;
        for (auto ch : cr.Characteristics()) {
            if (ch.Uuid() == winrt::guid(BLE_INPUT_UUID)) inputCh = ch;
            if (ch.Uuid() == winrt::guid(BLE_POWER_UUID)) powerCh = ch;
            if (ch.Uuid() == winrt::guid(BLE_PRO_REPORT_UUID)) proReportCh = ch;
            if (ch.Uuid() == winrt::guid(BLE_WRITE_UUID)) writeCh = ch;
            if (ch.Uuid() == winrt::guid(BLE_VIB_UUID))   vibCh   = ch;
        }
    }
    if (!inputCh || !writeCh) {
        setStatus("Required GATT characteristics not found — re-pair the controller.");
        return false;
    }

    try {
        device.RequestPreferredConnectionParameters(
            WBT::BluetoothLEPreferredConnectionParameters::ThroughputOptimized());
    } catch (...) {}

    g_bleDevice = device;
    g_bleInput  = inputCh;
    g_blePower  = powerCh ? powerCh : proReportCh;
    g_bleWrite  = writeCh;
    g_bleVib    = vibCh;
    AppLog(vibCh ? "[BLE] Vibration characteristic found — rumble available"
                 : "[BLE] Vibration characteristic not found — rumble disabled");
    setStatus("Bluetooth connected!");
    return true;
}

static void BleWriteCmd(const std::vector<uint8_t>& cmd) {
    WSS::DataWriter w;
    w.WriteBytes(cmd);
    if (g_bleWrite.WriteValueAsync(w.DetachBuffer(), WGA::GattWriteOption::WriteWithoutResponse).get()
            != WGA::GattCommunicationStatus::Success)
        throw winrt::hresult_error(E_FAIL, L"Controller initialization command failed.");
    Sleep(50);
}

// IMU enable + player 1 LED (same commands the original BLE app sent).
static void BleInitController() {
    AppLog("[BLE] Enabling IMU + player LED...");
    BleWriteCmd({0x0c,0x91,0x01,0x02,0x00,0x04,0x00,0x00, 0xFF, 0x00,0x00,0x00}); Sleep(450);
    BleWriteCmd({0x0c,0x91,0x01,0x04,0x00,0x04,0x00,0x00, 0xFF, 0x00,0x00,0x00}); Sleep(450);
    BleWriteCmd({0x09,0x91,0x01,0x07,0x00,0x08,0x00,0x00, 0x01, 0x00,0x00,0x00,0x00,0x00,0x00,0x00});
}

// These notify-only reports arrive at gamepad polling rates. Briefly sample
// their two-byte header and leave the main input/motion subscription alone.
static void PollBleBattery(std::stop_token stop, WGA::GattCharacteristic power) {
    struct Sample {
        std::mutex mutex;
        std::condition_variable_any ready;
        int level = -1;
    };
    auto sample = std::make_shared<Sample>();
    using Cccd = WGA::GattClientCharacteristicConfigurationDescriptorValue;
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        auto handler = power.ValueChanged(winrt::auto_revoke, [sample](auto const&, auto const& event) {
            auto data = event.CharacteristicValue();
            if (data.Length() < 2) return;
            auto reader = WSS::DataReader::FromBuffer(data);
            reader.ReadByte(); // report counter
            const int level = Switch2BatteryLevel(reader.ReadByte());
            if (level < 0) return;
            std::lock_guard lock(sample->mutex);
            sample->level = level;
            sample->ready.notify_one();
        });
        while (!stop.stop_requested()) {
            {
                std::lock_guard lock(sample->mutex);
                sample->level = -1;
            }
            const auto status = power.WriteClientCharacteristicConfigurationDescriptorAsync(Cccd::Notify).get();
            if (status == WGA::GattCommunicationStatus::Success) {
                {
                    std::unique_lock lock(sample->mutex);
                    sample->ready.wait_for(lock, stop, std::chrono::seconds(2),
                                           [&] { return sample->level >= 0; });
                    g_batteryLevel.store(sample->level);
                }
                if (power.WriteClientCharacteristicConfigurationDescriptorAsync(Cccd::None).get()
                    != WGA::GattCommunicationStatus::Success) break;
            } else {
                g_batteryLevel.store(-1);
            }
            std::unique_lock lock(sample->mutex);
            sample->ready.wait_for(lock, stop, std::chrono::seconds(30), [] { return false; });
        }
    } catch (winrt::hresult_error const&) {
        AppLog("[BLE] Battery notifications unavailable.");
    }
    g_batteryLevel.store(-1);
}

static void BleDisconnect() {
    if (g_batteryThread.joinable()) {
        g_batteryThread.request_stop();
        g_batteryThread.join();
    }
    try {
        if (g_bleInput) {
            g_bleInput.ValueChanged(g_bleToken);
            g_bleInput.WriteClientCharacteristicConfigurationDescriptorAsync(
                WGA::GattClientCharacteristicConfigurationDescriptorValue::None).get();
        }
    } catch (...) {}
    ++g_bleGeneration;
    try {
        if (g_bleDevice) {
            if (g_bleLinkToken.value) g_bleDevice.ConnectionStatusChanged(g_bleLinkToken);
            g_bleDevice.Close();
        }
    } catch (...) {}
    g_bleLinkToken = {};
    g_bleInput  = nullptr;
    g_blePower  = nullptr;
    g_bleWrite  = nullptr;
    g_bleVib    = nullptr;
    g_bleDevice = nullptr;
    g_bleToken  = {};
}

// ─── Rumble (virtual pad → controller haptics) ──────────────────────────────
//
// Switch 2 haptic frame: 40-bit little-endian value packed into 5 bytes
// (encoding from Switch2Connect's VibrationData):
//   bits 0-8   low-band frequency   (default 0x0E1)
//   bit  9     low-band tone enable
//   bits 10-19 low-band amplitude   (0..0x3FF)  ← Xbox "large" motor
//   bits 20-28 high-band frequency  (default 0x1E1)
//   bit  29    high-band tone enable
//   bits 30-39 high-band amplitude  (0..0x3FF)  ← Xbox "small" motor

static void EncodeHapticFrame(uint8_t lgMotor, uint8_t smMotor, uint8_t out[5]) {
    auto amp10 = [](uint8_t v) -> uint64_t {
        return (uint64_t)((v / 255.0f) * 0x3FF) & 0x3FF;
    };
    uint64_t val = 0;
    val |= (uint64_t)0x0E1;                 // LF frequency
    val |= amp10(lgMotor) << 10;            // LF amplitude
    val |= (uint64_t)0x1E1 << 20;           // HF frequency
    val |= amp10(smMotor) << 30;            // HF amplitude
    for (int i = 0; i < 5; i++) out[i] = (uint8_t)((val >> (8 * i)) & 0xFF);
}

// Send one haptic frame over whichever transport is active.
static bool SendHaptic(const uint8_t frame[5], uint8_t counter) {
    // USB HID output report 0x02 (procon2tool format): counter+frame twice
    uint8_t rep[64] = {0};
    rep[0]  = 0x02;
    rep[1]  = 0x50 | (counter & 0x0F);
    memcpy(&rep[2], frame, 5);
    rep[17] = rep[1];
    memcpy(&rep[18], frame, 5);

    switch (g_inputSource) {
    case InputSource::Hid: {
        if (g_hidDevice == INVALID_HANDLE_VALUE) return false;
        DWORD len = std::max((USHORT)64, g_hidOutputReportLen);
        std::vector<uint8_t> buf(rep, rep + 64);
        buf.resize(len, 0);
        OVERLAPPED ov = {}; ov.hEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);
        BOOL ok = WriteFile(g_hidDevice, buf.data(), len, nullptr, &ov);
        if (!ok && GetLastError() == ERROR_IO_PENDING) {
            DWORD d = 0; ok = FinishIo(g_hidDevice, ov, FALSE, 500, d) == ERROR_SUCCESS;
        }
        CloseHandle(ov.hEvent);
        return ok != FALSE;
    }
    case InputSource::RawHid: {
        if (!g_rawDev) return false;
        if (g_rawPipeOut) {   // interrupt OUT if the interface has one
            ULONG w = 0;
            return WinUsb_WritePipe(g_rawDev, g_rawPipeOut, rep, 64, &w, nullptr) != FALSE;
        }
        // fall back to HID SET_REPORT over the control pipe
        WINUSB_SETUP_PACKET sp = {};
        sp.RequestType = 0x21;      // host→device, class, interface
        sp.Request     = 0x09;      // SET_REPORT
        sp.Value       = 0x0202;    // output report, id 0x02
        sp.Index       = 0;
        sp.Length      = 64;
        ULONG w = 0;
        return WinUsb_ControlTransfer(g_rawDev, sp, rep, 64, &w, nullptr) != FALSE;
    }
    case InputSource::Ble: {
        if (!g_bleVib) return false;
        // BLE payload: 0x00 + [counter | frame x3] for left motor, same for right
        try {
            uint8_t block[16];
            block[0] = 0x50 | (counter & 0x0F);
            memcpy(&block[1],  frame, 5);
            memcpy(&block[6],  frame, 5);
            memcpy(&block[11], frame, 5);
            std::vector<uint8_t> payload;
            payload.push_back(0x00);
            payload.insert(payload.end(), block, block + 16);
            payload.insert(payload.end(), block, block + 16);
            WSS::DataWriter w;
            w.WriteBytes(payload);
            g_bleVib.WriteValueAsync(w.DetachBuffer(), WGA::GattWriteOption::WriteWithoutResponse).get();
            return true;
        } catch (...) { return false; }
    }
    default:
        return false;   // bulk mode: no known haptic path
    }
}

// Background thread: keeps re-sending the current rumble state (the controller
// needs a steady stream while vibrating) and sends one stop frame on release.
static void RumbleLoop() {
    AppLog("[RUMBLE] Thread started");
    uint8_t ctr = 0;
    bool wasActive = false;
    int failLog = 0;
    while (g_running.load(std::memory_order_acquire)) {
        const uint8_t L = g_rumbleLarge.load(std::memory_order_relaxed);
        const uint8_t S = g_rumbleSmall.load(std::memory_order_relaxed);
        const bool on = (g_rumbleEnabled || g_rumbleTest.load(std::memory_order_relaxed)) &&
                        g_model == ControllerModel::ProCon2 &&   // ProCon1 uses a different (HD rumble) encoding
                        (L || S);
        if (on) {
            uint8_t f[5];
            EncodeHapticFrame(L, S, f);
            if (!SendHaptic(f, ctr++) && failLog++ < 3)
                AppLog("[RUMBLE] send failed (transport does not accept haptics?)");
            wasActive = true;
        } else if (wasActive) {
            uint8_t zero[5] = {0};
            SendHaptic(zero, ctr++);
            wasActive = false;
        }
        Sleep(15);
    }
    if (wasActive) { uint8_t zero[5] = {0}; SendHaptic(zero, ctr); }
    AppLog("[RUMBLE] Thread stopped");
}

// ─── ProCon1 (Switch 1) 0x30 report decoding ─────────────────────────────────
//
// The Switch 1 layout differs from Switch 2: buttons are 3 bytes at [3..5],
// sticks are 12-bit packed at [6..8] (left) and [9..11] (right). Feeding these
// reports into the Switch 2 decoder produces garbage, hence dedicated decoders.
// Bit layout per the dekuNukem reverse-engineering docs:
//   [3]: 0x01 Y  0x02 X  0x04 B  0x08 A  0x40 R  0x80 ZR
//   [4]: 0x01 Minus 0x02 Plus 0x04 RStick 0x08 LStick 0x10 Home 0x20 Capture
//   [5]: 0x01 Down 0x02 Up 0x04 Right 0x08 Left 0x40 L 0x80 ZL

static XUSB_REPORT DecodeProCon1Xbox(const std::vector<uint8_t>& b, const Sticks& sticks) {
    XUSB_REPORT r{};
    XUSB_REPORT_INIT(&r);
    if (b.size() < 12) return r;

    uint8_t b3 = b[3], b4 = b[4], b5 = b[5];
    if (b3 & 0x08) r.wButtons |= XUSB_GAMEPAD_A;
    if (b3 & 0x04) r.wButtons |= XUSB_GAMEPAD_B;
    if (b3 & 0x02) r.wButtons |= XUSB_GAMEPAD_X;
    if (b3 & 0x01) r.wButtons |= XUSB_GAMEPAD_Y;
    if (b3 & 0x40) r.wButtons |= XUSB_GAMEPAD_RIGHT_SHOULDER;
    if (b3 & 0x80) r.bRightTrigger = 255;
    if (b4 & 0x01) r.wButtons |= XUSB_GAMEPAD_BACK;    // Minus
    if (b4 & 0x02) r.wButtons |= XUSB_GAMEPAD_START;   // Plus
    if (b4 & 0x04) r.wButtons |= XUSB_GAMEPAD_RIGHT_THUMB;
    if (b4 & 0x08) r.wButtons |= XUSB_GAMEPAD_LEFT_THUMB;
    if (b4 & 0x10) r.wButtons |= XUSB_GAMEPAD_GUIDE;
    if (b5 & 0x01) r.wButtons |= XUSB_GAMEPAD_DPAD_DOWN;
    if (b5 & 0x02) r.wButtons |= XUSB_GAMEPAD_DPAD_UP;
    if (b5 & 0x04) r.wButtons |= XUSB_GAMEPAD_DPAD_RIGHT;
    if (b5 & 0x08) r.wButtons |= XUSB_GAMEPAD_DPAD_LEFT;
    if (b5 & 0x40) r.wButtons |= XUSB_GAMEPAD_LEFT_SHOULDER;
    if (b5 & 0x80) r.bLeftTrigger = 255;

    SetSticks(r,sticks);
    return r;
}

static DS4_REPORT_EX DecodeProCon1DS4(const std::vector<uint8_t>& b, const Sticks& sticks) {
    DS4_REPORT_EX r{};
    DS4_REPORT_INIT(reinterpret_cast<PDS4_REPORT>(&r.Report));
    if (b.size() < 12) return r;

    uint8_t b3 = b[3], b4 = b[4], b5 = b[5];
    // Positional mapping (bottom→Cross, right→Circle, left→Square, top→Triangle)
    if (b3 & 0x04) r.Report.wButtons |= DS4_BUTTON_CROSS;     // B
    if (b3 & 0x08) r.Report.wButtons |= DS4_BUTTON_CIRCLE;    // A
    if (b3 & 0x01) r.Report.wButtons |= DS4_BUTTON_SQUARE;    // Y
    if (b3 & 0x02) r.Report.wButtons |= DS4_BUTTON_TRIANGLE;  // X
    if (b3 & 0x40) r.Report.wButtons |= DS4_BUTTON_SHOULDER_RIGHT;
    if (b3 & 0x80) { r.Report.bTriggerR = 255; r.Report.wButtons |= DS4_BUTTON_TRIGGER_RIGHT; }
    if (b4 & 0x01) r.Report.wButtons |= DS4_BUTTON_SHARE;     // Minus
    if (b4 & 0x02) r.Report.wButtons |= DS4_BUTTON_OPTIONS;   // Plus
    if (b4 & 0x04) r.Report.wButtons |= DS4_BUTTON_THUMB_RIGHT;
    if (b4 & 0x08) r.Report.wButtons |= DS4_BUTTON_THUMB_LEFT;
    if (b4 & 0x10) r.Report.bSpecial |= DS4_SPECIAL_BUTTON_PS;        // Home
    if (b5 & 0x40) r.Report.wButtons |= DS4_BUTTON_SHOULDER_LEFT;
    if (b5 & 0x80) { r.Report.bTriggerL = 255; r.Report.wButtons |= DS4_BUTTON_TRIGGER_LEFT; }

    bool up = b5 & 0x02, down = b5 & 0x01, left = b5 & 0x08, right = b5 & 0x04;
    uint8_t dpad = DS4_BUTTON_DPAD_NONE;
    if      (up && left)    dpad = DS4_BUTTON_DPAD_NORTHWEST;
    else if (up && right)   dpad = DS4_BUTTON_DPAD_NORTHEAST;
    else if (down && left)  dpad = DS4_BUTTON_DPAD_SOUTHWEST;
    else if (down && right) dpad = DS4_BUTTON_DPAD_SOUTHEAST;
    else if (up)            dpad = DS4_BUTTON_DPAD_NORTH;
    else if (down)          dpad = DS4_BUTTON_DPAD_SOUTH;
    else if (left)          dpad = DS4_BUTTON_DPAD_WEST;
    else if (right)         dpad = DS4_BUTTON_DPAD_EAST;
    DS4_SET_DPAD(reinterpret_cast<PDS4_REPORT>(&r.Report), (DS4_DPAD_DIRECTIONS)dpad);

    SetSticks(r,sticks);
    return r;
}

// ─── Read thread ─────────────────────────────────────────────────────────────

static void SendNeutral(PVIGEM_CLIENT vigem, PVIGEM_TARGET pad) {
    if (g_target == EmulationTarget::DualShock4) {
        DS4_REPORT_EX r{};
        DS4_REPORT_INIT(reinterpret_cast<PDS4_REPORT>(&r.Report));
        vigem_target_ds4_update_ex(vigem, pad, r);
    } else {
        XUSB_REPORT r{};
        XUSB_REPORT_INIT(&r);
        vigem_target_x360_update(vigem, pad, r);
    }
}

static void ReadLoop(HANDLE hDev, PVIGEM_CLIENT vigem) {
    UsbProMotion usbMotion;
    const InputSource src = g_inputSource;
    const bool hidClass = (src == InputSource::Hid);
    AppLog(src == InputSource::Bulk   ? "[READ] Thread started — bulk mode (vendor pipe)" :
           src == InputSource::RawHid ? "[READ] Thread started — raw HID mode (interrupt pipe via WinUSB)"
                                      : "[READ] Thread started — HID mode, InputLen=" + std::to_string(g_hidInputReportLen));

    WINUSB_INTERFACE_HANDLE wuIface = (src == InputSource::Bulk) ? g_usbIface : g_rawDev;
    HANDLE file = hidClass ? hDev : (src == InputSource::Bulk ? g_usbFile : g_rawFile);
    BYTE                    wuPipe  = (src == InputSource::Bulk) ? g_pipeIn   : g_rawPipeIn;

    const DWORD readBufSize = hidClass ? std::max((USHORT)64, g_hidInputReportLen) : 64;
    std::vector<uint8_t> buf(readBufSize, 0);
    OVERLAPPED ov = {};
    ov.hEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);

    if (!ov.hEvent) { g_transportLost = true; return; }

    int  loggedReports = 0;
    int  unknownLog    = 0;
    int  noDataCount   = 0;
    bool neutralSent   = false;

    std::unique_ptr<RawPadReader> background;
    if (hidClass && !g_hidExclusive) {
        background = std::make_unique<RawPadReader>();
        if (!background->open(g_hidPath)) background.reset();
    }
    bool backgroundConfirmed = false;
    while (g_running.load(std::memory_order_acquire)) {
        DWORD bytesRead = 0;
        DWORD error;
        if (background) {
            error = background->read(buf, bytesRead);
            if (!backgroundConfirmed && error == ERROR_SUCCESS) {
                backgroundConfirmed = true;
                AppLog("[READ] Receiving background input from the selected HID controller.");
            } else if (!backgroundConfirmed && error == ERROR_TIMEOUT && noDataCount >= 3) {
                background.reset();
                AppLog("[READ] Background input unavailable; using the HID handle.");
            }
        } else {
            ResetEvent(ov.hEvent);
            BOOL started = hidClass ? ReadFile(file, buf.data(), readBufSize, nullptr, &ov)
                                    : WinUsb_ReadPipe(wuIface, wuPipe, buf.data(), readBufSize, nullptr, &ov);
            error = FinishIo(file, ov, started, 200, bytesRead);
        }
        if (error == ERROR_TIMEOUT) {
            if (++noDataCount == 10) SetStatus("No input for 2s — press a button on the controller.", "No input detected.");
            continue;
        }
        if (error != ERROR_SUCCESS || !bytesRead) {
            if (g_running.load()) {
                AppLog("[READ] Device input stopped, error=" + std::to_string(error));
                g_transportLost.store(true);
            }
            break;
        }
        if (noDataCount >= 10) SetStatus("Connected — receiving input.");
        noDataCount = 0;

        uint8_t reportId = buf[0];

        // USB includes the report ID before the counter and Power Info byte.
        if (reportId == 0x09 && g_model == ControllerModel::ProCon2 && bytesRead >= 3) {
            g_batteryLevel.store(Switch2BatteryLevel(buf[2]), std::memory_order_relaxed);
        }

        if (loggedReports < 3) {
            // First report dumped in full — helps map undocumented fields (battery over USB?)
            std::ostringstream oss;
            oss << "[READ] #" << ++loggedReports << " ID=0x" << std::hex << (int)reportId
                << " len=" << std::dec << bytesRead << " | "
                << HexDump(buf.data(), bytesRead, loggedReports == 1 ? 64 : 16);
            AppLog(oss.str());
        }

        bool validReport = (reportId == 0x09 || reportId == 0x30 || reportId == 0x31);
        if (!validReport) {
            if (unknownLog++ < 5)
                AppLog("[READ] Skipping report ID=0x" +
                       [&]{ std::ostringstream o; o << std::hex << (int)reportId; return o.str(); }());
            continue;
        }

        std::vector<uint8_t> report(buf.begin(), buf.begin() + bytesRead);

        // Decode first (also while paused — the mockup test view stays live),
        // then remap + forward to the virtual pad only when emulation is on.
        const bool isProCon1 = (g_model == ControllerModel::ProCon1);
        std::lock_guard<std::mutex> padLk(g_padMutex);   // target may swap on the fly
        const bool emuOn = g_emulationOn.load();
        const auto pad = g_pad;
        if (!pad) continue;
        if (bytesRead < (isProCon1 || reportId == 0x09 ? 12u : 16u)) continue;
        const auto& sticks = MonitorInput(report,reportId == 0x09,isProCon1);
        if (!isProCon1 && reportId == 0x09 && g_dsuServer.IsRunning()) {
            if (auto sample = usbMotion.Decode(report)) {
                StreamMotion(GenerateSwitch2ProReport(report, MotionProfile::Raw, &sticks), *sample, true);
            }
        } else {
            usbMotion = {};
        }
        UpdateSystemButtons(DecodeSystemButtons(report.data(), bytesRead, reportId == 0x09, !isProCon1), emuOn);
        const bool useDs4 = (g_target == EmulationTarget::DualShock4);
        if (useDs4) {
            DS4_REPORT_EX dr;
            if (reportId == 0x30 || reportId == 0x31) {
                report.resize(0x40, 0);
                dr = isProCon1 ? DecodeProCon1DS4(report, sticks)
                               : GenerateProControllerReport(report, MotionProfile::Raw, &sticks);
            } else {
                dr = GenerateSwitch2ProReport(report, MotionProfile::Raw, &sticks);
            }
            UpdateLiveDS4(dr);
            if (!emuOn) {
                if (!neutralSent) { SendNeutral(vigem, pad); neutralSent = true; }
                continue;
            }
            neutralSent = false;
            ApplyRemapDS4(dr);
            vigem_target_ds4_update_ex(vigem, pad, dr);
        } else {
            XUSB_REPORT xr;
            if (reportId == 0x30 || reportId == 0x31) {
                report.resize(0x40, 0);
                xr = isProCon1 ? DecodeProCon1Xbox(report, sticks)
                               : GenerateProControllerXboxReport(report, &sticks);
            } else {
                xr = GenerateSwitch2ProXboxReport(report, &sticks);
            }
            UpdateLiveX(xr);
            if (!emuOn) {
                if (!neutralSent) { SendNeutral(vigem, pad); neutralSent = true; }
                continue;
            }
            neutralSent = false;
            ApplyRemapX(xr);
            vigem_target_x360_update(vigem, pad, xr);
        }
    }

    CloseHandle(ov.hEvent);
    AppLog("[READ] Thread stopped");
}

// ─── ViGEm helpers ───────────────────────────────────────────────────────────

static bool InitViGEm() {
    if (g_vigem) return true;
    g_vigem = vigem_alloc();
    if (!g_vigem) { AppLog("[VIGEM] vigem_alloc() returned null — ViGEmBus not installed?"); return false; }
    VIGEM_ERROR err = vigem_connect(g_vigem);
    if (!VIGEM_SUCCESS(err)) {
        AppLog("[VIGEM] vigem_connect() failed, code=" + std::to_string((int)err)
            + " — Is ViGEmBus installed and running?");
        vigem_free(g_vigem); g_vigem = nullptr; return false;
    }
    AppLog("[VIGEM] Connected OK");
    return true;
}

static PVIGEM_TARGET AddVirtualPad(EmulationTarget type = g_target) {
    PVIGEM_TARGET t = (type == EmulationTarget::DualShock4)
        ? vigem_target_ds4_alloc()
        : vigem_target_x360_alloc();
    if (!t) { AppLog("[VIGEM] target alloc failed"); return nullptr; }
    VIGEM_ERROR err = vigem_target_add(g_vigem, t);
    if (!VIGEM_SUCCESS(err)) {
        AppLog("[VIGEM] vigem_target_add() failed, code=" + std::to_string((int)err));
        vigem_target_free(t); return nullptr;
    }
    AppLog(type == EmulationTarget::DualShock4
        ? "[VIGEM] DualShock 4 virtual controller added"
        : "[VIGEM] Xbox 360 virtual controller added");
    return t;
}

// Rumble callbacks — the virtual pad tells us what the game wants
static VOID CALLBACK X360RumbleCb(PVIGEM_CLIENT, PVIGEM_TARGET, UCHAR lgMotor, UCHAR smMotor, UCHAR, LPVOID) {
    g_rumbleLarge.store(lgMotor, std::memory_order_relaxed);
    g_rumbleSmall.store(smMotor, std::memory_order_relaxed);
}
static VOID CALLBACK Ds4RumbleCb(PVIGEM_CLIENT, PVIGEM_TARGET, UCHAR lgMotor, UCHAR smMotor, DS4_LIGHTBAR_COLOR, LPVOID) {
    g_rumbleLarge.store(lgMotor, std::memory_order_relaxed);
    g_rumbleSmall.store(smMotor, std::memory_order_relaxed);
}

#pragma warning(push)
#pragma warning(disable: 4996)   // register_notification is deprecated but fits our needs
static void RegisterRumble(PVIGEM_TARGET t) {
    if (!t || !g_vigem) return;
    if (g_target == EmulationTarget::DualShock4)
        vigem_target_ds4_register_notification(g_vigem, t, Ds4RumbleCb, nullptr);
    else
        vigem_target_x360_register_notification(g_vigem, t, X360RumbleCb, nullptr);
}
static void UnregisterRumble(PVIGEM_TARGET t) {
    if (!t) return;
    if (vigem_target_get_type(t) == DualShock4Wired)
        vigem_target_ds4_unregister_notification(t);
    else
        vigem_target_x360_unregister_notification(t);
    g_rumbleLarge.store(0); g_rumbleSmall.store(0);
}
#pragma warning(pop)

// Swap the virtual pad type while connected (XInput <-> DualShock 4).
static void SwitchTargetLive(EmulationTarget t) {
    std::lock_guard<std::mutex> lk(g_padMutex);
    if (t == g_target && g_pad) return;
    auto replacement = AddVirtualPad(t);
    if (!replacement) {
        SetStatus("Could not switch output. The previous controller is still active.", "Output change failed.");
        return;
    }
    if (g_pad && g_vigem) {
        UnregisterRumble(g_pad);
        vigem_target_remove(g_vigem, g_pad);
        vigem_target_free(g_pad);
        g_pad = nullptr;
    }
    g_target = t;
    g_pad = replacement;
    RegisterRumble(g_pad);
    SaveSettings();
    AppLog(t == EmulationTarget::DualShock4
        ? "[VIGEM] Switched output to DualShock 4"
        : "[VIGEM] Switched output to Xbox 360 (XInput)");
}

// ─── Connection lifecycle ────────────────────────────────────────────────────

static bool StartMotionServer() {
    g_lastMotionTick = 0;
    if (g_dsuServer.Start()) return true;
    SetStatus("Could not start DSU. Check whether UDP port 26760 is in use.", "DSU could not start.");
    return false;
}

static void DoConnect() {
    if (g_disconnectThread.joinable()) g_disconnectThread.join();
    if (g_connectThread.joinable()) g_connectThread.join();
    g_cancelConnect = false;
    g_transportLost = false;
    g_connectError.clear();
    g_screen = AppScreen::Connecting;
    SaveSettings();

    g_connectThread = std::thread([]() {
        const bool pc2 = (g_model == ControllerModel::ProCon2);
        const bool bt  = (g_connMode == ConnectionMode::Bluetooth);
        AppLog(pc2 ? "[CONNECT] Looking for Switch 2 Pro Controller..."
                   : "[CONNECT] Looking for Switch 1 Pro Controller...");

        if (!InitViGEm()) {
            g_connectError = "ViGEmBus not installed or not running. Install the ViGEmBus driver.";
            g_screen = AppScreen::Setup; return;
        }

        HANDLE hDev = INVALID_HANDLE_VALUE;
        g_inputSource = InputSource::None;
        bool usbInitDone = false;

        // ── Bluetooth LE (ProCon2 wireless) ──────────────────────────────────
        if (pc2 && bt) {
            try { winrt::init_apartment(winrt::apartment_type::multi_threaded); } catch (...) {}
            try {
                if (!BleConnect()) {
                    g_connectError = "Controller not found over Bluetooth. Hold the SYNC button "
                                     "(next to the USB port) until the LEDs sweep, then press Connect again.";
                    g_screen = AppScreen::Setup;
                    return;
                }
                if (g_cancelConnect) { BleDisconnect(); return; }
                BleInitController();

                g_pad = AddVirtualPad();
                if (!g_pad) {
                    g_connectError = "Failed to create the virtual controller (ViGEmBus issue).";
                    BleDisconnect();
                    g_screen = AppScreen::Setup;
                    return;
                }
                RegisterRumble(g_pad);

                g_batteryLevel.store(-1);
                g_emulationOn.store(true);
                g_bleNeutralSent.store(false);
                g_running.store(true, std::memory_order_release);
                g_inputSource = InputSource::Ble;

                const unsigned generation = ++g_bleGeneration;
                g_bleLinkToken = g_bleDevice.ConnectionStatusChanged([generation](auto const& sender, auto const&) {
                    std::lock_guard lock(g_padMutex);
                    if (generation == g_bleGeneration && g_running &&
                        sender.ConnectionStatus() == WBT::BluetoothConnectionStatus::Disconnected)
                        g_transportLost = true;
                });
                g_bleToken = g_bleInput.ValueChanged(
                    [generation](WGA::GattCharacteristic const&, WGA::GattValueChangedEventArgs const& a) {
                        if (!g_running.load(std::memory_order_acquire)) return;
                        auto rdr = WSS::DataReader::FromBuffer(a.CharacteristicValue());
                        std::vector<uint8_t> buf(rdr.UnconsumedBufferLength());
                        rdr.ReadBytes(buf);
                        if (buf.size() < 0x3C) return;

                        std::lock_guard<std::mutex> padLk(g_padMutex);
                        if (!g_running || generation != g_bleGeneration) return;

                        const auto& sticks = MonitorInput(buf,false,false);
                        if (g_dsuServer.IsRunning()) {
                            const auto dsu = GenerateProControllerReport(buf, MotionProfile::SwitchEmu, &sticks);
                            StreamMotion(dsu, DsuServer::BluetoothMotion(dsu), false);
                        }
                        const bool emuOn = g_emulationOn.load();
                        if (!g_pad) return;
                        UpdateSystemButtons(DecodeSystemButtons(buf.data(), buf.size(), false, true), emuOn);
                        if (g_target == EmulationTarget::DualShock4) {
                            DS4_REPORT_EX dr = GenerateProControllerReport(buf, MotionProfile::Raw, &sticks);
                            UpdateLiveDS4(dr);
                            if (!emuOn) {
                                if (!g_bleNeutralSent.exchange(true)) SendNeutral(g_vigem, g_pad);
                                return;
                            }
                            g_bleNeutralSent.store(false);
                            ApplyRemapDS4(dr);
                            vigem_target_ds4_update_ex(g_vigem, g_pad, dr);
                        } else {
                            XUSB_REPORT xr = GenerateProControllerXboxReport(buf, &sticks);
                            UpdateLiveX(xr);
                            if (!emuOn) {
                                if (!g_bleNeutralSent.exchange(true)) SendNeutral(g_vigem, g_pad);
                                return;
                            }
                            g_bleNeutralSent.store(false);
                            ApplyRemapX(xr);
                            vigem_target_x360_update(g_vigem, g_pad, xr);
                        }
                    });
                auto status = g_bleInput.WriteClientCharacteristicConfigurationDescriptorAsync(
                    WGA::GattClientCharacteristicConfigurationDescriptorValue::Notify).get();
                if (status != WGA::GattCommunicationStatus::Success)
                    throw winrt::hresult_error(E_FAIL, L"Controller input notification subscription failed.");

                if (g_blePower) g_batteryThread = std::jthread(PollBleBattery, g_blePower);
                g_rumbleThread = std::thread(RumbleLoop);
                SetStatus("Connected via Bluetooth.");
                if (g_dsuEnabled) {
                    std::lock_guard lock(g_padMutex);
                    StartMotionServer();
                }
                AppLog("[CONNECT] Controller running (Bluetooth)!");
                g_screen = AppScreen::Running;
            } catch (winrt::hresult_error const& e) {
                g_connectError = "Bluetooth error: " + winrt::to_string(e.message()) +
                                 " — remove the controller from Windows Bluetooth devices and retry.";
                g_running.store(false);
                if (g_rumbleThread.joinable()) g_rumbleThread.join();
                BleDisconnect();
                std::lock_guard lock(g_padMutex);
                if (g_pad) {
                    UnregisterRumble(g_pad);
                    vigem_target_remove(g_vigem, g_pad);
                    vigem_target_free(g_pad);
                    g_pad = nullptr;
                }
                g_inputSource = InputSource::None;
                g_screen = AppScreen::Setup;
            }
            return;
        }

        if (pc2) {
            // ── Built-in procon2tool step 1: open vendor interface + init ───
            if (OpenVendorInterface(PROCON2_PID)) {
                usbInitDone = SendProcon2InitSequence();
            } else {
                AppLog("[CONNECT] Vendor bulk interface not found — controller may already be "
                       "initialized, or the WinUSB driver is missing on interface 1.");
            }

            // ── Read input: prefer HID class (what Windows/games see) ───────
            hDev = FindHidDevice(PROCON2_PID);
            if (hDev != INVALID_HANDLE_VALUE) {
                AppLog("[CONNECT] HID interface opened — waiting for input stream...");
                if (WaitForHidInput(hDev, usbInitDone ? 3000 : 1500)) {
                    g_inputSource = InputSource::Hid;
                    AppLog("[CONNECT] HID input is streaming!");
                } else {
                    AppLog("[CONNECT] No HID input yet.");
                }
            } else {
                AppLog("[CONNECT] HID class interface not found (WinUSB/Zadig driver on MI_00?).");
            }

            // ── 2nd choice: HID interface bound to WinUSB — interrupt pipe ──
            if (g_inputSource == InputSource::None && g_rawDev != nullptr) {
                AppLog("[CONNECT] Using raw HID input (interrupt pipe on MI_00 via WinUSB)...");
                ULONG timeout = 0; // infinite — read loop handles cancellation
                WinUsb_SetPipePolicy(g_rawDev, g_rawPipeIn, PIPE_TRANSFER_TIMEOUT, sizeof(timeout), &timeout);
                g_inputSource = InputSource::RawHid;
            }

            // ── Last resort: vendor bulk pipe ────────────────────────────────
            if (g_inputSource == InputSource::None && usbInitDone) {
                AppLog("[CONNECT] Falling back to bulk-pipe input...");
                ULONG timeout = 0;
                WinUsb_SetPipePolicy(g_usbIface, g_pipeIn, PIPE_TRANSFER_TIMEOUT, sizeof(timeout), &timeout);
                g_inputSource = InputSource::Bulk;
            }
        } else {
            // ── ProCon1 (Switch 1) ───────────────────────────────────────────
            // Over USB, prefer the WinUSB path: when winusb.sys owns the device
            // Windows' HID stack never enumerates it as a gamepad, so games see
            // only the ViGEm pad instead of flip-flopping between the two.
            // Falls back to the HID class driver (shared — games see both) when
            // WinUSB isn't bound. Bluetooth is BT-HID only, so no WinUSB there.
            if (!bt) {
                OpenVendorInterface(PROCON1_PID);
                if (g_rawDev) {
                    AppLog("[CONNECT] ProCon1 is bound to WinUSB — using the interrupt pipe "
                           "(physical pad stays hidden from games).");
                    ULONG timeout = 0;   // infinite — the read loop handles cancellation
                    WinUsb_SetPipePolicy(g_rawDev, g_rawPipeIn, PIPE_TRANSFER_TIMEOUT,
                                         sizeof(timeout), &timeout);
                    ProCon1Handshake(INVALID_HANDLE_VALUE, true);  // routes over g_rawDev
                    if (WaitForRawInput(3000)) {
                        g_inputSource = InputSource::RawHid;
                        AppLog("[CONNECT] ProCon1 input is streaming (WinUSB)!");
                    } else {
                        AppLog("[CONNECT] No input on the WinUSB pipe — falling back to HID class.");
                        CloseVendorInterface();
                    }
                } else {
                    AppLog("[CONNECT] WinUSB not bound to the ProCon1 — using the HID class driver. "
                           "Games will also see the physical pad; bind WinUSB with Zadig to stop that.");
                }
            }

            // ── HID class fallback (always the path over Bluetooth) ──────────
            // The controller shows up as a standard HID device once paired in
            // Windows settings; the 0x80 USB commands are skipped over BT.
            if (g_inputSource == InputSource::None) {
                hDev = FindHidDevice(PROCON1_PID);
                if (hDev == INVALID_HANDLE_VALUE) {
                    g_connectError = bt
                        ? "Switch 1 Pro Controller not found. Pair it first in Windows Bluetooth settings "
                          "(hold the SYNC button), then press Connect."
                        : "Switch 1 Pro Controller not found. Connect it with a USB cable. "
                          "(If you just bound WinUSB with Zadig, unplug and replug the cable, then retry.)";
                    g_screen = AppScreen::Setup; return;
                }
                ProCon1Handshake(hDev, !bt);
                if (WaitForHidInput(hDev, 3000)) {
                    g_inputSource = InputSource::Hid;
                    AppLog("[CONNECT] ProCon1 input is streaming!");
                }
            }
        }

        if (g_inputSource == InputSource::None) {
            if (hDev != INVALID_HANDLE_VALUE) CloseHandle(hDev);
            CloseVendorInterface();
            g_connectError = pc2
                ? "Controller found but no input stream. Unplug the USB cable, plug it back in "
                  "and press Connect again. If it keeps failing, use the procon2tool button below "
                  "once, then reconnect."
                : "ProCon1 handshake failed — no input stream. Unplug/replug the cable and retry.";
            g_screen = AppScreen::Setup;
            return;
        }

        g_pad = AddVirtualPad();
        if (!g_pad) {
            g_connectError = "Failed to create the virtual controller (ViGEmBus issue).";
            if (hDev != INVALID_HANDLE_VALUE) CloseHandle(hDev);
            CloseVendorInterface();
            g_screen = AppScreen::Setup; return;
        }
        RegisterRumble(g_pad);


        g_hidDevice = hDev;
        switch (g_inputSource) {
            case InputSource::Hid:
                SetStatus(std::string(usbInitDone || !pc2
                    ? "Connected — controller activated automatically."
                    : "Connected — controller was already active.") + (g_hidExclusive
                    ? "  Physical pad is hidden from other apps."
                    : "  Heads-up: Windows still shows the physical pad to games, so button "
                      "prompts may flicker. See the log for how to fix it."));
                break;
            case InputSource::RawHid:
                SetStatus("Connected — activated automatically (WinUSB input path).");
                break;
            default:
                SetStatus("Connected — bulk mode (vendor pipe).");
                break;
        }
        g_batteryLevel.store(-1);
        g_emulationOn.store(true);
        g_running.store(true, std::memory_order_release);
        if (pc2 && g_dsuEnabled) StartMotionServer();
        g_readThread   = std::thread(ReadLoop, hDev, g_vigem);
        g_rumbleThread = std::thread(RumbleLoop);

        AppLog("[CONNECT] Controller running!");
        g_screen = AppScreen::Running;
    });
}

static void DoDisconnect() {
    g_cancelConnect = true;
    if (g_connectThread.joinable()) g_connectThread.join();
    g_running.store(false, std::memory_order_release);
    AppLog("[DISCONNECT] Stopping vibration");
    if (g_hidDevice != INVALID_HANDLE_VALUE) CancelIoEx(g_hidDevice, nullptr);
    // Unblock a synchronous WinUSB rumble write before joining its thread.
    if (g_rumbleThread.joinable()) CancelSynchronousIo(g_rumbleThread.native_handle());
    if (g_inputSource == InputSource::RawHid && g_rawDev && g_rawPipeOut)
        WinUsb_AbortPipe(g_rawDev, g_rawPipeOut);
    if (g_rumbleThread.joinable()) g_rumbleThread.join();   // before transports close
    g_rumbleTest = false;
    AppLog("[DISCONNECT] Stopping controller input");
    if (g_inputSource == InputSource::Ble)
        BleDisconnect();
    if (g_inputSource == InputSource::Bulk && g_usbIface)
        WinUsb_AbortPipe(g_usbIface, g_pipeIn);
    if (g_inputSource == InputSource::RawHid && g_rawDev)
        WinUsb_AbortPipe(g_rawDev, g_rawPipeIn);
    if (g_readThread.joinable()) g_readThread.join();

    CloseVendorInterface();

    if (g_hidDevice != INVALID_HANDLE_VALUE) {
        CloseHandle(g_hidDevice);
        g_hidDevice = INVALID_HANDLE_VALUE;
    }
    AppLog("[DISCONNECT] Removing virtual pad");
    {
        std::lock_guard<std::mutex> lk(g_padMutex);
        g_pendingPrograms.clear();
        UpdateSystemButtons(0, false);
        g_previousSystem = actionBits;
        if (g_pad && g_vigem) {
            SendNeutral(g_vigem, g_pad);
            UnregisterRumble(g_pad);
            vigem_target_remove(g_vigem, g_pad);
            vigem_target_free(g_pad);
            g_pad = nullptr;
        }
    }
    AppLog("[DISCONNECT] Stopping motion streaming");
    g_dsuServer.Stop();
    g_inputSource  = InputSource::None;
    g_hidExclusive = false;
    g_batteryLevel.store(-1);
    ClearLive();
    SaveSettings();
    AppLog("[CONNECT] Disconnected");
}

static void BeginDisconnect() {
    if (g_disconnectThread.joinable()) g_disconnectThread.join();
    g_screen=AppScreen::Disconnecting;
    g_disconnectThread=std::thread([] {
        const HRESULT hr=RoInitialize(RO_INIT_MULTITHREADED);
        DoDisconnect();
        if (SUCCEEDED(hr)) RoUninitialize();
        g_screen=AppScreen::Setup;
    });
}

// ─── D3D11 ───────────────────────────────────────────────────────────────────

static ID3D11Device*           g_pd3dDevice        = nullptr;
static ID3D11DeviceContext*    g_pd3dDeviceContext = nullptr;
static IDXGISwapChain*         g_pSwapChain        = nullptr;
static ID3D11RenderTargetView* g_mainRTV           = nullptr;
static HWND                    g_hwnd              = nullptr;

static void CreateRTV() {
    ID3D11Texture2D* bb = nullptr;
    g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&bb));
    g_pd3dDevice->CreateRenderTargetView(bb, nullptr, &g_mainRTV);
    bb->Release();
}
static void CleanupRTV() { if (g_mainRTV) { g_mainRTV->Release(); g_mainRTV = nullptr; } }

static bool CreateDX11(HWND hwnd) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2; sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60; sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1; sd.Windowed = TRUE; sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    D3D_FEATURE_LEVEL fl;
    if (FAILED(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
        nullptr, 0, D3D11_SDK_VERSION, &sd, &g_pSwapChain, &g_pd3dDevice, &fl, &g_pd3dDeviceContext)))
        return false;
    CreateRTV(); return true;
}
static void CleanupDX11() {
    CleanupRTV();
    if (g_pSwapChain)        { g_pSwapChain->Release();        g_pSwapChain = nullptr; }
    if (g_pd3dDeviceContext) { g_pd3dDeviceContext->Release(); g_pd3dDeviceContext = nullptr; }
    if (g_pd3dDevice)        { g_pd3dDevice->Release();        g_pd3dDevice = nullptr; }
}

constexpr UINT TrayMessage = WM_APP + 1;
static const UINT g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
static bool g_inTray = false;
static bool g_exitAfterDisconnect = false;

static NOTIFYICONDATAW TrayIcon(HWND window) {
    NOTIFYICONDATAW icon{};
    icon.cbSize = sizeof(icon);
    icon.hWnd = window;
    icon.uID = 1;
    return icon;
}

static bool AddTrayIcon(HWND window) {
    auto icon = TrayIcon(window);
    icon.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
    icon.hIcon = reinterpret_cast<HICON>(GetClassLongPtrW(window, GCLP_HICONSM));
    icon.uCallbackMessage = TrayMessage;
    wcscpy_s(icon.szTip, L"connectyourpro");
    if (!Shell_NotifyIconW(NIM_ADD, &icon)) return false;
    icon.uVersion = NOTIFYICON_VERSION_4;
    if (Shell_NotifyIconW(NIM_SETVERSION, &icon)) return true;
    Shell_NotifyIconW(NIM_DELETE, &icon);
    return false;
}

static void RemoveTrayIcon(HWND window) {
    if (!g_inTray) return;
    g_inTray = false;
    auto icon = TrayIcon(window);
    Shell_NotifyIconW(NIM_DELETE, &icon);
}

static void RestoreFromTray(HWND window) {
    RemoveTrayIcon(window);
    ShowWindow(window, SW_RESTORE);
    SetForegroundWindow(window);
}

static void ShowTrayMenu(HWND window, POINT point) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    constexpr UINT open = 1, exitApp = 2;
    AppendMenuW(menu, MF_STRING, open, L"Open connectyourpro");
    AppendMenuW(menu, MF_STRING, exitApp, L"Exit");
    SetMenuDefaultItem(menu, open, FALSE);
    SetForegroundWindow(window);
    UINT command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                  point.x, point.y, 0, window, nullptr);
    DestroyMenu(menu);
    PostMessageW(window, WM_NULL, 0, 0);
    if (command == open) RestoreFromTray(window);
    else if (command == exitApp) PostMessageW(window, WM_CLOSE, 0, 0);
    else {
        auto icon = TrayIcon(window);
        Shell_NotifyIconW(NIM_SETFOCUS, &icon);
    }
}

static LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (g_taskbarCreated && msg == g_taskbarCreated && g_inTray) {
        if (!AddTrayIcon(hWnd)) RestoreFromTray(hWnd);
        return 0;
    }
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) return true;
    switch (msg) {
        case WM_GETMINMAXINFO: {
            auto limits = reinterpret_cast<MINMAXINFO*>(lParam);
            limits->ptMinTrackSize = {470, 360};
            return 0;
        }
        case TrayMessage:
            if (!g_inTray) return 0;
            switch (LOWORD(lParam)) {
                case NIN_SELECT:
                case NIN_KEYSELECT:
                    RestoreFromTray(hWnd);
                    break;
                case WM_CONTEXTMENU: {
                    POINT point{static_cast<short>(LOWORD(wParam)), static_cast<short>(HIWORD(wParam))};
                    if (point.x == -1 && point.y == -1) GetCursorPos(&point);
                    ShowTrayMenu(hWnd, point);
                    break;
                }
            }
            return 0;
        case WM_SIZE:
            if (wParam == SIZE_MINIMIZED && !g_inTray && AddTrayIcon(hWnd)) {
                g_inTray = true;
                ShowWindow(hWnd, SW_HIDE);
            }
            if (g_pd3dDevice && wParam != SIZE_MINIMIZED) {
                RemoveTrayIcon(hWnd);
                CleanupRTV();
                g_pSwapChain->ResizeBuffers(0, (UINT)LOWORD(lParam), (UINT)HIWORD(lParam), DXGI_FORMAT_UNKNOWN, 0);
                CreateRTV();
            }
            return 0;
        case WM_SYSCOMMAND:
            if ((wParam & 0xfff0) == SC_KEYMENU) return 0;
            break;
        case WM_CLOSE:
            if (g_screen==AppScreen::Running || g_screen==AppScreen::Disconnecting) {
                g_exitAfterDisconnect=true;
                if (g_screen==AppScreen::Running) BeginDisconnect();
                return 0;
            }
            break;
        case WM_DESTROY:
            RemoveTrayIcon(hWnd);
            PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

// ─── GUI helpers ─────────────────────────────────────────────────────────────

namespace ui {

static const ImVec4 ACCENT      = {1.00f, 0.45f, 0.42f, 1.f};
static const ImVec4 GREEN       = {0.43f, 0.85f, 0.68f, 1.f};
static const ImVec4 RED         = {1.00f, 0.50f, 0.49f, 1.f};
static const ImVec4 ORANGE      = {1.00f, 0.78f, 0.46f, 1.f};
static const ImVec4 TEXT_MAIN   = {0.97f, 0.96f, 0.95f, 1.f};
static const ImVec4 TEXT_DIM    = {0.71f, 0.74f, 0.81f, 1.f};
static const ImVec4 CARD_BG     = {0.13f, 0.15f, 0.20f, 1.f};
static const ImVec4 CARD_BG_SEL = {0.23f, 0.16f, 0.19f, 1.f};
static const ImVec4 BTN_FILL    = {0.19f, 0.21f, 0.28f, 1.f};
static const ImVec4 BTN_HOVER   = {0.25f, 0.28f, 0.36f, 1.f};
static float g_colW = 0.f;

static void BeginColumn(const char* id, float maxW) {
    auto display = ImGui::GetIO().DisplaySize;
    float width = std::max(1.f, std::min(maxW, display.x - 48.f));
    ImGui::SetCursorPos({(display.x - width) * 0.5f, 16.f});
    ImGui::BeginChild(id, {width, -8.f});
    g_colW = ImGui::GetContentRegionAvail().x;
}
static void EndColumn() { ImGui::EndChild(); }
static void CenterNext(float w) { ImGui::SetCursorPosX(std::max(0.f, (g_colW - w) * 0.5f)); }

static void Section(const char* title) {
    ImGui::PushFont(g_fontBig, 20.f);
    ImGui::TextUnformatted(title);
    ImGui::PopFont();
}
static void Hint(const char* text, ImVec4 color = TEXT_DIM) {
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

static void Header(const char* title) {
    ImGui::AlignTextToFramePadding();
    ImGui::PushFont(g_fontBig, 28.f);
    ImGui::TextUnformatted(title);
    ImGui::PopFont();

    ImGui::PushFont(g_fontBig, 16.f);
    float brandWidth = ImGui::CalcTextSize("connectyour").x + ImGui::CalcTextSize("pro").x;
    ImGui::SameLine(g_colW - brandWidth - 1.f);
    ImGui::TextColored(TEXT_DIM, "connectyour");
    ImGui::SameLine(0, 0);
    ImGui::TextColored(ACCENT, "pro");
    ImGui::PopFont();
    if (const unsigned v=updates::available.load()) {
        ImGui::TextColored(GREEN,"Update %u.%u.%u available",v/1000000,v/1000%1000,v%1000);
        constexpr auto link="Download at connectyour.pro";
        const float space=ImGui::GetStyle().ItemSpacing.x;
        if (ImGui::GetItemRectSize().x+ImGui::CalcTextSize(link).x+space+40<g_colW)
            ImGui::SameLine();
        ImGui::TextLinkOpenURL(link,"https://connectyour.pro/");
        ImGui::SameLine(g_colW-30);
        if (ImGui::SmallButton("x##dismissUpdate")) updates::available=0;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Dismiss until next launch");
    }
    ImGui::Spacing();
}
static bool Card(const char* id, const char* title, const char* subtitle,
                 bool selected, float w, float h) {
    ImGui::PushID(id);
    bool clicked=ImGui::InvisibleButton(title,{w,h},ImGuiButtonFlags_EnableNav);
    bool hovered=ImGui::IsItemHovered();
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImVec2 p=ImGui::GetItemRectMin(), end=ImGui::GetItemRectMax();
    auto* d=ImGui::GetWindowDrawList();
    d->AddRectFilled(p,end,ImGui::GetColorU32(selected ? CARD_BG_SEL : hovered ? BTN_HOVER : CARD_BG),9);
    d->AddRect(p,end,ImGui::GetColorU32(selected ? ACCENT : BTN_HOVER),9,0,selected?1.8f:1.f);
    ImVec2 ring{end.x-17,p.y+18};
    d->AddCircle(ring,6,ImGui::GetColorU32(selected ? ACCENT : TEXT_DIM),16,1.4f);
    if (selected) d->AddCircleFilled(ring,3.2f,ImGui::GetColorU32(ACCENT));
    ImGui::PushFont(g_fontBig,20.f);
    d->AddText({p.x+14,p.y+8},ImGui::GetColorU32(TEXT_MAIN),title);
    ImGui::PopFont();
    d->AddText({p.x+14,p.y+32},ImGui::GetColorU32(TEXT_DIM),subtitle);
    if (ImGui::GetIO().NavVisible && ImGui::IsItemFocused())
        d->AddRect({p.x+3,p.y+3}, {end.x-3,end.y-3}, ImGui::GetColorU32(TEXT_MAIN), 7, 0, 2.f);
    ImGui::PopID();
    return clicked;
}
static bool PrimaryButton(const char* label, float width) {
    ImGui::PushStyleColor(ImGuiCol_Button,ACCENT);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,ImVec4{1.f,.57f,.53f,1.f});
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,ImVec4{.93f,.39f,.39f,1.f});
    ImGui::PushStyleColor(ImGuiCol_Text,ImVec4{.12f,.08f,.10f,1.f});
    ImGui::PushFont(g_fontBig,18.f);
    bool clicked=ImGui::Button(label,{width,42});
    ImGui::PopFont();
    ImGui::PopStyleColor(4);
    return clicked;
}

// Reserve exactly one frame of height, so the labels, glyphs and action buttons
// have the same center line. On narrow windows the actions get a centered row.
static void StatusRow(bool on, const char* connection, const char* output, int level) {
    const ImGuiStyle& style = ImGui::GetStyle();
    const char* state = on ? "Active" : "Paused";
    const float gap = style.ItemSpacing.x;
    const float dividerWidth = 2.f * gap + 1.f;
    const float dotWidth = 10.f + gap;
    constexpr int segments = 9;
    constexpr float cell = 4.f, cellGap = 1.5f, inset = 3.f;
    constexpr float bodyWidth = 2 * inset + segments * cell + (segments - 1) * cellGap;
    constexpr float helpRadius = 8.f;
    const float batteryWidth = bodyWidth + 4.f + gap + 2 * helpRadius;
    const bool hasBattery = level >= 0;
    float infoWidth = dotWidth + ImGui::CalcTextSize(state).x + ImGui::CalcTextSize(connection).x
                    + ImGui::CalcTextSize(output).x + 2.f * dividerWidth;
    if (hasBattery) infoWidth += dividerWidth + batteryWidth;
    const float actionsWidth = ImGui::CalcTextSize(on ? "Pause" : "Resume").x
                             + ImGui::CalcTextSize("Disconnect").x + 4.f * style.FramePadding.x + gap;
    const float available = ImGui::GetContentRegionAvail().x;
    const float left = ImGui::GetCursorPosX();
    const float sectionGap = 3.f * gap;
    bool inlineActions = infoWidth + sectionGap + actionsWidth <= available;
    float rowWidth = inlineActions ? infoWidth + sectionGap + actionsWidth : infoWidth;
    ImGui::SetCursorPosX(left + std::max(0.f, (available - rowWidth) * .5f));
    ImVec2 pos = ImGui::GetCursorScreenPos();
    float frameHeight = ImGui::GetFrameHeight();
    float cy = pos.y + frameHeight * .5f;
    float x = pos.x;
    auto* dl = ImGui::GetWindowDrawList();
    auto label = [&](const char* text, ImVec4 color) {
        auto size = ImGui::CalcTextSize(text);
        dl->AddText({std::round(x), std::round(cy - size.y * .5f)}, ImGui::GetColorU32(color), text);
        x += size.x;
    };
    auto divider = [&] {
        dl->AddLine({x + gap, cy - 5}, {x + gap, cy + 5}, IM_COL32(83,92,108,210));
        x += dividerWidth;
    };
    dl->AddCircleFilled({x + 5.f, cy}, 4.5f, ImGui::GetColorU32(on ? GREEN : ORANGE));
    x += dotWidth;
    label(state, TEXT_MAIN);
    divider();
    label(connection, TEXT_DIM);
    divider();
    label(output, TEXT_DIM);
    if (hasBattery) {
        divider();
        ImGui::Dummy({x - pos.x, frameHeight});
        ImGui::SameLine(0.f, 0.f);
        ImGui::InvisibleButton("Battery level##help", {batteryWidth, frameHeight}, ImGuiButtonFlags_EnableNav);
        const bool showHelp = ImGui::IsItemHovered() || (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible);
        x = ImGui::GetItemRectMin().x;
        const ImU32 outline = ImGui::GetColorU32(TEXT_DIM);
        const ImU32 filled = ImGui::GetColorU32(level <= 1 ? RED : level <= 2 ? ORANGE : GREEN);
        const ImU32 empty = ImGui::GetColorU32(ImGuiCol_TextDisabled, .35f);
        const float batteryY = cy + 1.f;
        dl->AddRect({x,batteryY-7}, {x+bodyWidth,batteryY+7}, outline, 3.f);
        dl->AddRectFilled({x+bodyWidth+1,batteryY-3}, {x+bodyWidth+4,batteryY+3}, outline, 1.f);
        for (int i = 0; i < segments; ++i) {
            const float start = x + inset + i * (cell + cellGap);
            dl->AddRectFilled({start,batteryY-4}, {start+cell,batteryY+4}, i < level ? filled : empty, 1.f);
        }
        const float helpX = x + batteryWidth - helpRadius;
        const ImU32 ink = showHelp ? ImGui::GetColorU32(TEXT_MAIN) : outline;
        dl->AddCircle({helpX,cy}, helpRadius - 1.f, ink);
        const ImVec2 glyph = ImGui::CalcTextSize("?");
        dl->AddText({std::round(helpX-glyph.x*.5f),std::round(cy-glyph.y*.5f)}, ink, "?");
        if (showHelp)
            ImGui::SetTooltip("Battery level: %d of %d\nOne bar per level reported by the controller.\n0 is empty and 9 is the highest level.", level, segments);
    } else {
        ImGui::Dummy({infoWidth, frameHeight});
    }
    if (inlineActions) ImGui::SameLine(0.f, sectionGap);
    else ImGui::SetCursorPosX(left + std::max(0.f, (available - actionsWidth) * .5f));
}

} // namespace ui

static void DrawLog(bool defaultOpen) {
    if (ImGui::CollapsingHeader("Log", defaultOpen ? ImGuiTreeNodeFlags_DefaultOpen : 0)) {
        ImGui::BeginChild("##log", {-1, 160}, true, ImGuiWindowFlags_HorizontalScrollbar);
        std::lock_guard<std::mutex> lk(g_logMutex);
        for (auto& line : g_logLines)
            ImGui::TextUnformatted(line.c_str());
        if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY())
            ImGui::SetScrollHereY(1.f);
        ImGui::EndChild();
    }
}

// ─── Controller mockup (remapping) ───────────────────────────────────────────
//
// Schematic Pro Controller drawn with ImDrawList. Each remappable button is a
// clickable shape showing WHAT IT CURRENTLY OUTPUTS; clicking opens a popup to
// pick a different output. D-pad / sticks / triggers are decorative.

// Tint the vertices of a filled shape while retaining its antialiased edge.
static void ShadePadSurface(ImDrawList* dl, int first, float top, float height, ImU32 light, ImU32 dark) {
    const ImVec4 a = ImGui::ColorConvertU32ToFloat4(light);
    const ImVec4 b = ImGui::ColorConvertU32ToFloat4(dark);
    for (int i = first; i < dl->VtxBuffer.Size; ++i) {
        ImDrawVert& v = dl->VtxBuffer[i];
        float t = std::clamp((v.pos.y - top) / height, 0.f, 1.f);
        ImVec4 color{a.x + (b.x-a.x)*t, a.y + (b.y-a.y)*t, a.z + (b.z-a.z)*t, 1.f};
        v.col = (v.col & IM_COL32_A_MASK) | (ImGui::ColorConvertFloat4ToU32(color) & ~IM_COL32_A_MASK);
    }
}

static std::string ShortcutKeyName(int key) {
    if (!key) return "Unassigned";
    if (key == VK_SNAPSHOT) return "Print Screen";
    if (key == VK_PAUSE) return "Pause";
    if (key == VK_LWIN) return "Win";
    if (key >= VK_F1 && key <= VK_F24) return "F" + std::to_string(key - VK_F1 + 1);
    UINT scan = MapVirtualKeyW(key, MAPVK_VK_TO_VSC_EX);
    wchar_t name[64]{};
    if (scan && GetKeyNameTextW(((scan & 255) << 16) | (ExtendedKey(key) ? (1 << 24) : 0), name, ARRAYSIZE(name))) {
        char utf8[256]{};
        WideCharToMultiByte(CP_UTF8, 0, name, -1, utf8, sizeof(utf8), nullptr, nullptr);
        return utf8;
    }
    return "Key " + std::to_string(key);
}

static std::string ShortcutName(KeyChord chord) {
    std::string name;
    if (chord.key) {
        if (chord.mods & MOD_CONTROL) name += "Ctrl + ";
        if (chord.mods & MOD_ALT) name += "Alt + ";
        if (chord.mods & MOD_SHIFT) name += "Shift + ";
        if (chord.mods & MOD_WIN) name += "Win + ";
    }
    return name + ShortcutKeyName(chord.key);
}

static std::string ProgramName(const std::filesystem::path& path) {
    return winrt::to_string(path.stem().wstring());
}

struct ShellApartment {
    HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    ~ShellApartment() { if (SUCCEEDED(result)) CoUninitialize(); }
};

static std::filesystem::path PickProgram() {
    ShellApartment apartment;
    std::vector<wchar_t> file(32768);
    wchar_t startMenu[MAX_PATH]{};
    SHGetFolderPathW(nullptr, CSIDL_PROGRAMS, nullptr, SHGFP_TYPE_CURRENT, startMenu);
    OPENFILENAMEW dialog{sizeof(dialog)};
    dialog.hwndOwner = g_hwnd;
    dialog.lpstrFile = file.data();
    dialog.nMaxFile = static_cast<DWORD>(file.size());
    dialog.lpstrInitialDir = startMenu;
    dialog.lpstrTitle = L"Choose a program or a shortcut";
    dialog.lpstrFilter = L"Programs and shortcuts (*.exe; *.lnk)\0*.exe;*.lnk\0\0";
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_NODEREFERENCELINKS;
    if (!GetOpenFileNameW(&dialog)) return {};
    std::filesystem::path path{file.data()};
    return ProgramPathAllowed(path) ? path : std::filesystem::path{};
}

static void LaunchPendingPrograms() {
    std::vector<std::filesystem::path> programs;
    {
        std::lock_guard lock(g_padMutex);
        programs.swap(g_pendingPrograms);
    }
    for (const auto& path : programs) {
        ShellApartment apartment;
        SHELLEXECUTEINFOW execute{sizeof(execute)};
        execute.hwnd = g_hwnd;
        execute.fMask = SEE_MASK_FLAG_NO_UI;
        execute.lpVerb = L"open";
        execute.lpFile = path.c_str();
        auto directory = path.parent_path();
        if (!_wcsicmp(path.extension().c_str(), L".exe")) execute.lpDirectory = directory.c_str();
        execute.nShow = SW_SHOWNORMAL;
        if (!ShellExecuteExW(&execute)) {
            auto error = GetLastError();
            g_launchError = "Could not open " + ProgramName(path) + " (Windows error " + std::to_string(error) + ").";
            AppLog(g_launchError);
        } else g_launchError.clear();
    }
}

static void EditKeyChord(KeyChord& draft) {
    ImGui::SetNextItemWidth(225.f);
    if (ImGui::BeginCombo("##key", ShortcutKeyName(draft.key).c_str())) {
        auto choice = [&](int key) {
            ImGui::PushID(key);
            if (ImGui::Selectable(ShortcutKeyName(key).c_str(), key == draft.key)) draft.key = key;
            if (draft.key == key) ImGui::SetItemDefaultFocus();
            ImGui::PopID();
        };
        choice(0);
        choice(VK_SNAPSHOT);
        for (int key = 'A'; key <= 'Z'; ++key) choice(key);
        for (int key = '0'; key <= '9'; ++key) choice(key);
        for (int key = VK_F1; key <= VK_F24; ++key) choice(key);
        for (int key = VK_BACK; key < 255; ++key) {
            if ((key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9') ||
                (key >= VK_F1 && key <= VK_F24) || key == VK_SNAPSHOT) continue;
            if (MapVirtualKeyW(key, MAPVK_VK_TO_VSC_EX)) choice(key);
        }
        ImGui::EndCombo();
    }
    unsigned mods = draft.mods;
    ImGui::BeginDisabled(!draft.key);
    ImGui::CheckboxFlags("Ctrl", &mods, MOD_CONTROL); ImGui::SameLine();
    ImGui::CheckboxFlags("Alt", &mods, MOD_ALT); ImGui::SameLine();
    ImGui::CheckboxFlags("Shift", &mods, MOD_SHIFT); ImGui::SameLine();
    ImGui::CheckboxFlags("Win", &mods, MOD_WIN);
    ImGui::EndDisabled();
    draft.mods = draft.key ? mods : 0;
}

static void ShortcutEditor(int slot, KeyChord& draft, std::filesystem::path& program, int& mode, int& target) {
    const bool rear=slot>=GLSlot;
    const bool chat=slot==ChatSlot;
    ImGui::TextUnformatted(rear ? (slot==GLSlot ? "GL" : "GR") : chat ? "C button" : "Screenshot");
    ImGui::Separator();
    if (rear) {
        if (ImGui::RadioButton("Controller",mode==2)) mode=2;
        ImGui::SameLine();
    }
    if (ImGui::RadioButton("Keyboard",mode==0)) mode=0;
    ImGui::SameLine();
    if (ImGui::RadioButton("Launch program",mode==1)) mode=1;
    const bool launch=mode==1;
    if (mode==2) {
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##target",target<0 ? "Unassigned" : LOGICAL_NAMES[target])) {
            if (ImGui::Selectable("Unassigned",target<0)) target=-1;
            for (int i=0;i<LB_COUNT;++i)
                if (ImGui::Selectable(LOGICAL_NAMES[i],target==i)) target=i;
            ImGui::EndCombo();
        }
    } else if (launch) {
        if (!program.empty()) {
            ImGui::TextUnformatted(ProgramName(program).c_str());
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", winrt::to_string(program.wstring()).c_str());
        }
        if (ImGui::Button("Browse...")) {
            auto path = PickProgram();
            if (!path.empty()) program = std::move(path);
        }
    } else EditKeyChord(draft);
    ImGui::BeginDisabled(launch && program.empty());
    if (ImGui::Button("Save")) {
        std::lock_guard lock(g_padMutex);
        g_held=0;
        g_chatKeys.release();
        if (rear) {
            g_paddles[slot-GLSlot]=mode==2 ? target : -1;
            g_paddleKeys[slot-GLSlot]=mode==0 ? draft : KeyChord{};
        } else (chat ? g_chatShortcut : g_captureShortcut) = draft;
        g_programs[slot] = launch ? program : std::filesystem::path{};
        g_launchError.clear();
        SaveSettings();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Default")) { draft = slot==CaptureSlot ? DefaultCapture : KeyChord{}; target=-1; mode=rear ? 2 : 0; program.clear(); }
    ImGui::SameLine();
    if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
}

struct PadLayout {
    ImVec2 leftStick, rightStick, dpad, faceCenter;
    float stickRadius, faceRadius, faceSpacing, dpadReach;
    float selectOffset, selectY, shoulderInset, shoulderWidth;
};

static void DrawPadMockup() {
    static constexpr PadLayout firstGen{
        {145,109}, {344,181}, {212,181}, {410,107},
        34, 17, 36, 32, 45.5f, 75, 82, 112
    };
    static constexpr PadLayout secondGen{
        {146,111}, {342,182}, {213,182}, {408,111},
        35, 19, 39, 35, 48.5f, 78, 75, 123
    };
    const bool second = g_model == ControllerModel::ProCon2;
    const PadLayout& layout = second ? secondGen : firstGen;
    const float W = std::min(560.f, ui::g_colW);
    const float H = 323.f * W / 560.f;
    ui::CenterNext(W);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::BeginChild("##padmock", {W, H}, false, ImGuiWindowFlags_NoScrollbar);
    ImGui::PopStyleVar();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 o = ImGui::GetWindowPos();
    const float sx = W / 560.f;   // scale for narrow windows
    auto P = [&](float x, float y) { return ImVec2{o.x + x * sx, o.y + y * sx}; };

    static int pendingBtn = -1;
    const uint32_t liveBtns = g_live.buttons.load(std::memory_order_relaxed);

    auto shellPath = [&](float dy) {
        auto p = [&](float x, float y) { return P(x, y + dy); };
        if (second) {
            dl->PathLineTo(p(280,31));
            dl->PathBezierCubicCurveTo(p(410,30),p(475,24),p(499,94));
            dl->PathBezierCubicCurveTo(p(513,140),p(535,234),p(529,275));
            dl->PathBezierCubicCurveTo(p(525,310),p(495,321),p(465,308));
            dl->PathBezierCubicCurveTo(p(432,294),p(425,249),p(402,235));
            dl->PathBezierCubicCurveTo(p(394,230),p(382,230),p(367,230));
            dl->PathLineTo(p(193,230));
            dl->PathBezierCubicCurveTo(p(178,230),p(166,230),p(158,235));
            dl->PathBezierCubicCurveTo(p(135,249),p(128,294),p(95,308));
            dl->PathBezierCubicCurveTo(p(65,321),p(35,310),p(31,275));
            dl->PathBezierCubicCurveTo(p(25,234),p(47,140),p(61,94));
            dl->PathBezierCubicCurveTo(p(85,24),p(150,30),p(280,31));
        } else {
            dl->PathLineTo(p(280,36));
            dl->PathBezierCubicCurveTo(p(330,36),p(390,26),p(435,35));
            dl->PathBezierCubicCurveTo(p(487,43),p(495,77),p(504,120));
            dl->PathBezierCubicCurveTo(p(519,187),p(536,236),p(528,270));
            dl->PathBezierCubicCurveTo(p(520,307),p(477,319),p(451,299));
            dl->PathBezierCubicCurveTo(p(432,284),p(412,243),p(393,233));
            dl->PathBezierCubicCurveTo(p(385,229),p(376,230),p(365,230));
            dl->PathLineTo(p(195,230));
            dl->PathBezierCubicCurveTo(p(184,230),p(175,229),p(167,233));
            dl->PathBezierCubicCurveTo(p(148,243),p(128,284),p(109,299));
            dl->PathBezierCubicCurveTo(p(83,319),p(40,307),p(32,270));
            dl->PathBezierCubicCurveTo(p(24,236),p(41,187),p(56,120));
            dl->PathBezierCubicCurveTo(p(65,77),p(73,43),p(125,35));
            dl->PathBezierCubicCurveTo(p(170,26),p(230,36),p(280,36));
        }
    };
    shellPath(5.f);
    dl->PathFillConcave(IM_COL32(10,13,18,225));
    shellPath(0.f);
    int shellStart = dl->VtxBuffer.Size;
    dl->PathFillConcave(IM_COL32_WHITE);
    ShadePadSurface(dl, shellStart, P(0,31).y, 278.f*sx,
                    second ? IM_COL32(65,68,77,255) : IM_COL32(76,80,91,255),
                    second ? IM_COL32(28,31,39,255) : IM_COL32(35,39,48,255));
    shellPath(0.f);
    dl->PathStroke(IM_COL32(100,107,121,180), 1.2f*sx, ImDrawFlags_Closed);

    for (bool right : {false, true}) {
        auto grip = [&](float x, float y) { return P(right ? 560.f-x : x, y); };
        if (second) {
            dl->AddBezierCubic(grip(59,107),grip(60,155),grip(109,216),grip(145,222),
                               IM_COL32(18,20,27,195), 1.4f*sx);
            dl->AddBezierCubic(grip(145,222),grip(180,226),grip(238,222),grip(280,223),
                               IM_COL32(18,20,27,195), 1.4f*sx);
        } else {
            dl->AddBezierCubic(grip(56,121),grip(78,154),grip(127,209),grip(161,236),
                               IM_COL32(21,24,32,215), 1.5f*sx);
            for (int row=0; row<10; ++row)
                for (int col=0; col<9; ++col)
                    dl->AddCircleFilled(grip(53+col*6.f+(row%2)*3.f,203+row*6.f+col*1.7f),
                                        .85f*sx, IM_COL32(151,160,174,68));
        }
    }

    const ImU32 dim = IM_COL32(64,70,82,255);
    const ImU32 press = ImGui::GetColorU32(ui::GREEN);
    const ImU32 recess = IM_COL32(24,27,34,255);
    const ImVec2 dpad = layout.dpad;
    const float reach = layout.dpadReach;
    const float half = reach * .33f;
    auto cross = [&](float x,float y) { return P(dpad.x+x,dpad.y+y); };
    dl->AddRectFilled(cross(-half-2,-reach-2),cross(half+2,reach+2),recess,4.f*sx);
    dl->AddRectFilled(cross(-reach-2,-half-2),cross(reach+2,half+2),recess,4.f*sx);
    auto arm = [&](uint32_t mask, float dx, float dy) {
        bool down = (liveBtns & mask) != 0;
        float ax = dx*reach, ay = dy*reach;
        dl->AddRectFilled(cross(std::min(-half,ax),std::min(-half,ay)),
                          cross(std::max(half,ax),std::max(half,ay)),down ? press : dim,2.f*sx);
    };
    arm(LIVE_DPAD_UP,0,-1);
    arm(LIVE_DPAD_DOWN,0,1);
    arm(LIVE_DPAD_LEFT,-1,0);
    arm(LIVE_DPAD_RIGHT,1,0);
    dl->AddRectFilled(cross(-half,-half),cross(half,half),dim);
    auto arrow = [&](uint32_t mask, float dx, float dy) {
        float tip = reach - 4.f, base = tip - 6.5f, width = 3.7f;
        dl->AddTriangleFilled(cross(dx*tip,dy*tip),
                              cross(dx*base-dy*width,dy*base+dx*width),
                              cross(dx*base+dy*width,dy*base-dx*width),
                              (liveBtns & mask) ? recess : IM_COL32(193,200,209,255));
    };
    arrow(LIVE_DPAD_UP,0,-1);
    arrow(LIVE_DPAD_DOWN,0,1);
    arrow(LIVE_DPAD_LEFT,-1,0);
    arrow(LIVE_DPAD_RIGHT,1,0);

    static int editingSlot=CaptureSlot, draftTarget=-1;
    static KeyChord draft{};
    static std::filesystem::path draftProgram;
    static int editMode=0;
    const uint8_t system = g_systemButtons.load();
    const ImU32 key = IM_COL32(43,47,56,255), etch = IM_COL32(135,143,157,220);
    auto shortcutButton = [&](bool chat, float x, float y) {
        const auto chord = chat ? g_chatShortcut : g_captureShortcut;
        const auto& program = g_programs[chat ? ChatSlot : CaptureSlot];
        ImGui::SetCursorScreenPos(P(x-13,y-13));
        if (ImGui::InvisibleButton(chat ? "##chat" : "##capture", {26*sx,26*sx}, ImGuiButtonFlags_EnableNav)) {
            editingSlot = chat ? ChatSlot : CaptureSlot;
            draft = chord;
            draftProgram = program;
            editMode = program.empty() ? 0 : 1;
            ImGui::OpenPopup("##shortcut");
        }
        const bool hovered = ImGui::IsItemHovered();
        if (hovered) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            ImGui::SetTooltip("%s  ·  %s", chat ? "C" : "Screenshot", (program.empty() ? ShortcutName(chord) : ProgramName(program)).c_str());
        }
        const bool down = (system & (chat ? ChatButton : CaptureButton)) != 0;
        const float r = chat ? 9.f : 8.f;
        dl->AddRectFilled(P(x-r,y-r),P(x+r,y+r),down ? press : key,3.f*sx);
        if (hovered || (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible))
            dl->AddRect(P(x-r,y-r),P(x+r,y+r),etch,3.f*sx,sx);
        if (chat) {
            dl->PathArcTo(P(x,y),4.4f*sx,.65f,5.63f,14);
            dl->PathStroke(down ? recess : etch,1.3f*sx);
        } else dl->AddCircle(P(x,y),4.f*sx,down ? recess : etch,16,sx);
    };
    shortcutButton(false,247.5f,110.5f);
    const ImVec2 homeMin = P(299,98), homeMax = P(325,124);
    if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(homeMin, homeMax))
        ImGui::SetTooltip("%s", g_target == EmulationTarget::Xbox360 ? "Xbox button" : "PS button");
    const ImU32 homeInk = system & HomeButton ? recess : etch;
    dl->AddCircleFilled(P(312,111),9.f*sx,system & HomeButton ? press : key);
    dl->AddLine(P(307,111),P(312,106),homeInk,sx);
    dl->AddLine(P(312,106),P(317,111),homeInk,sx);
    dl->AddRect(P(309,111),P(315,115),homeInk,0.f,sx);
    if (second) shortcutButton(true,280,202);
    const float outer = layout.shoulderInset;
    const float inner = outer + layout.shoulderWidth;
    if (second) {
        const auto rear = g_rear.load();
        for (int i=0; i<2; ++i) {
            const float x=i ? 476.f : 84.f;
            const bool down=rear & (i ? 1 : 2);
            const char* label=i ? "GR" : "GL";
            const auto& program=g_programs[GLSlot+i];
            const int target=g_paddles[i];
            const bool mapped=target>=0 || !program.empty() || g_paddleKeys[i].key;
            ImGui::SetCursorScreenPos(P(x-24,235));
            if (ImGui::InvisibleButton(label,{48*sx,29*sx},ImGuiButtonFlags_EnableNav)) {
                editingSlot=GLSlot+i;
                draftTarget=target;
                draftProgram=program;
                draft=g_paddleKeys[i];
                editMode=!program.empty() ? 1 : draft.key ? 0 : 2;
                ImGui::OpenPopup("##shortcut");
            }
            const bool hover=ImGui::IsItemHovered();
            if (hover) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                auto name=!program.empty() ? ProgramName(program) : target>=0 ? std::string(LOGICAL_NAMES[target]) : ShortcutName(g_paddleKeys[i]);
                ImGui::SetTooltip("%s  /  %s",label,name.c_str());
            }
            dl->AddRectFilled(P(x-21,237),P(x+21,262),down ? press : IM_COL32(23,27,35,220),10*sx);
            if (hover || mapped || ImGui::IsItemFocused())
                dl->AddRect(P(x-21,237),P(x+21,262),mapped ? ImGui::GetColorU32(ui::ACCENT) : etch,10*sx);
            auto size=ImGui::CalcTextSize(label);
            auto pos=P(x,249.5f);
            dl->AddText({pos.x-size.x/2,pos.y-size.y/2},down ? IM_COL32(20,33,30,255) : ImGui::GetColorU32(ui::TEXT_DIM),label);
        }
    }
    if (ImGui::BeginPopup("##shortcut")) {
        ShortcutEditor(editingSlot,draft,draftProgram,editMode,draftTarget);
        ImGui::EndPopup();
    }

    auto triggerBar = [&](float x0,float x1,int lb) {
        const bool down=liveBtns & (1u<<lb);
        const auto& program=g_programs[ProgramSlot(lb)];
        const bool mapped=!program.empty() || g_remap[lb]!=lb;
        ImGui::SetCursorScreenPos(P(x0,0));
        if (ImGui::InvisibleButton(SHORT_NAMES[lb],{(x1-x0)*sx,17*sx},ImGuiButtonFlags_EnableNav)) {
            pendingBtn=lb;
            ImGui::OpenPopup("##remapPopup");
        }
        bool hover=ImGui::IsItemHovered();
        if (hover) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            ImGui::SetTooltip("%s  /  %s",SHORT_NAMES[lb],program.empty() ? LOGICAL_NAMES[g_remap[lb]] : ProgramName(program).c_str());
        }
        dl->AddRectFilled(P(x0+10,1),P(x1-10,15),down ? press : hover ? etch : dim,5*sx);
        auto font=ImGui::GetFont();
        float fs=15*sx;
        auto size=font->CalcTextSizeA(fs,FLT_MAX,0,SHORT_NAMES[lb]);
        auto c=P((x0+x1)/2,8);
        dl->AddText(font,fs,{c.x-size.x/2,c.y-size.y/2},down ? key : mapped ? ImGui::GetColorU32(ui::ACCENT) : IM_COL32_WHITE,SHORT_NAMES[lb]);
    };
    triggerBar(outer,inner,LB_ZL);
    triggerBar(560-inner,560-outer,LB_ZR);

    // Clickable button helper (highlights green while physically pressed)
    auto padButton = [&](int lb, ImVec2 mnRel, ImVec2 mxRel, bool circle) {
        ImVec2 mn = P(mnRel.x, mnRel.y), mx = P(mxRel.x, mxRel.y);
        ImGui::SetCursorScreenPos(mn);
        std::string bid = "##pb" + std::to_string(lb);
        bool clicked = ImGui::InvisibleButton(bid.c_str(), {mx.x - mn.x, mx.y - mn.y}, ImGuiButtonFlags_EnableNav);
        bool hov = ImGui::IsItemHovered();
        bool remapped = (g_remap[lb] != lb) || !g_programs[ProgramSlot(lb)].empty();
        bool pressed  = (liveBtns & (1u << lb)) != 0;
        if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

        const bool stick = lb == LB_LS || lb == LB_RS;
        const bool focus = ImGui::IsItemFocused() && ImGui::GetIO().NavVisible;
        ImVec2 c{(mn.x + mx.x) * .5f, (mn.y + mx.y) * .5f};
        ImVec2 legend = c;
        float r = (mx.x - mn.x) * .5f;
        ImU32 edge = ImGui::GetColorU32(focus ? ui::TEXT_MAIN : remapped ? ui::ACCENT : ui::TEXT_DIM);
        const ImU32 well = IM_COL32(22,26,34,255);
        const ImU32 rim = IM_COL32(101,109,124,220);
        if (stick) {
            float ax = std::clamp((lb == LB_LS ? g_live.lx : g_live.rx).load()/32767.f, -1.f, 1.f);
            float ay = std::clamp((lb == LB_LS ? g_live.ly : g_live.ry).load()/32767.f, -1.f, 1.f);
            float length = std::max(1.f,std::hypot(ax,ay));
            legend = {c.x + ax/length*r*.23f, c.y - ay/length*r*.23f};
            dl->AddCircleFilled(c, r + 4.f*sx, well);
            dl->AddCircle(c, r + 4.f*sx, (focus || remapped) ? edge : rim, 0, 1.2f*sx);
            dl->AddCircleFilled(c, r, IM_COL32(35,40,49,255));
            dl->AddCircleFilled({legend.x,legend.y+2*sx}, r*.77f, well);
            int capStart = dl->VtxBuffer.Size;
            dl->AddCircleFilled(legend, r*.77f, IM_COL32_WHITE);
            ShadePadSurface(dl,capStart,legend.y-r*.77f,r*1.54f,
                            pressed ? press : IM_COL32(88,95,108,255),
                            pressed ? IM_COL32(82,179,144,255) : IM_COL32(51,57,69,255));
            bool moved = std::abs(ax) > .05f || std::abs(ay) > .05f;
            dl->AddCircle(legend, r*.77f, pressed || moved ? press : hov ? edge : rim, 0, 1.6f*sx);
            dl->AddCircle(legend, r*.62f, IM_COL32(36,40,50,190), 0, sx);
            dl->AddCircle(legend, r*.57f, IM_COL32(131,139,152,70), 0, sx);
        } else {
            const bool lightShoulder = second && !circle && !pressed;
            if (circle) dl->AddCircleFilled({c.x,c.y+1.5f*sx}, r+2.f*sx, well);
            else dl->AddRectFilled({mn.x-1,mn.y}, {mx.x+1,mx.y+2*sx}, well, 8.f*sx);
            int first = dl->VtxBuffer.Size;
            if (circle) dl->AddCircleFilled(c,r,IM_COL32_WHITE);
            else dl->AddRectFilled(mn,mx,IM_COL32_WHITE,7.f*sx);
            ShadePadSurface(dl,first,mn.y,mx.y-mn.y,
                            pressed ? press : lightShoulder ? IM_COL32(193,196,203,255) : hov ? IM_COL32(97,106,122,255) : IM_COL32(82,89,103,255),
                            pressed ? IM_COL32(82,179,144,255) : lightShoulder ? IM_COL32(132,138,150,255) : IM_COL32(46,51,63,255));
            ImU32 outline = focus || remapped ? edge : pressed ? press : rim;
            if (circle) dl->AddCircle(c,r,outline,0,1.2f*sx);
            else dl->AddRect(mn,mx,outline,7.f*sx,1.2f*sx);
        }

        const char* out = SHORT_NAMES[g_programs[ProgramSlot(lb)].empty() ? g_remap[lb] : lb];
        ImGui::PushFont(g_fontBig, (stick ? 16.f : 19.f)*sx);
        auto ts = ImGui::CalcTextSize(out);
        ImU32 ink = pressed || (second && !circle) ? well : ImGui::GetColorU32(remapped ? ui::ACCENT : ui::TEXT_MAIN);
        dl->AddText({std::round(legend.x-ts.x*.5f),std::round(legend.y-ts.y*.5f)},ink,out);
        ImGui::PopFont();

        if (hov) ImGui::SetTooltip("%s  outputs as  %s\nClick to change",
                                   LOGICAL_NAMES[lb], g_programs[ProgramSlot(lb)].empty() ? LOGICAL_NAMES[g_remap[lb]] : ProgramName(g_programs[ProgramSlot(lb)]).c_str());
        if (clicked) { pendingBtn = lb; ImGui::OpenPopup("##remapPopup"); }
    };

    padButton(LB_LB, {outer,17}, {inner,39}, false);
    padButton(LB_RB, {560-inner,17}, {560-outer,39}, false);
    auto roundButton = [&](int button, ImVec2 center, float radius) {
        padButton(button, {center.x-radius, center.y-radius}, {center.x+radius, center.y+radius}, true);
    };
    roundButton(LB_MINUS, {280-layout.selectOffset,layout.selectY}, 12);
    roundButton(LB_PLUS, {280+layout.selectOffset,layout.selectY}, 12);
    roundButton(LB_LS, layout.leftStick, layout.stickRadius);
    roundButton(LB_RS, layout.rightStick, layout.stickRadius);
    const auto face = layout.faceCenter;
    roundButton(LB_X, {face.x, face.y-layout.faceSpacing}, layout.faceRadius);
    roundButton(LB_A, {face.x+layout.faceSpacing, face.y}, layout.faceRadius);
    roundButton(LB_B, {face.x, face.y+layout.faceSpacing}, layout.faceRadius);
    roundButton(LB_Y, {face.x-layout.faceSpacing, face.y}, layout.faceRadius);

    // Remap popup
    if (ImGui::BeginPopup("##remapPopup")) {
        if (pendingBtn >= 0 && pendingBtn < LB_COUNT) {
            ImGui::TextColored(ui::TEXT_DIM, "%s outputs as:", LOGICAL_NAMES[pendingBtn]);
            ImGui::Separator();
            for (int i = 0; i < LB_COUNT; i++) {
                bool sel = g_programs[ProgramSlot(pendingBtn)].empty() && (g_remap[pendingBtn] == i);
                if (ImGui::Selectable(LOGICAL_NAMES[i], sel)) {
                    std::lock_guard lock(g_padMutex);
                    g_remap[pendingBtn] = i;
                    g_programs[ProgramSlot(pendingBtn)].clear();
                    SaveSettings();
                }
            }
            ImGui::Separator();
            if (ImGui::Selectable("Launch program...", !g_programs[ProgramSlot(pendingBtn)].empty())) {
                auto path = PickProgram();
                if (!path.empty()) {
                    std::lock_guard lock(g_padMutex);
                    g_programs[ProgramSlot(pendingBtn)] = std::move(path);
                    g_launchError.clear();
                    SaveSettings();
                }
            }
        }
        ImGui::EndPopup();
    }

    ImGui::EndChild();
}

// ─── Screens ─────────────────────────────────────────────────────────────────

static void DrawSetupScreen() {
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos({0, 0}); ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("##setup", nullptr,
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse);

    ui::BeginColumn("##col_setup", 730.f);
    ui::Header("Connect a controller");
    ImGui::Spacing();

    const float gap = 10.f;
    const float cardW = (ui::g_colW - gap) * .5f;
    const float cardH = 65.f;
    const bool pc2 = g_model == ControllerModel::ProCon2;
    ui::Section("Controller");
    if (ui::Card("pc2", "Pro Controller 2", "Switch 2", pc2, cardW, cardH))
        { g_model = ControllerModel::ProCon2; SaveSettings(); }
    ImGui::SameLine(0,gap);
    if (ui::Card("pc1", "Pro Controller 1", "Switch", !pc2, cardW, cardH))
        { g_model = ControllerModel::ProCon1; SaveSettings(); }

    ImGui::Spacing();
    ui::Section("Connection");
    const bool usb = g_connMode == ConnectionMode::Usb;
    if (ui::Card("usb", "USB", "Wired", usb, cardW, cardH))
        { g_connMode = ConnectionMode::Usb; SaveSettings(); }
    ImGui::SameLine(0,gap);
    if (ui::Card("bt", "Bluetooth", "Wireless", !usb, cardW, cardH))
        { g_connMode = ConnectionMode::Bluetooth; SaveSettings(); }

    ImGui::Spacing();
    ui::Section("Game output");
    const bool xbox = g_target == EmulationTarget::Xbox360;
    if (ui::Card("xbox", "Xbox 360", "XInput", xbox, cardW, cardH))
        { g_target = EmulationTarget::Xbox360; SaveSettings(); }
    ImGui::SameLine(0,gap);
    if (ui::Card("ds4", "DualShock 4", "PlayStation", !xbox, cardW, cardH))
        { g_target = EmulationTarget::DualShock4; SaveSettings(); }

    ImGui::Spacing();
    if (!usb && !pc2) ui::Hint("Pair in Windows Bluetooth settings first.");
    if (!g_connectError.empty()) {
        const auto first = g_connectError.find(". ");
        ui::Hint(g_connectError.substr(0, first == std::string::npos ? first : first + 1).c_str(), ui::RED);
    }
    bool connect = ui::PrimaryButton("Connect", ui::g_colW);

    if ((!usb || !pc2 || !g_connectError.empty()) && ImGui::CollapsingHeader("Connection help")) {
        if (!g_connectError.empty()) ui::Hint(g_connectError.c_str());
        if (pc2 && !usb) {
            ui::Hint("Bluetooth is experimental on this controller. USB has lower input latency.");
            if (!IsWindows11OrNewer()) ui::Hint("On Windows 10, Bluetooth LE has a lower update rate.");
        }
        if (!pc2) {
            ui::Hint(usb ? "If a game detects two controllers, check the connection log. WinUSB can hide the physical controller."
                         : "If a game detects two controllers, use HidHide or connect over USB with WinUSB.");
            if (usb && ImGui::Button("Open Zadig"))
                ShellExecuteA(nullptr, "open", "https://zadig.akeo.ie/", nullptr, nullptr, SW_SHOWNORMAL);
        }
        if (pc2 && usb && !g_connectError.empty() && ImGui::Button("Open USB activation tool"))
            ShellExecuteA(nullptr, "open", "https://handheldlegend.github.io/procon2tool/", nullptr, nullptr, SW_SHOWNORMAL);
    }
    if (!g_settingsError.empty()) ImGui::TextWrapped("%s", g_settingsError.c_str());
    // Log only when something went wrong — keep the first screen clean
    if (!g_connectError.empty())
        DrawLog(false);
    ui::EndColumn();
    ImGui::End();
    if (connect) DoConnect();
}

static void DrawConnectingScreen() {
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos({0, 0}); ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("##connecting", nullptr,
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove);

    ui::BeginColumn("##col_conn", 730.f);
    const bool disconnecting=g_screen==AppScreen::Disconnecting;
    ui::Header(disconnecting ? "Disconnecting..." : "Connecting...");
    ImGui::Spacing();
    bool bt = g_connMode == ConnectionMode::Bluetooth;
    ui::Section(g_model == ControllerModel::ProCon2 ? "Pro Controller 2" : "Pro Controller 1");
    if (!disconnecting && bt && g_model == ControllerModel::ProCon2)
        ui::Hint("Hold SYNC until the lights flash.");
    ImGui::ProgressBar(-1.f * (float)ImGui::GetTime(), {-1,5}, "");
    DrawLog(false);
    ui::EndColumn();
    ImGui::End();
}

static void DrawEffects();

constexpr int kDefaultStickDeadZone = InputTuning{}.zone[0];
constexpr int kMaxStickDeadZone = 35;
constexpr ImVec4 kPrecisionRangeColor{0.58f, 0.75f, 1.f, 1.f};

static bool DrawDeadZoneSlider(int& value) {
    ImGui::SetNextItemWidth(-1);
    const bool changed = ImGui::SliderInt("##zone", &value, 0, kMaxStickDeadZone,
                                          "Dead zone  %d%%", ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::IsItemVisible()) {
        const auto min = ImGui::GetItemRectMin();
        const auto max = ImGui::GetItemRectMax();
        // Match the native integer slider's grab-center range.
        constexpr float padding = 2.f;
        const float span = max.x - min.x - 2.f * padding;
        const float grab = std::min(span, std::max(ImGui::GetStyle().GrabMinSize,
                                                   span / (kMaxStickDeadZone + 1)));
        const float start = min.x + padding + grab * .5f;
        const float marker = start + (span - grab) * kDefaultStickDeadZone / kMaxStickDeadZone;
        const auto color = [](float opacity) {
            auto tint = kPrecisionRangeColor;
            tint.w = opacity;
            return ImGui::GetColorU32(tint);
        };
        auto* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled({start, max.y - 5.f}, {marker, max.y - 2.f},
                          color(.38f), 1.5f);
        dl->AddLine({marker, max.y - 7.f}, {marker, max.y - 1.f},
                    color(.85f), 1.f);
    }
    return changed;
}

static void DrawStickSettings() {
    StickMonitor state;
    InputTuning t;
    {
        std::lock_guard lock(g_padMutex);
        state=g_sticks;
        t=Tuning();
    }
    const auto now=GetTickCount64();
    const bool fresh=state.rest.count && now-state.rest.last<200;
    ui::Section("Stick dead zones");
    ui::Hint("Release both sticks for 2 seconds before centering.");
    bool save=false, changed=false;
    for (int i=0; i<2; ++i) {
        ImGui::PushID(i);
        ImGui::Spacing();
        ImGui::TextUnformatted(i ? "Right stick" : "Left stick");
        ImGui::SameLine();
        const auto p=state.raw[i];
        const float distance=std::hypot(p.x-t.center[i].x,p.y-t.center[i].y);
        if (fresh) ImGui::TextDisabled("Offset %.1f%%     Output %.1f%%", distance*100, state.output[i].radius()*100);
        else ImGui::TextDisabled("Waiting for input...");
        changed |= DrawDeadZoneSlider(t.zone[i]);
        save |= ImGui::IsItemDeactivatedAfterEdit();
        ImGui::PopID();
    }
    ImGui::Spacing();
    ImGui::BeginDisabled(!state.ready(now));
    static double centeredUntil=0;
    if (ImGui::Button("Center sticks")) {
        centeredUntil=ImGui::GetTime()+2;
        state.recenter(t);
        save=changed=true;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Reset sticks")) {
        centeredUntil=0;
        t.center={};
        t.zone[0]=t.zone[1]=kDefaultStickDeadZone;
        save=changed=true;
    }
    if (changed) {
        std::lock_guard lock(g_padMutex);
        Tuning()=t;
    }
    if (save) SaveSettings();
    if ((state.drift(now)&1 && !t.zone[0]) || (state.drift(now)&2 && !t.zone[1]))
        ui::Hint("At 0%, even a small resting offset reaches the game. Try centering first.");
    else if (state.drift(now)) ui::Hint("Possible stick drift. Center the sticks or raise the affected dead zone slightly.",ui::ORANGE);
    else if (ImGui::GetTime()<centeredUntil) ui::Hint("Center saved. Move and release both sticks to check.",ui::GREEN);
    else if (state.ready(now)) ui::Hint("Stable and ready to center.",ui::GREEN);
    else if (fresh) ui::Hint("Keep both sticks still and close to center.");

    if (t.zone[0] < kDefaultStickDeadZone || t.zone[1] < kDefaultStickDeadZone)
        ui::Hint("Below 10% is useful for precise aiming or testing. Start at the 10% default and check that Output stays at zero when released.", kPrecisionRangeColor);

    ImGui::Spacing();
    if (ImGui::CollapsingHeader("Dead zone FAQ")) {
        ImGui::TextUnformatted("What does the dead zone do?");
        ui::Hint("It ignores small movements near the stick's center. The blue segment runs from 0% to the 10% default marker.");
        ImGui::Spacing();
        ImGui::TextUnformatted("How do I choose a value?");
        ui::Hint("Center the sticks, then start at 10%. Lower it for finer aim, or raise it if Output moves on its own. At 0%, even tiny resting movements can register.");
    }
}

static void DrawGyroSettings() {
    GyroMonitor gyro;
    InputTuning t;
    {
        std::lock_guard lock(g_padMutex);
        gyro=g_gyro;
        t=Tuning();
    }
    bool changed=ImGui::Checkbox("Swap yaw and roll",&t.swapAxes);
    bool save=changed;
    ImGui::SameLine();
    bool recenter=ImGui::Button("Center view");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Use this pose as zero in the preview only.");
    ImGui::SetNextItemWidth(-1);
    changed |= ImGui::SliderInt("##sensitivity",&t.sensitivity,25,200,"Gyro sensitivity  %d%%",ImGuiSliderFlags_AlwaysClamp);
    save |= ImGui::IsItemDeactivatedAfterEdit();
    ImGui::BeginDisabled(!gyro.ready(GetTickCount64()));
    static double calibratedUntil=0;
    if (ImGui::Button("Calibrate gyro")) {
        calibratedUntil=ImGui::GetTime()+2;
        t.bias=gyro.bias();
        recenter=true;
        changed=save=true;
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("Leave the controller still on a table for 2 seconds.");
    ImGui::SameLine();
    if (ImGui::Button("Reset gyro")) {
        calibratedUntil=0;
        recenter=true;
        t.bias={};
        t.swapAxes=false;
        t.sensitivity=100;
        changed=save=true;
    }
    if (ImGui::GetContentRegionAvail().x>365) ImGui::SameLine();
    ImGui::TextDisabled("%s", ImGui::GetTime()<calibratedUntil ? "Calibrated" :
        gyro.ready(GetTickCount64()) ? "Ready" : "Keep still for 2 s");
    if (changed || recenter) {
        std::lock_guard lock(g_padMutex);
        if (changed) Tuning()=t;
        if (recenter) g_view={};
    }
    if (save) SaveSettings();
}

static void DrawRunningScreen() {
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos({0, 0}); ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("##running", nullptr,
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove);

    ui::BeginColumn("##col_run", 730.f);

    ui::Header(g_model == ControllerModel::ProCon2 ? "Pro Controller 2" : "Pro Controller 1");
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ui::CARD_BG);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16,12));
    ImGui::BeginChild("Connection status", {0,0}, ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding);
    bool on = g_emulationOn.load();
    ui::StatusRow(on, g_connMode == ConnectionMode::Usb ? "USB" : "Bluetooth",
                  g_target == EmulationTarget::Xbox360 ? "Xbox 360" : "DualShock 4", g_batteryLevel.load());
    if (ImGui::Button(on ? "Pause" : "Resume")) {
        std::lock_guard lock(g_padMutex);
        g_emulationOn.store(!on);
        if (on) UpdateSystemButtons(g_systemButtons.load(), false);
        if (on && g_pad) SendNeutral(g_vigem, g_pad);
    }
    ImGui::SameLine();
    bool disconnect = ImGui::Button("Disconnect");
    if (!on) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Game output");
        ImGui::SameLine();
        if (ImGui::RadioButton("Xbox 360",g_target==EmulationTarget::Xbox360)) SwitchTargetLive(EmulationTarget::Xbox360);
        ImGui::SameLine();
        if (ImGui::RadioButton("DualShock 4",g_target==EmulationTarget::DualShock4)) SwitchTargetLive(EmulationTarget::DualShock4);
    }
    auto notice = GetStatusNotice();
    if (!notice.empty()) ui::Hint(notice.c_str(), ui::ORANGE);
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    ImGui::Spacing();
    if (disconnect) {
        ui::EndColumn();
        ImGui::End();
        BeginDisconnect();
        return;
    }
    bool showEffects = false;
    if (ImGui::BeginTabBar("##dashboard")) {
        if (ImGui::BeginTabItem("Button map")) {
            ImGui::Spacing();
            int drift;
            {
                std::lock_guard lock(g_padMutex);
                drift=g_sticks.drift(GetTickCount64());
                if (!Tuning().zone[0]) drift &= ~1;
                if (!Tuning().zone[1]) drift &= ~2;
            }
            DrawPadMockup();
            const float presetsWidth = ImGui::CalcTextSize("Reset mapping").x + ImGui::CalcTextSize("Swap A/B and X/Y").x
                                     + 4.f * ImGui::GetStyle().FramePadding.x + ImGui::GetStyle().ItemSpacing.x;
            ui::CenterNext(presetsWidth);
            if (ImGui::Button("Reset mapping")) {
                std::lock_guard lock(g_padMutex);
                RemapReset();
                g_held=0;
                g_chatKeys.release();
                for (int i=0;i<2;++i) { g_paddles[i]=-1; g_paddleKeys[i]={}; }
                g_captureShortcut = DefaultCapture;
                g_chatShortcut = {};
                g_programs.fill({});
                g_launchError.clear();
                SaveSettings();
            }
            ImGui::SameLine();
            if (ImGui::Button("Swap A/B and X/Y")) {
                std::lock_guard lock(g_padMutex);
                RemapNintendoAB();
                for (int i = LB_A; i <= LB_Y; ++i) g_programs[i].clear();
                SaveSettings();
            }
            if (drift) ImGui::TextColored(ui::ORANGE,"Possible stick drift (%s). Check the Sticks tab.",
                drift==1 ? "left" : drift==2 ? "right" : "both");
            if (!g_launchError.empty()) ImGui::TextWrapped("%s", g_launchError.c_str());
            ImGui::Spacing();
            constexpr const char* supportLabel = "Buy me a coffee";
            ui::CenterNext(ImGui::CalcTextSize(supportLabel).x);
            ImGui::TextLinkOpenURL(supportLabel, "https://buymeacoffee.com/connectyourpro");
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Sticks")) {
            DrawStickSettings();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Motion & rumble")) {
            showEffects = true;
            DrawEffects();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Diagnostics")) {
            ui::Hint(GetStatus().c_str());
            if (g_model == ControllerModel::ProCon2) {
                const int level = g_batteryLevel.load();
                if (level >= 0) ImGui::Text("Battery level reported by controller: %d/9", level);
                else ImGui::TextDisabled("Battery level unavailable");
            }
            DrawLog(true);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    if (!showEffects && g_rumbleTest.exchange(false)) {
        g_rumbleLarge = 0;
        g_rumbleSmall = 0;
    }
    if (!g_settingsError.empty()) ui::Hint(g_settingsError.c_str(),ui::RED);
    ui::EndColumn();
    ImGui::End();
}

static void DrawEffects() {
    ui::Section("Motion streaming");
    // DSU + rumble — both work on the fly
    {
        const bool supportsMotion = g_model == ControllerModel::ProCon2;
        bool dsu = g_dsuServer.IsRunning();
        const bool columns = dsu && ImGui::GetContentRegionAvail().x>=570 &&
            ImGui::BeginTable("##motion",2,ImGuiTableFlags_SizingStretchProp);
        if (columns) {
            ImGui::TableSetupColumn("Controls",ImGuiTableColumnFlags_WidthStretch,1.55f);
            ImGui::TableSetupColumn("Pose",ImGuiTableColumnFlags_WidthStretch,1.f);
            ImGui::TableNextColumn();
        }
        ImGui::BeginDisabled(!supportsMotion);
        if (ImGui::Checkbox("Gyro (DSU)", &dsu)) {
            std::lock_guard lock(g_padMutex);
            g_dsuEnabled = dsu && StartMotionServer();
            g_gyro={}; g_view={};
            if (!dsu) g_dsuServer.Stop();
            SaveSettings();
        }
        ImGui::EndDisabled();
        if (!supportsMotion && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Available on Pro Controller 2");
        else if (g_dsuServer.IsRunning()) {
            ImGui::SameLine();
            ImGui::TextDisabled("127.0.0.1:26760");
            auto tick = g_lastMotionTick.load();
            DrawGyroSettings();
            if (columns) ImGui::TableNextColumn();
            PadRotation pose;
            {
                std::lock_guard lock(g_padMutex);
                pose = Tuning().swapAxes ? g_view.swapped : g_view.normal;
            }
            DrawPadPreview(g_pd3dDevice,g_pd3dDeviceContext,pose,tick && GetTickCount64()-tick<300);
            if (ImGui::IsItemHovered()) {
                if (tick) ImGui::SetTooltip("Last sample: %llu ms ago",GetTickCount64()-tick);
                else ImGui::SetTooltip("Waiting for motion...");
            }
        }
        if (columns) ImGui::EndTable();
        ImGui::Spacing();
        ui::Section("Vibration");
        bool rum = g_rumbleEnabled;
        ImGui::BeginDisabled(g_model == ControllerModel::ProCon1);
        if (ImGui::Checkbox("Enable rumble", &rum)) { g_rumbleEnabled = rum; SaveSettings(); }
        ImGui::EndDisabled();
        if (g_model == ControllerModel::ProCon1 && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Pro Controller 2 only");
    }

    // Rumble tester: pick intensities, hold the button to feel them.
    // Shown only while the Rumble switch above is enabled.
    {
        bool held = false;
        if (g_rumbleEnabled && g_model == ControllerModel::ProCon2) {
            static int lowPct = 80, highPct = 80;
            ImGui::PushItemWidth((ui::g_colW - 12.f) * .5f);
            ImGui::SliderInt("##rtlow", &lowPct, 0, 100, "Low %d%%");
            ImGui::SameLine(0, 8);
            ImGui::SliderInt("##rthigh", &highPct, 0, 100, "High %d%%");
            ImGui::PopItemWidth();
            ImGui::Button("Hold to test vibration");
            held = ImGui::IsItemActive();
            if (held) {
                g_rumbleTest.store(true);
                g_rumbleLarge.store((uint8_t)(lowPct  * 255 / 100));
                g_rumbleSmall.store((uint8_t)(highPct * 255 / 100));
            }
        }
        if (!held && g_rumbleTest.exchange(false)) {
            g_rumbleLarge.store(0);
            g_rumbleSmall.store(0);
        }
    }
}

// ─── WinMain ─────────────────────────────────────────────────────────────────

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR commandLine, int) {
    const std::string argument(commandLine);
    if ((argument == "--console" || argument == "-debug") && AllocConsole()) {
        FILE* dummy;
        freopen_s(&dummy, "CONOUT$", "w", stdout);
        freopen_s(&dummy, "CONOUT$", "w", stderr);
        SetConsoleTitleW(L"connectyourpro — debug log");
    }

    // Scheduling quick wins: 1ms timer resolution + high priority reduce
    // input-path jitter (same trick Switch2Connect uses)
    timeBeginPeriod(1);
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);

    LoadCalibrationProfiles("calibration.json");
    InitSettingsPath();
    LoadSettings();

    WNDCLASSEXW wc{sizeof(WNDCLASSEXW), CS_CLASSDC, WndProc, 0L, 0L, hInst,
                   nullptr, nullptr, nullptr, nullptr, L"connectyourpro", nullptr};
    auto windowIcon = [hInst](int widthMetric, int heightMetric) {
        return static_cast<HICON>(LoadImageW(hInst, MAKEINTRESOURCEW(IDI_CONNECTYOURPRO),
            IMAGE_ICON, GetSystemMetrics(widthMetric), GetSystemMetrics(heightMetric), LR_SHARED));
    };
    wc.hIcon = windowIcon(SM_CXICON, SM_CYICON);
    wc.hIconSm = windowIcon(SM_CXSMICON, SM_CYSMICON);
    RegisterClassExW(&wc);
    RECT workArea{};
    int initialHeight = 650;
    if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0))
        initialHeight = std::clamp<int>(workArea.bottom - workArea.top - 32, 360, initialHeight);
    g_hwnd = CreateWindowW(L"connectyourpro", L"connectyourpro",
                           WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                           800, initialHeight, nullptr, nullptr, hInst, nullptr);

    if (!CreateDX11(g_hwnd)) {
        DestroyWindow(g_hwnd); UnregisterClassW(wc.lpszClassName, hInst); return 1;
    }
    ShowWindow(g_hwnd, SW_SHOWDEFAULT);
    UpdateWindow(g_hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;  // Screens manage their own size and position.
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    // Modern look: Segoe UI + dark palette + generous rounding
    if (!io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 19.0f))
        io.Fonts->AddFontDefault();
    g_fontBig = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeuib.ttf", 26.0f);
    ImGui::StyleColorsDark();
    auto& style = ImGui::GetStyle();
    style.FontSizeBase = 19.f;
    style.WindowRounding    = 0.f;
    style.ChildRounding     = 10.f;
    style.FrameRounding     = 6.f;
    style.GrabRounding      = 6.f;
    style.PopupRounding     = 8.f;
    style.FramePadding      = {10.f, 6.f};
    style.ItemSpacing       = {8.f, 8.f};
    style.WindowBorderSize  = 0.f;
    style.ChildBorderSize   = 0.f;
    ImVec4* c = style.Colors;
    c[ImGuiCol_WindowBg]        = {0.070f, 0.075f, 0.095f, 1.f};
    c[ImGuiCol_ChildBg]         = {0.070f, 0.075f, 0.095f, 0.f};
    c[ImGuiCol_PopupBg]         = {0.100f, 0.108f, 0.135f, 1.f};
    c[ImGuiCol_FrameBg]         = {0.135f, 0.145f, 0.180f, 1.f};
    c[ImGuiCol_FrameBgHovered]  = {0.180f, 0.195f, 0.240f, 1.f};
    c[ImGuiCol_FrameBgActive]   = {0.200f, 0.220f, 0.270f, 1.f};
    c[ImGuiCol_Header]          = {0.135f, 0.145f, 0.180f, 1.f};
    c[ImGuiCol_HeaderHovered]   = {0.180f, 0.195f, 0.240f, 1.f};
    c[ImGuiCol_HeaderActive]    = {0.200f, 0.220f, 0.270f, 1.f};
    c[ImGuiCol_Button]          = {0.165f, 0.180f, 0.225f, 1.f};
    c[ImGuiCol_ButtonHovered]   = {0.220f, 0.240f, 0.300f, 1.f};
    c[ImGuiCol_ButtonActive]    = {0.190f, 0.210f, 0.265f, 1.f};
    c[ImGuiCol_CheckMark]       = ui::ACCENT;
    c[ImGuiCol_SliderGrab]      = ui::ACCENT;
    c[ImGuiCol_SliderGrabActive]= ui::ACCENT;

    c[ImGuiCol_Text] = ui::TEXT_MAIN;
    c[ImGuiCol_TextDisabled] = ui::TEXT_DIM;
    c[ImGuiCol_NavCursor] = ui::ACCENT;
    c[ImGuiCol_TabSelectedOverline] = ui::ACCENT;
    c[ImGuiCol_TabSelected] = ui::CARD_BG_SEL;
    c[ImGuiCol_TabHovered] = ui::BTN_HOVER;
    c[ImGuiCol_Tab] = ui::CARD_BG;
    c[ImGuiCol_PlotHistogram] = ui::ACCENT;
    c[ImGuiCol_FrameBgActive] = ui::CARD_BG_SEL;
    c[ImGuiCol_WindowBg] = {.071f,.082f,.116f,1.f};
    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);
    TrySubmitThreadpoolCallback(updates::check,nullptr,nullptr);

    bool done = false;
    while (!done) {
        MSG msg;
        while (PeekMessage(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
            TranslateMessage(&msg); DispatchMessage(&msg);
            if (msg.message == WM_QUIT) done = true;
        }
        if (done || (g_exitAfterDisconnect && g_screen==AppScreen::Setup)) break;
        // Teardown can own g_padMutex while removing the virtual device.
        // Keep pumping window messages without waiting for that mutex.
        if (g_screen==AppScreen::Running) LaunchPendingPrograms();
        RefreshOverlay();

        if (g_screen.load() == AppScreen::Running && g_transportLost.exchange(false)) {
            g_connectError = "Controller disconnected. Reconnect the controller and press Connect.";
            BeginDisconnect();
        }
        if (IsIconic(g_hwnd)) {
            MsgWaitForMultipleObjectsEx(0, nullptr, 50, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            continue;
        }
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        switch (g_screen.load()) {
            case AppScreen::Setup:      DrawSetupScreen();      break;
            case AppScreen::Connecting: DrawConnectingScreen(); break;
            case AppScreen::Disconnecting: DrawConnectingScreen(); break;
            case AppScreen::Running:    DrawRunningScreen();    break;
        }

        ImGui::Render();
        const float cc[4] = {0.055f, 0.06f, 0.075f, 1.f};
        g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRTV, nullptr);
        g_pd3dDeviceContext->ClearRenderTargetView(g_mainRTV, cc);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_pSwapChain->Present(1, 0);
    }

    if (g_disconnectThread.joinable()) g_disconnectThread.join();
    else DoDisconnect();
    SaveSettings();
    if (g_vigem) { vigem_disconnect(g_vigem); vigem_free(g_vigem); g_vigem = nullptr; }

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    CleanupDX11();
    DestroyWindow(g_hwnd);
    UnregisterClassW(wc.lpszClassName, hInst);
    timeEndPeriod(1);
    return 0;
}
