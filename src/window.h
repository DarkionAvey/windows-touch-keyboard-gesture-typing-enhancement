// SPDX-License-Identifier: GPL-3.0-only
// The settings window is a separate WinUI 3 program, so that none of it is in memory while it is closed.
// It travels inside this program and is unpacked for the person who opens it.
#pragma once
#include "elevated.h"
#include "setup.h"
#include "ui-id.h"  // written by build.ps1

constexpr PCWSTR WINDOW_CLASS = SWIPE_NAME L"-background";
#ifdef SWIPE_TEST
constexpr PCWSTR RUN_VALUE = SWIPE_NAME;
#else
constexpr PCWSTR RUN_VALUE = APP_NAME;
#endif

static HANDLE g_ui;  // the running window's process
static SRWLOCK g_uiLock = SRWLOCK_INIT;

// UI_ID changes with the contents, so a new version never mixes with an old one.
static std::wstring UnpackWindow() {
    const std::wstring data = DataFolder(), folder = data + L"ui-" UI_ID, exe = folder + L"\\TouchKeyboardGestureEnhancementSettings.exe";
    if (Exists(exe)) return exe;
    SHCreateDirectoryExW(nullptr, data.substr(0, data.size() - 1).c_str(), nullptr);
    WIN32_FIND_DATAW found;
    const HANDLE search = FindFirstFileW((data + L"ui-*").c_str(), &found);
    if (search != INVALID_HANDLE_VALUE) {
        do Remove(data + found.cFileName);
        while (FindNextFileW(search, &found));
        FindClose(search);
    }
    const HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(105), (PCWSTR)RT_RCDATA);
    const DWORD size = resource ? SizeofResource(nullptr, resource) : 0;
    const std::wstring zip = data + L"ui.zip", partial = folder + L".partial";
    const HANDLE file = CreateFileW(zip.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (!size || file == INVALID_HANDLE_VALUE) return L"";
    DWORD written = 0;
    bool ok = WriteFile(file, LockResource(LoadResource(nullptr, resource)), size, &written, nullptr) && written == size;
    CloseHandle(file);
    CreateDirectoryW(partial.c_str(), nullptr);
    const std::atomic<bool> never{false};
    ok = ok && !RunHidden(L"\"" + System32(L"tar.exe") + L"\" -xf ..\\ui.zip", partial, never);
    DeleteFileW(zip.c_str());
    for (int i = 0; ok && i < 20 && !Exists(exe); i++)  // a virus scanner may still have files open
        if (!MoveFileExW(partial.c_str(), folder.c_str(), 0)) Sleep(300);
    return Exists(exe) ? exe : L"";
}

static BOOL CALLBACK ShowWindowOf(HWND window, LPARAM pid) {
    DWORD owner = 0;
    GetWindowThreadProcessId(window, &owner);
    if (owner != (DWORD)pid || !IsWindowVisible(window) || GetWindow(window, GW_OWNER)) return TRUE;
    if (IsIconic(window)) ShowWindow(window, SW_RESTORE);
    SetForegroundWindow(window);
    return FALSE;
}

static bool OpenWindow(bool uninstall = false) {
    AcquireSRWLockExclusive(&g_uiLock);
    bool ok = true;
    if (g_ui && WaitForSingleObject(g_ui, 0) == WAIT_TIMEOUT) {
        EnumWindows(ShowWindowOf, GetProcessId(g_ui));
    } else {
        if (g_ui) CloseHandle(g_ui);
        g_ui = nullptr;
        const std::wstring exe = UnpackWindow();
        std::wstring data = DataFolder();
        data.pop_back();
#ifdef SWIPE_TEST
        const std::wstring installed = ExePath();
#else
        const std::wstring installed = ProgramFolder() + L"touch-keyboard-gesture-enhancement.exe";
#endif
        std::wstring command = L"\"" + exe + L"\" \"--background=" + WINDOW_CLASS + L"\" \"--exe=" + ExePath() + L"\" \"--installed=" + installed + L"\" \"--data=" + data +
                               L"\" \"--run=" + RUN_VALUE + L"\"" + (Installed() ? L"" : L" --new") + (uninstall ? L" --uninstall" : L"");
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        ok = !exe.empty() && CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process);
        if (ok) {
            AllowSetForegroundWindow(process.dwProcessId);
            CloseHandle(process.hThread);
            g_ui = process.hProcess;
        } else Log("window: couldn't be opened, error " + std::to_string(GetLastError()));
    }
    ReleaseSRWLockExclusive(&g_uiLock);
    return ok;
}
