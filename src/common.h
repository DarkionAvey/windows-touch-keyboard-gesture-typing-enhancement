// SPDX-License-Identifier: GPL-3.0-only
// Folders, settings and the event log, shared by the parts of the app.
#pragma once
#include "shared.h"
#include "version.h"  // made by build.ps1 from the VERSION file
#include <shlobj.h>
#include <stdio.h>
#include <atomic>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

constexpr PCWSTR APP_NAME = L"Touch Keyboard Gesture Enhancement";

static std::wstring Known(REFKNOWNFOLDERID id) {
    PWSTR path = nullptr;
    std::wstring result = SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &path)) ? path : L"";
    CoTaskMemFree(path);
    return result;
}

static std::wstring ExePath() {
    WCHAR path[32768];
    return {path, GetModuleFileNameW(nullptr, path, (DWORD)std::size(path))};
}

static std::wstring ExeFolder() {
    const std::wstring path = ExePath();
    return path.substr(0, path.rfind(L'\\') + 1);
}

static std::wstring System32(PCWSTR file) { return Known(FOLDERID_System) + L"\\" + file; }

// Only administrators can change this folder. That matters: the connector runs elevated without asking each time.
static std::wstring ProgramFolder() { return Known(FOLDERID_ProgramFiles) + L"\\" + APP_NAME + L"\\"; }

// Downloads, settings and logs belong to the person using the app.
static const std::wstring& DataFolder() {
#ifdef SWIPE_TEST
    static const std::wstring folder = std::wstring(_wgetenv(L"SWIPE_TEST_DATA")) + L"\\";
#else
    static const std::wstring folder = Known(FOLDERID_LocalAppData) + L"\\" + APP_NAME + L"\\";
#endif
    return folder;
}

static bool Exists(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

static bool Installed() {
#ifdef SWIPE_TEST
    return !_wgetenv(L"SWIPE_TEST_NOT_INSTALLED");
#else
    return !_wcsicmp(ExeFolder().c_str(), ProgramFolder().c_str());
#endif
}

static int Setting(PCWSTR name, int fallback) {
    return (int)GetPrivateProfileIntW(L"swipe", name, fallback, (DataFolder() + L"settings.ini").c_str());
}
static std::wstring SettingText(PCWSTR name) {
    WCHAR value[128];
    GetPrivateProfileStringW(L"swipe", name, L"", value, (DWORD)std::size(value), (DataFolder() + L"settings.ini").c_str());
    return value;
}
static void SaveSetting(PCWSTR name, const std::wstring& value) {
    WritePrivateProfileStringW(L"swipe", name, value.c_str(), (DataFolder() + L"settings.ini").c_str());
}

static LONG EngineSetting() {
    const std::wstring value = SettingText(L"engine");
    for (size_t i = 0; i < std::size(ENGINES); i++)
        if (!_wcsicmp(ENGINES[i].setting, value.c_str())) return (LONG)i;
    return (LONG)std::size(ENGINES) - 1;
}

// What happened and when. Never what was typed.
static void Log(const std::string& event) {
    const std::wstring path = DataFolder() + L"app.log";
    WIN32_FILE_ATTRIBUTE_DATA info;
    const bool restart = GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info) && info.nFileSizeLow > 200000;
    const HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, restart ? TRUNCATE_EXISTING : OPEN_ALWAYS, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    char line[600];
    const int size = snprintf(line, sizeof(line), "%04d-%02d-%02d %02d:%02d:%02d %s\r\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, event.c_str());
    DWORD written;
    if (size > 0) WriteFile(file, line, (DWORD)std::min<int>(size, sizeof(line) - 1), &written, nullptr);
    CloseHandle(file);
}

// Runs a program without a window. Returns its exit code, or -1 if it didn't start or was cancelled.
static int RunHidden(std::wstring command, const std::wstring& folder, const std::atomic<bool>& cancel, const std::wstring& output = L"NUL") {
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = startup.hStdError = CreateFileW(output.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, CREATE_ALWAYS, 0, nullptr);
    PROCESS_INFORMATION process{};
    // In a job, so that a cancelled or closed app doesn't leave anything running.
    const HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    DWORD code = (DWORD)-1;
    if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, folder.c_str(), &startup, &process)) {
        AssignProcessToJobObject(job, process.hProcess);
        ResumeThread(process.hThread);
        while (WaitForSingleObject(process.hProcess, 200) == WAIT_TIMEOUT && !cancel) {}
        if (!cancel) GetExitCodeProcess(process.hProcess, &code);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
    CloseHandle(job);
    CloseHandle(startup.hStdOutput);
    return (int)code;
}
