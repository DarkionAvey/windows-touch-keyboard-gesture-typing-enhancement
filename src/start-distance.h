// SPDX-License-Identifier: GPL-3.0-only
// The "Use custom swipe-start distance" option: tells swipe-start.dll the distance for the layout the keyboard has now.
#pragma once
#include "supervisor.h"
#include "../engine/layout.h"

struct StartDistance {
    const Supervisor& supervisor;
    HANDLE wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::atomic<bool> quit{false}, unavailable{false};  // unavailable: this Windows build isn't known

    // A key's width in the keyboard's own units, as calibrated; before that, as measured on the usual size.
    static double KeyWidth(const std::string& layout) {
        const std::wstring file = DataFolder() + L"settings.ini", name(layout.begin(), layout.end());
        for (PCWSTR section : {L"calibration-keys", L"calibration"}) {
            WCHAR text[128];
            GetPrivateProfileStringW(section, name.c_str(), L"", text, (DWORD)std::size(text), file.c_str());
            const double scale = wcstod(text, nullptr);
            if (scale > .3 && scale < 9) return 30 * scale;
        }
        return layout.starts_with("narrow") ? 30 : 74.8;
    }

    void Run() {
        const Layout keyboard;
        HMODULE dll = nullptr;
        LONG shown = -1;
        while (!quit) {
            const bool on = supervisor.phase == Working && Setting(L"start_distance", 0);
            if (on && !dll) dll = LoadLibraryW((ExeFolder() + L"swipe-start.dll").c_str());
            if (on && dll) {
                const std::string layout = keyboard.name();
                const double distance = KeyWidth(layout) * std::clamp(Setting(L"start_distance_percent", 50), 10, 200) / 100;
                const LONG result = ((LONG (*)(float))(void*)GetProcAddress(dll, "Apply"))((float)distance);
                unavailable = result == 2;
                if (result != shown) Log("swipe-start distance: " + std::string(result == 1 ? "in use" : result == 2 ? "not possible on this Windows build" : "waiting for the keyboard"));
                shown = result;
            } else if (dll) {
                ((void (*)())(void*)GetProcAddress(dll, "Leave"))();
                FreeLibrary(dll);
                dll = nullptr;
                shown = -1;
                Log("swipe-start distance: Windows' own");
            }
            WaitForSingleObject(wake, on ? 1000 : INFINITE);  // the layout may change at any time
        }
        if (dll) ((void (*)())(void*)GetProcAddress(dll, "Leave"))();
    }
};
