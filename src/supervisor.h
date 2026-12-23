// SPDX-License-Identifier: GPL-3.0-only
// Keeps the helper and the connector going, without ever bothering anyone: whatever fails, SwiftKey's own words
// are back at once, the part is restarted a few times, and after that it stays off until the next start.
#pragma once
#include "elevated.h"
#include "setup.h"

// Also known to the window (ui/Background.cs), in the same order.
enum Phase { Off, Loading, Working, HelperFailed, AnotherCopy, CannotConnect, Paused, NoWindowsSupport };

struct Supervisor {
    std::atomic<int> phase{Off};
    std::atomic<LONG> connector{Starting};
    std::atomic<bool> wanted{false}, quit{false}, stopped{false};
    HANDLE wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE alive = nullptr, helper = nullptr, job = nullptr;
    Status* status = nullptr;
    void (*changed)() = nullptr;

    void Set(int value, const std::string& note = "") {
        if (!note.empty()) Log(note);
        if (phase.exchange(value) != value && changed) changed();
    }

    void Nap(DWORD ms) { WaitForSingleObject(wake, ms); }
    bool Go() const { return wanted && !quit; }

    static bool Answering() { return WaitNamedPipeW(PIPE_NAME, 1) || GetLastError() == ERROR_SEM_TIMEOUT; }

    bool StartHelper(LONG engine) {
        StopHelper();
        job = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        // The helper ends with the app. If it crashes, no error window appears.
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
        std::wstring data = DataFolder();
        data.pop_back();
        std::wstring engines;
        for (char c : Models(engine)) engines += (WCHAR)c;
        std::wstring command = L"\"" + ExeFolder() + L"gesture-engine.exe\" \"--data=" + data + L"\" --engines=" + engines + L" \"--pipe=" PIPE_NAME L"\"";
        if (Setting(L"log", 0)) command += L" --log=" APP_VERSION;
        SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdOutput = startup.hStdError = CreateFileW((data + L"\\helper.log").c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, CREATE_ALWAYS, 0, nullptr);
        PROCESS_INFORMATION process{};
        const bool ok = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, data.c_str(), &startup, &process);
        if (startup.hStdError != INVALID_HANDLE_VALUE) CloseHandle(startup.hStdError);
        if (!ok) return false;
        AssignProcessToJobObject(job, process.hProcess);
        ResumeThread(process.hThread);
        CloseHandle(process.hThread);
        helper = process.hProcess;
        return true;
    }

    void StopHelper() {
        if (job) CloseHandle(job);  // ends it
        if (helper) {
            WaitForSingleObject(helper, 5000);
            CloseHandle(helper);
        }
        job = helper = nullptr;
    }

    // Takes the mutex that keeps the connector connected, once nothing of an earlier run is left.
    bool Acquire() {
        for (int i = 0; i < 30 && Go(); i++) {
            const DWORD wait = WaitForSingleObject(alive, 300);
            if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) continue;
            if ((!status->pid && !status->host) || i > 20) {
                *status = {};
                return true;
            }
            ReleaseMutex(alive);  // lets the earlier connector notice and leave
            Sleep(200);
        }
        return false;
    }

    void Release() {
        ReleaseMutex(alive);
        for (int i = 0; i < 40 && (status->pid || status->host); i++) Sleep(100);
        connector = Starting;
    }

    // The models to load for a choice. SwiftKey isn't one of them, so blending it in needs no restart.
    static std::string Models(LONG engine) {
        const std::string all = ENGINES[engine].engines;
        return all.substr(0, all.find(",swiftkey"));
    }

    // Until it is switched off, or something can't be fixed by trying again.
    void Session(const std::wstring& version) {
        LONG engine = EngineSetting();
        bool logging = Setting(L"log", 0), connected = false;
        status->engine = engine;
        status->timeout = Setting(L"timeout", 250);
        std::vector<ULONGLONG> failures;
        int connectorStarts = 0, silent = 0;
        LONG beat = -1;
        while (Go()) {
            Set(phase == Working ? Working : Loading);
            const ULONGLONG started = GetTickCount64();
            bool answering = false;
            if (StartHelper(engine))
                while (Go() && !answering && WaitForSingleObject(helper, 100) == WAIT_TIMEOUT && GetTickCount64() - started < 120000) answering = Answering();
            if (answering) Log("helper ready after " + std::to_string((GetTickCount64() - started) / 1000) + " s");
            else if (Go()) Log("helper: didn't start, see helper.log");
            status->stuck = 0;
            while (Go() && answering) {
                if (!connected) {
                    if (connectorStarts++ >= 3 || !RunConnectorTask()) return Set(CannotConnect, "connector: couldn't be started");
                    connected = true;
                    silent = 0;
                }
                const LONG state = status->state;
                if (connector.exchange(state) != state) {
                    Log("connector: state " + std::to_string(state) + ", process " + std::to_string(status->pid) + ", error " + std::to_string(status->error));
                    if (changed) changed();
                }
                if (state == KeyboardRestarting) {
                    SaveSetting(L"paused", version);  // also after the next start, until Windows is updated or the person tries again
                    return Set(Paused);
                }
                if (state == LoadFailed || state == NotRecognised) return Set(CannotConnect);
                Set(Working);
                // The elevated process counts seconds. If it is gone, a restarted keyboard would stay unconnected.
                silent = status->beat == beat ? silent + 1 : 0;
                beat = status->beat;
                if (silent > 60) connected = false;
                if (const LONG chosen = EngineSetting(); Models(chosen) == Models(engine)) status->engine = engine = chosen;
                if (EngineSetting() != engine || (Setting(L"log", 0) != 0) != logging) break;
                if (status->stuck) {
                    Log("helper: too slow");
                    break;
                }
                if (WaitForSingleObject(helper, 0) != WAIT_TIMEOUT) {
                    DWORD code = 0;
                    GetExitCodeProcess(helper, &code);
                    Log("helper: stopped, code " + std::to_string((LONG)code));
                    break;
                }
                Nap(300);
            }
            if (!Go()) return;
            const LONG newEngine = EngineSetting();
            const bool newLogging = Setting(L"log", 0) != 0;
            if (newEngine != engine || newLogging != logging) {  // asked for, so not a failure
                engine = newEngine;
                logging = newLogging;
                status->engine = engine;
                failures.clear();
                Set(Loading);
                continue;
            }
            StopHelper();
            const ULONGLONG now = GetTickCount64();
            std::erase_if(failures, [&](ULONGLONG t) { return now - t > 30 * 60 * 1000; });
            failures.push_back(now);
            if (failures.size() > 4) return Set(HelperFailed, "helper: failed repeatedly, SwiftKey stays in charge");
            Set(Loading);
            for (ULONGLONG until = now + (1000ull << (2 * failures.size() - 2)); Go() && GetTickCount64() < until;) Nap(200);  // 1, 4, 16, 64 s
        }
    }

    void Run() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        alive = CreateMutexW(nullptr, FALSE, ALIVE_NAME);
        status = OpenStatus(true);
        while (!quit) {
            if (!wanted || !alive || !status) {
                Nap(INFINITE);
                continue;
            }
            bool supported;
            const std::wstring version = KeyboardVersion(supported);
            if (!supported) Set(NoWindowsSupport, "this Windows version isn't supported");
            else if (SettingText(L"paused") == version) Set(Paused);
            else if (!Acquire()) Go() ? Set(AnotherCopy, "another copy is running") : void();
            else {
                std::string files;
                for (WCHAR c : version) files += (char)c;
                Log("on, engines " + std::string(ENGINES[EngineSetting()].engines) + ", keyboard files " + files);
                try {
                    Session(version);
                } catch (...) {
                    Set(HelperFailed, "unexpected error");
                }
                StopHelper();
                Release();
            }
            if (wanted && !quit) wanted = false;  // stays as it is until the person or the next start tries again
            else Set(Off, "off");
        }
        stopped = true;
    }

    void Switch(bool on) {
        if (on) SaveSetting(L"paused", L"");
        if (!on) phase = Off;
        wanted = on;
        SetEvent(wake);
        if (changed) changed();
    }
};
