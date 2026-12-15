#pragma once

#include <Windows.h>
#include <array>
#include <cstdint>

enum SystemButton : uint8_t { HomeButton = 1, CaptureButton = 2, ChatButton = 4 };

// Keep the decision for the entire press, including when Game Bar opens
// while the user is still holding Guide.
struct HomePress {
    bool consumed = false;
    bool update(bool xboxEnabled, bool down, bool rising, uint64_t observed, uint64_t now) {
        if (!xboxEnabled || !down) consumed=false;
        else if (rising) {
            consumed=observed && now-observed<=350;
            return consumed;
        }
        return false;
    }
};

inline uint8_t DecodeSystemButtons(const uint8_t* data, size_t size, bool nativeUsb, bool secondGen) {
    if (size < 12) return 0;
    if (nativeUsb) {
        const uint8_t bits = data[5];
        return (bits & 1 ? HomeButton : 0) | (bits & 2 ? CaptureButton : 0)
             | (secondGen && (bits & 0x10) ? ChatButton : 0);
    }
    // Classic 0x30/0x31 and the extended Switch 2 GATT report.
    return secondGen ? (data[5] >> 4) & 7 : (data[4] >> 4) & 3;
}

struct KeyChord {
    int key = 0;
    int mods = 0;
};

constexpr KeyChord DefaultCapture{VK_SNAPSHOT, MOD_WIN};

inline bool ExtendedKey(int key) {
    return (MapVirtualKeyW(key, MAPVK_VK_TO_VSC_EX) >> 8) == 0xe0;
}

// Keep only the key-downs we actually inserted, so releasing a shortcut
// doesn't release modifiers the user was already holding on the keyboard.
struct PressedKeys {
    std::array<WORD, 8> keys{};
    UINT count = 0;

    bool contains(WORD key) const {
        for (UINT i = 0; i < count; ++i) if (keys[i] == key) return true;
        return false;
    }

    void release() {
        if (!count) return;
        INPUT events[8]{};
        for (UINT i = 0; i < count; ++i) {
            auto key = keys[count - 1 - i];
            events[i].type = INPUT_KEYBOARD;
            events[i].ki.wVk = key;
            events[i].ki.dwFlags = KEYEVENTF_KEYUP | (ExtendedKey(key) ? KEYEVENTF_EXTENDEDKEY : 0);
        }
        count -= SendInput(count, events, sizeof(INPUT));
    }

    // One ownership set for C, GL and GR, so overlapping chords share modifiers.
    void sync(const std::array<KeyChord,3>& held) {
        PressedKeys desired;
        auto add = [&](WORD key) { if (!desired.contains(key)) desired.keys[desired.count++]=key; };
        for (auto c : held) if (c.key) {
            if (c.mods & MOD_CONTROL) add(VK_CONTROL);
            if (c.mods & MOD_SHIFT) add(VK_SHIFT);
            if (c.mods & MOD_ALT) add(VK_MENU);
            if (c.mods & MOD_WIN) add(VK_LWIN);
        }
        for (auto c : held) if (c.key) add(WORD(c.key));
        auto send=[](WORD k,bool up) {
            INPUT event{};
            event.type=INPUT_KEYBOARD;
            event.ki.wVk=k;
            event.ki.dwFlags=(up ? KEYEVENTF_KEYUP : 0) | (ExtendedKey(k) ? KEYEVENTF_EXTENDEDKEY : 0);
            return SendInput(1,&event,sizeof(INPUT))==1;
        };
        for (UINT i=count; i>0; --i) {
            WORD k=keys[i-1];
            if (desired.contains(k) || !send(k,true)) continue;
            for (UINT j=i; j<count; ++j) keys[j-1]=keys[j];
            --count;
        }
        for (UINT i=0; i<desired.count && count<keys.size(); ++i) {
            WORD k=desired.keys[i];
            if (contains(k) || (GetAsyncKeyState(k)&0x8000) ||
                (k==VK_LWIN && (GetAsyncKeyState(VK_RWIN)&0x8000))) continue;
            if (send(k,false)) keys[count++]=k;
        }
    }

    void press(KeyChord chord, const PressedKeys& other) {
        if (count || !chord.key || other.contains(WORD(chord.key)) || (GetAsyncKeyState(chord.key) & 0x8000)) return;
        INPUT events[8]{};
        auto add = [&](WORD key) {
            if (contains(key) || other.contains(key) || (GetAsyncKeyState(key) & 0x8000)) return;
            keys[count] = key;
            events[count].type = INPUT_KEYBOARD;
            events[count].ki.wVk = key;
            events[count].ki.dwFlags = ExtendedKey(key) ? KEYEVENTF_EXTENDEDKEY : 0;
            ++count;
        };
        if (chord.mods & MOD_CONTROL) add(VK_CONTROL);
        if (chord.mods & MOD_SHIFT) add(VK_SHIFT);
        if (chord.mods & MOD_ALT) add(VK_MENU);
        if ((chord.mods & MOD_WIN) && !(GetAsyncKeyState(VK_RWIN) & 0x8000)) add(VK_LWIN);
        add(WORD(chord.key));
        const UINT requested = count;
        if (requested) count = SendInput(requested, events, sizeof(INPUT));
        if (count != requested) release();
    }
};
