// SPDX-License-Identifier: GPL-3.0-only
// The few things that need administrator rights: installing, uninstalling, and placing the connector in the
// keyboard process. The last runs as a scheduled task, so it asks only once, at installation.
#pragma once
#include "common.h"
#include <sddl.h>
#include <shobjidl.h>
#include <taskschd.h>

constexpr PCWSTR TASK_NAME = L"Touch Keyboard Gesture Enhancement connector";
constexpr PCWSTR UNINSTALL_KEY = LR"(Software\Microsoft\Windows\CurrentVersion\Uninstall\Touch Keyboard Gesture Enhancement)";
constexpr struct { int id; PCWSTR name; } PARTS[] = {{101, L"connector.dll"}, {102, L"gesture-engine.exe"}, {103, L"THIRD-PARTY-NOTICES.txt"}, {104, L"LICENSE.txt"}, {106, L"keys.dll"}, {107, L"swipe-start.dll"}};

template <class T>
struct Com {
    T* p = nullptr;
    ~Com() { if (p) p->Release(); }
    T* operator->() { return p; }
};
struct Text {
    BSTR s;
    Text(const std::wstring& t) : s(SysAllocString(t.c_str())) {}
    ~Text() { SysFreeString(s); }
};

static bool TaskFolder(Com<ITaskFolder>& folder) {
    Com<ITaskService> service;
    const VARIANT none{};
    return SUCCEEDED(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER, IID_ITaskService, (void**)&service.p)) &&
           SUCCEEDED(service->Connect(none, none, none, none)) && SUCCEEDED(service->GetFolder(Text(L"\\").s, &folder.p));
}

static bool RunConnectorTask() {
#ifdef SWIPE_TEST
    std::wstring command = L"\"" + ExePath() + L"\" --connect";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    return CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
#else
    Com<ITaskFolder> folder;
    Com<IRegisteredTask> task;
    Com<IRunningTask> running;
    const VARIANT none{};
    return TaskFolder(folder) && SUCCEEDED(folder->GetTask(Text(TASK_NAME).s, &task.p)) && SUCCEEDED(task->Run(none, &running.p));
#endif
}

// Asks Windows for permission and waits. False if the person said no or it failed.
static bool RunElevated(HWND owner, const std::wstring& arguments) {
    const std::wstring path = ExePath();
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_NOCLOSEPROCESS;
    info.hwnd = owner;
    info.lpVerb = L"runas";
    info.lpFile = path.c_str();
    info.lpParameters = arguments.c_str();
    info.nShow = SW_HIDE;
    if (!ShellExecuteExW(&info) || !info.hProcess) return false;
    WaitForSingleObject(info.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(info.hProcess, &code);
    CloseHandle(info.hProcess);
    return !code;
}

// Moves a finished file into place. One that is in use is set aside and disappears at the next restart.
static bool Place(const std::wstring& ready, const std::wstring& path) {
    if (MoveFileExW(ready.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
    const std::wstring old = path + L"." + std::to_wstring(GetTickCount64()) + L".old";
    if (!MoveFileExW(path.c_str(), old.c_str(), 0)) return false;
    MoveFileExW(old.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
    return MoveFileExW(ready.c_str(), path.c_str(), 0);
}

static bool RegisterConnectorTask(const std::wstring& exe, const std::wstring& sid) {
    const std::wstring xml = LR"(<?xml version="1.0" encoding="UTF-16"?>
<Task version="1.3" xmlns="http://schemas.microsoft.com/windows/2004/02/mit/task">
<RegistrationInfo><Description>Connects Touch Keyboard Gesture Enhancement to the Windows touch keyboard. Started by Touch Keyboard Gesture Enhancement.</Description></RegistrationInfo>
<Principals><Principal id="Author"><UserId>)" + sid + LR"(</UserId><LogonType>InteractiveToken</LogonType><RunLevel>HighestAvailable</RunLevel></Principal></Principals>
<Settings><MultipleInstancesPolicy>Parallel</MultipleInstancesPolicy><DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>
<StopIfGoingOnBatteries>false</StopIfGoingOnBatteries><ExecutionTimeLimit>PT0S</ExecutionTimeLimit><Priority>5</Priority></Settings>
<Actions Context="Author"><Exec><Command>")" + exe + LR"("</Command><Arguments>--connect</Arguments></Exec></Actions></Task>)";
    // The person who installed it may start the task, but not change it.
    VARIANT access{}, none{};
    const Text sddl(L"D:P(A;;FA;;;BA)(A;;FA;;;SY)(A;;FRFX;;;" + sid + L")"), name(TASK_NAME), body(xml);
    access.vt = VT_BSTR;
    access.bstrVal = sddl.s;
    Com<ITaskFolder> folder;
    Com<IRegisteredTask> task;
    return TaskFolder(folder) && SUCCEEDED(folder->RegisterTask(name.s, body.s, TASK_CREATE_OR_UPDATE, none, none, TASK_LOGON_INTERACTIVE_TOKEN, access, &task.p));
}

static std::wstring ShortcutPath() { return Known(FOLDERID_CommonPrograms) + L"\\" + APP_NAME + L".lnk"; }

static int Install(const std::wstring& sid) {
    PSID parsed = nullptr;
    if (!ConvertStringSidToSidW(sid.c_str(), &parsed)) return 2;
    LocalFree(parsed);
    const std::wstring folder = ProgramFolder(), exe = folder + L"touch-keyboard-gesture-enhancement.exe";
    SHCreateDirectoryExW(nullptr, folder.substr(0, folder.size() - 1).c_str(), nullptr);
    for (const auto& part : PARTS) {
        const HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(part.id), (PCWSTR)RT_RCDATA);
        const DWORD size = resource ? SizeofResource(nullptr, resource) : 0;
        const std::wstring path = folder + part.name, ready = path + L".new";
        const HANDLE file = CreateFileW(ready.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        if (!size || file == INVALID_HANDLE_VALUE) return 3;
        DWORD written = 0;
        const bool ok = WriteFile(file, LockResource(LoadResource(nullptr, resource)), size, &written, nullptr) && written == size;
        CloseHandle(file);
        if (!ok || !Place(ready, path)) return 4;
    }
    if (_wcsicmp(ExePath().c_str(), exe.c_str()) && (!CopyFileW(ExePath().c_str(), (exe + L".new").c_str(), FALSE) || !Place(exe + L".new", exe))) return 5;
    DeleteFileW((exe + L":Zone.Identifier").c_str());  // the copy is no longer "a file from the internet"
    if (!RegisterConnectorTask(exe, sid)) return 6;

    Com<IShellLinkW> link;
    Com<IPersistFile> file;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, (void**)&link.p))) {
        link->SetPath(exe.c_str());
        link->SetDescription(L"Better swipe typing for the Windows touch keyboard");
        if (SUCCEEDED(link->QueryInterface(IID_IPersistFile, (void**)&file.p))) file->Save(ShortcutPath().c_str(), TRUE);
    }
    HKEY key;
    if (!RegCreateKeyExW(HKEY_LOCAL_MACHINE, UNINSTALL_KEY, 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr)) {
        const auto text = [&](PCWSTR name, const std::wstring& value) { RegSetValueExW(key, name, 0, REG_SZ, (const BYTE*)value.c_str(), (DWORD)(value.size() + 1) * 2); };
        const DWORD yes = 1;
        text(L"DisplayName", APP_NAME);
        text(L"DisplayVersion", APP_VERSION);
        text(L"DisplayIcon", exe);
        text(L"Publisher", L"DarkionAvey");
        text(L"URLInfoAbout", L"https://github.com/DarkionAvey/windows-touch-keyboard-gesture-typing-enhancement");
        text(L"UninstallString", L"\"" + exe + L"\" --uninstall");
        RegSetValueExW(key, L"NoModify", 0, REG_DWORD, (const BYTE*)&yes, 4);
        RegSetValueExW(key, L"NoRepair", 0, REG_DWORD, (const BYTE*)&yes, 4);
        RegCloseKey(key);
    }
    return 0;
}

static int Uninstall() {
    Com<ITaskFolder> folder;
    if (TaskFolder(folder)) folder->DeleteTask(Text(TASK_NAME).s, 0);
    RegDeleteKeyW(HKEY_LOCAL_MACHINE, UNINSTALL_KEY);
    DeleteFileW(ShortcutPath().c_str());
    // This program can't delete itself while it runs, so the command prompt does it as soon as it has ended.
    std::wstring path = ProgramFolder();
    path.pop_back();
    std::wstring command = L"\"" + System32(L"cmd.exe") + L"\" /d /c \"for /l %i in (1,1,40) do @(ping -n 3 127.0.0.1 >nul & rd /s /q \"" + path + L"\" 2>nul & if not exist \"" + path + L"\" exit)\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    return !CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, Known(FOLDERID_System).c_str(), &startup, &process);
}

// --- placing the connector --------------------------------------------------

static HWND FindKeyboard(DWORD& pid) {
#ifdef SWIPE_TEST
    const HWND window = FindWindowW(L"SwipeProtoTarget", nullptr);
    pid = 0;
    if (window) GetWindowThreadProcessId(window, &pid);
    return window;
#else
    const std::wstring expected = System32(L"ctfmon.exe");
    for (HWND window = nullptr; (window = FindWindowExW(nullptr, window, L"CicLoaderWndClass", nullptr));) {
        pid = 0;
        GetWindowThreadProcessId(window, &pid);
        const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        WCHAR path[MAX_PATH] = L"";
        DWORD size = MAX_PATH;
        if (process) {
            QueryFullProcessImageNameW(process, 0, path, &size);
            CloseHandle(process);
        }
        if (!_wcsicmp(path, expected.c_str())) return window;
    }
    return nullptr;
#endif
}

// The interfaces are undocumented, so only the Windows generation they were checked on is accepted. Within it,
// the connector itself checks that an updated engine still looks the same.
static std::wstring KeyboardVersion(bool& supported) {
    std::wstring version;
    supported = true;
    for (PCWSTR name : {L"FluencyDS.dll", L"InputService.dll", L"MTF.dll"}) {
        BYTE data[8192];
        VS_FIXEDFILEINFO* info = nullptr;
        UINT size = 0;
        const bool found = GetFileVersionInfoW(System32(name).c_str(), 0, sizeof(data), data) && VerQueryValueW(data, L"\\", (void**)&info, &size);
        supported = supported && found && HIWORD(info->dwFileVersionLS) == 26100;
        version += (found ? std::to_wstring(HIWORD(info->dwFileVersionLS)) + L"." + std::to_wstring(LOWORD(info->dwFileVersionLS)) : L"?") + L" ";
    }
    version.pop_back();
    return version;
}

static Status* OpenStatus(bool create) {
    const DWORD access = FILE_MAP_READ | FILE_MAP_WRITE;
    const HANDLE mapping = create ? CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Status), STATUS_NAME)
                                  : OpenFileMappingW(access, FALSE, STATUS_NAME);
    return mapping ? (Status*)MapViewOfFile(mapping, access, 0, 0, sizeof(Status)) : nullptr;
}

static int ConnectorMain() {
    Status* status = OpenStatus(false);
    const HANDLE alive = OpenMutexW(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE, ALIVE_NAME);
    if (!status || !alive) return 1;
    status->host = (LONG)GetCurrentProcessId();
    const HMODULE dll = LoadLibraryW((ExeFolder() + L"connector.dll").c_str());
    const auto entry = dll ? (HOOKPROC)GetProcAddress(dll, "Entry") : nullptr;
    DWORD current = (DWORD)status->pid;  // still connected from an earlier copy of this process
    int connections = 0;
    ULONGLONG connectedAt = 0;
    DWORD wait = WAIT_TIMEOUT;
    if (!entry) status->state = LoadFailed;
    else do {
        status->beat = status->beat + 1;
        DWORD pid;
        const HWND window = FindKeyboard(pid);
        if (!window || (current && pid == current)) continue;
        // One restart soon after connecting may be chance. After a second one, leave the keyboard alone.
        connections = GetTickCount64() - connectedAt < 10 * 60 * 1000 ? connections + 1 : 1;
        if (connections > 2) {
            status->state = KeyboardRestarting;
            break;
        }
        const DWORD thread = GetWindowThreadProcessId(window, nullptr);
        const HHOOK hook = SetWindowsHookExW(WH_GETMESSAGE, entry, dll, thread);
        status->error = hook ? 0 : (LONG)GetLastError();
        if (hook) {
            for (int i = 0; i < 50 && status->pid != (LONG)pid; i++) {
                PostThreadMessageW(thread, WM_NULL, 0, 0);
                Sleep(100);
            }
            UnhookWindowsHookEx(hook);
            PostThreadMessageW(thread, WM_NULL, 0, 0);  // Windows drops its reference on the next message
        }
        current = pid;
        connectedAt = GetTickCount64();
        if (status->pid != (LONG)pid) {
            status->state = LoadFailed;
            break;
        }
    } while ((wait = WaitForSingleObject(alive, 1000)) == WAIT_TIMEOUT);
    status->host = 0;
    if (wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED) ReleaseMutex(alive);
    return 0;
}
