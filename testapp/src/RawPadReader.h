#pragma once
#include <Windows.h>
#include <cstddef>
#include <cstring>
#include <string>
#include <vector>

// Own the background gamepad subscription on the input thread. Matching the
// opened HID collection by path also distinguishes two pads of the same model.
class RawPadReader {
    HWND window_ = nullptr;
    HANDLE device_ = nullptr;
    RAWINPUTDEVICE subscription_{};
    std::vector<BYTE> packet_;
    size_t offset_ = 0, end_ = 0;
    DWORD stride_ = 0;

    bool unpack(HRAWINPUT message) {
        UINT size = 0;
        if (GetRawInputData(message, RID_INPUT, nullptr, &size, sizeof(RAWINPUTHEADER)) != 0) return false;
        packet_.resize(size);
        constexpr size_t start = offsetof(RAWINPUT, data.hid.bRawData);
        if (size < start || GetRawInputData(message, RID_INPUT, packet_.data(), &size, sizeof(RAWINPUTHEADER)) != size)
            return false;
        const auto& raw = *reinterpret_cast<const RAWINPUT*>(packet_.data());
        if (raw.header.dwType != RIM_TYPEHID || raw.header.hDevice != device_) return false;
        const auto& hid = raw.data.hid;
        if (!hid.dwSizeHid || !hid.dwCount || hid.dwCount > (size - start) / hid.dwSizeHid) return false;
        stride_ = hid.dwSizeHid;
        offset_ = start;
        end_ = start + size_t(hid.dwCount) * stride_;
        return true;
    }

public:
    bool open(const std::string& path) {
        UINT count = 0;
        if (GetRawInputDeviceList(nullptr, &count, sizeof(RAWINPUTDEVICELIST)) != 0 || !count) return false;
        std::vector<RAWINPUTDEVICELIST> devices(count);
        const UINT n = GetRawInputDeviceList(devices.data(), &count, sizeof(RAWINPUTDEVICELIST));
        if (n == UINT(-1)) return false;
        for (UINT i = 0; i < n; ++i) {
            if (devices[i].dwType != RIM_TYPEHID) continue;
            UINT length = 0;
            HANDLE handle = devices[i].hDevice;
            if (GetRawInputDeviceInfoA(handle, RIDI_DEVICENAME, nullptr, &length) != 0 || !length) continue;
            std::string name(length + 1, '\0');
            if (GetRawInputDeviceInfoA(handle, RIDI_DEVICENAME, name.data(), &length) == UINT(-1) ||
                _stricmp(name.c_str(), path.c_str())) continue;
            RID_DEVICE_INFO info{sizeof(info)};
            UINT size = sizeof(info);
            if (GetRawInputDeviceInfoA(handle, RIDI_DEVICEINFO, &info, &size) == UINT(-1)) return false;
            window_ = CreateWindowExW(0, L"STATIC", L"", 0, 0,0,0,0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
            if (!window_) return false;
            subscription_ = {info.hid.usUsagePage, info.hid.usUsage, RIDEV_INPUTSINK | RIDEV_DEVNOTIFY, window_};
            if (!RegisterRawInputDevices(&subscription_, 1, sizeof(subscription_))) return false;
            device_ = handle;
            return true;
        }
        return false;
    }

    ~RawPadReader() {
        if (device_) {
            subscription_.dwFlags = RIDEV_REMOVE;
            subscription_.hwndTarget = nullptr;
            RegisterRawInputDevices(&subscription_, 1, sizeof(subscription_));
        }
        if (window_) DestroyWindow(window_);
    }

    DWORD read(std::vector<BYTE>& buffer, DWORD& bytes) {
        const auto deadline = GetTickCount64() + 200;
        while (offset_ == end_) {
            MSG msg{};
            if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.hwnd == window_ && msg.message == WM_INPUT_DEVICE_CHANGE && msg.wParam == GIDC_REMOVAL &&
                    reinterpret_cast<HANDLE>(msg.lParam) == device_) return ERROR_DEVICE_NOT_CONNECTED;
                if (msg.hwnd == window_ && msg.message == WM_INPUT) unpack(reinterpret_cast<HRAWINPUT>(msg.lParam));
                DispatchMessageW(&msg);
            }
            if (offset_ < end_) break;
            const auto now = GetTickCount64();
            if (now >= deadline) return ERROR_TIMEOUT;
            if (MsgWaitForMultipleObjectsEx(0, nullptr, DWORD(deadline - now), QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_FAILED)
                return GetLastError();
        }
        if (stride_ > buffer.size()) return ERROR_INSUFFICIENT_BUFFER;
        memcpy(buffer.data(), packet_.data() + offset_, stride_);
        offset_ += stride_;
        bytes = stride_;
        return ERROR_SUCCESS;
    }
};
