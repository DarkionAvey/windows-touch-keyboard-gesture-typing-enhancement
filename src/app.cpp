// SPDX-License-Identifier: GPL-3.0-only
// The background part of Touch Keyboard Gesture Enhancement: the icon next to the clock, the helper and the connection to the
// keyboard. Its settings window is a program of its own (window.h, ui/).
// Arguments: none (opens the window), --startup, --setup (starts downloading), --uninstall (opens the window
// to ask), --remove-all, and for its elevated copies --connect, --install <user>, --remove.
#include "supervisor.h"
#include "start-distance.h"
#include "window.h"
#include <windowsx.h>
#include <shellapi.h>

constexpr PCWSTR RUN_KEY = LR"(Software\Microsoft\Windows\CurrentVersion\Run)";
// The window sends these (ui/Background.cs).
enum { WM_STATE = WM_APP + 1, WM_SWITCH, WM_SETTINGS, WM_BEGIN_SETUP, WM_QUIT_APP = WM_APP + 6, WM_OPEN, WM_TRAY = WM_APP + 100, WM_CHANGED };

static HWND g_window;
static Supervisor g_supervisor;
static StartDistance g_startDistance{g_supervisor};
static Setup* g_setup;
static int g_lastProblem;
static UINT g_taskbarCreated;
static int (WINAPI* g_setAppMode)(int);
static void (WINAPI* g_flushMenus)();

static void StartWithWindows(bool on) {
    const std::wstring command = L"\"" + ExePath() + L"\" --startup";
    if (on) RegSetKeyValueW(HKEY_CURRENT_USER, RUN_KEY, RUN_VALUE, REG_SZ, command.c_str(), (DWORD)(command.size() + 1) * 2);
    else RegDeleteKeyValueW(HKEY_CURRENT_USER, RUN_KEY, RUN_VALUE);
}

// --- icon next to the clock -------------------------------------------------

static bool IsOn() { return g_supervisor.phase == Working && (g_supervisor.connector == Connected || g_supervisor.connector == WaitingForEngine); }

static PCWSTR Describe() {
    if (g_setup) return L"setting up";
    if (IsOn()) return L"on";
    if (g_supervisor.phase == Loading || g_supervisor.phase == Working) return L"starting";
    return g_supervisor.phase == Off ? L"off" : L"not working, open to see why";
}

static void Tray(DWORD action) {
    DWORD light = 0, size = sizeof(light);  // the taskbar has its own light or dark setting
    RegGetValueW(HKEY_CURRENT_USER, LR"(Software\Microsoft\Windows\CurrentVersion\Themes\Personalize)", L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
    const UINT dpi = GetDpiForWindow(g_window);
    NOTIFYICONDATAW data{};
    data.cbSize = sizeof(data);
    data.hWnd = g_window;
    data.uID = 1;
    data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    data.uCallbackMessage = WM_TRAY;
    data.hIcon = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW((light ? 4 : 2) + (IsOn() ? 0 : 1)), IMAGE_ICON, GetSystemMetricsForDpi(SM_CXSMICON, dpi),
                                   GetSystemMetricsForDpi(SM_CYSMICON, dpi), 0);
    swprintf(data.szTip, std::size(data.szTip), L"%ls: %ls", APP_NAME, Describe());
    Shell_NotifyIconW(action, &data);
    if (data.hIcon) DestroyIcon(data.hIcon);
    if (action != NIM_ADD) return;
    data.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &data);
}

// Windows draws the menu. These two let it use its own dark style; Explorer uses the same ones.
static void FollowTheme() {
    if (g_setAppMode) g_setAppMode(1);
    if (g_flushMenus) g_flushMenus();
}

static void Switch(bool on) {
    SaveSetting(L"enabled", on ? L"1" : L"0");
    g_supervisor.Switch(on);
}

static void Menu(int x, int y) {
    const HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, 1, L"Open");
    if (!g_setup && Ready()) AppendMenuW(menu, MF_STRING, 2, g_supervisor.wanted ? L"Turn off" : L"Turn on");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 3, L"Quit");
    SetMenuDefaultItem(menu, 1, FALSE);
    SetForegroundWindow(g_window);
    const int choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, x, y, 0, g_window, nullptr);
    PostMessageW(g_window, WM_NULL, 0, 0);
    DestroyMenu(menu);
    if (choice == 1) PostMessageW(g_window, WM_OPEN, 0, 0);
    if (choice == 2) Switch(!g_supervisor.wanted);
    if (choice == 3) PostMessageW(g_window, WM_QUIT_APP, 0, 0);
}

// --- setup ------------------------------------------------------------------

static void BeginSetup() {
    if (g_setup) return;
    g_lastProblem = 0;
    g_setup = new Setup;
    std::thread([setup = g_setup] { RunSetup(*setup); }).detach();
    SetTimer(g_window, 1, 250, nullptr);
    Tray(NIM_MODIFY);
}

static void SetupFinished() {
    KillTimer(g_window, 1);
    g_lastProblem = g_setup->problem;
    delete g_setup;
    g_setup = nullptr;
    if (!g_lastProblem) {
        if (!Setting(L"configured", 0)) {
            SaveSetting(L"configured", L"1");
            StartWithWindows(true);
        }
        Switch(true);
    }
    Tray(NIM_MODIFY);
}

// Everything the window shows, in one number: see ui/Background.cs.
static LRESULT State() {
    const bool ready = !g_setup && Ready();
    return (LRESULT)1 | (LRESULT)g_supervisor.phase << 4 | (LRESULT)g_supervisor.connector << 8 | (LRESULT)g_supervisor.wanted << 12 | (LRESULT)(g_setup != nullptr) << 13 |
           (LRESULT)g_startDistance.unavailable << 14 | (LRESULT)ready << 15 | (LRESULT)(g_setup ? (int)g_setup->percent : 0) << 16 | (LRESULT)g_lastProblem << 24 |
           (LRESULT)(g_setup ? (int)g_setup->step : 0) << 28;
}

static void CloseTheWindow() {
    if (!g_ui) return;
    EnumWindows([](HWND window, LPARAM pid) -> BOOL {
        DWORD owner = 0;
        GetWindowThreadProcessId(window, &owner);
        if (owner == (DWORD)pid && IsWindowVisible(window)) PostMessageW(window, WM_CLOSE, 0, 0);
        return TRUE;
    }, GetProcessId(g_ui));
}

static LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM w, LPARAM l) {
    switch (message) {
        case WM_STATE: return State();
        case WM_SWITCH: Switch(w); return 0;
        case WM_SETTINGS: SetEvent(g_supervisor.wake); SetEvent(g_startDistance.wake); return 0;
        case WM_BEGIN_SETUP: BeginSetup(); return 0;
        case WM_OPEN: std::thread([w] { OpenWindow(w); }).detach(); return 0;  // may have to unpack it first
        case WM_CHANGED: Tray(NIM_MODIFY); return 0;
        case WM_TIMER:
            if (g_setup && g_setup->done) SetupFinished();
            return 0;
        case WM_TRAY:
            if (LOWORD(l) == WM_CONTEXTMENU) Menu(GET_X_LPARAM(w), GET_Y_LPARAM(w));
            else if (LOWORD(l) == NIN_SELECT || LOWORD(l) == NIN_KEYSELECT) PostMessageW(window, WM_OPEN, 0, 0);
            return 0;
        case WM_SETTINGCHANGE:
            if (l && !wcscmp((PCWSTR)l, L"ImmersiveColorSet")) {
                FollowTheme();
                Tray(NIM_MODIFY);
            }
            return 0;
        case WM_DPICHANGED: Tray(NIM_MODIFY); return 0;
        case WM_QUIT_APP:
            CloseTheWindow();
            DestroyWindow(window);
            return 0;
        case WM_ENDSESSION:
            if (w) DestroyWindow(window);
            return 0;
        case WM_DESTROY:
            Tray(NIM_DELETE);
            PostQuitMessage(0);
            return 0;
    }
    if (message == g_taskbarCreated && g_taskbarCreated) Tray(NIM_ADD);  // Explorer restarted
    return DefWindowProcW(window, message, w, l);
}

// --- removal ----------------------------------------------------------------

static int RemoveAll() {
    if (!RunElevated(nullptr, L"--remove")) {
        ShellExecuteW(nullptr, L"open", ExePath().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return 1;
    }
    const HWND running = FindWindowW(WINDOW_CLASS, nullptr);
    DWORD pid = 0;
    if (running) GetWindowThreadProcessId(running, &pid);
    const HANDLE process = pid ? OpenProcess(SYNCHRONIZE, FALSE, pid) : nullptr;
    if (running) PostMessageW(running, WM_QUIT_APP, 0, 0);
    if (process) WaitForSingleObject(process, 20000);
    StartWithWindows(false);
    std::wstring folder = DataFolder();
    folder.pop_back();
    std::vector<std::wstring> ours = {L"models", L"onnxruntime", L"onnxruntime.partial", L"downloads", L"en.combined", L"en.combined.partial",
                                      L"settings.ini", L"app.log", L"helper.log", L"debug.log", L"calibration.txt", L"ui.zip"};
    WIN32_FIND_DATAW found;
    const HANDLE search = FindFirstFileW((folder + L"\\ui-*").c_str(), &found);
    if (search != INVALID_HANDLE_VALUE) {
        do ours.push_back(found.cFileName);
        while (FindNextFileW(search, &found));
        FindClose(search);
    }
    for (int i = 0; i < 20; i++) {  // the window may still be closing
        bool all = true;
        for (const auto& name : ours) all &= Remove(folder + L"\\" + name);
        if (all) break;
        Sleep(500);
    }
    RemoveDirectoryW(folder.c_str());  // stays if the person put something else there
    return 0;
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);  // also for the helper: no error windows, ever
    SetDllDirectoryW(L"");
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    int count = 0;
    PWSTR* list = CommandLineToArgvW(GetCommandLineW(), &count);
    const std::wstring action = count > 1 ? list[1] : L"";
    if (action == L"--connect") return ConnectorMain();
    if (action == L"--install") return count > 2 ? Install(list[2]) : 1;
    if (action == L"--remove") return Uninstall();
    if (action == L"--remove-all") return RemoveAll();
    if (!Installed()) return !OpenWindow();  // the download: its window installs this program and starts the copy

    // One per person. A second start only passes on what was asked.
    const HANDLE single = CreateMutexW(nullptr, FALSE, L"Local\\" SWIPE_NAME L"-single");
    if (single && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = nullptr;
        for (int i = 0; i < 20 && !(other = FindWindowW(WINDOW_CLASS, nullptr)); i++) Sleep(100);
        DWORD pid = 0;
        if (other) GetWindowThreadProcessId(other, &pid);
        AllowSetForegroundWindow(ASFW_ANY);
        if (other && action == L"--setup") PostMessageW(other, WM_BEGIN_SETUP, 0, 0);
        else if (other && action != L"--startup") PostMessageW(other, WM_OPEN, action == L"--uninstall", 0);
        return 0;
    }
    if (action == L"--startup" && !Ready()) return 0;

    if (const HMODULE theme = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        g_setAppMode = (int(WINAPI*)(int))(void*)GetProcAddress(theme, MAKEINTRESOURCEA(135));
        g_flushMenus = (void(WINAPI*)())(void*)GetProcAddress(theme, MAKEINTRESOURCEA(136));
    }
    FollowTheme();
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    WNDCLASSEXW type{};
    type.cbSize = sizeof(type);
    type.lpfnWndProc = WindowProc;
    type.hInstance = instance;
    type.lpszClassName = WINDOW_CLASS;
    RegisterClassExW(&type);
    g_window = CreateWindowExW(WS_EX_TOOLWINDOW, WINDOW_CLASS, APP_NAME, WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, instance, nullptr);  // never shown
    if (!g_window) return 1;
    SHCreateDirectoryExW(nullptr, DataFolder().substr(0, DataFolder().size() - 1).c_str(), nullptr);
    g_supervisor.changed = [] { PostMessageW(g_window, WM_CHANGED, 0, 0); SetEvent(g_startDistance.wake); };
    std::thread supervisor([] { g_supervisor.Run(); }), startDistance([] { g_startDistance.Run(); });
    Tray(NIM_ADD);

    if (action == L"--setup") BeginSetup();
    else if (Ready() && Setting(L"enabled", 1)) {
        if (action == L"--startup") g_supervisor.wanted = true, SetEvent(g_supervisor.wake);  // a pause after trouble stays in force
        else g_supervisor.Switch(true);
    }
    if (action.empty() || action == L"--uninstall") PostMessageW(g_window, WM_OPEN, !action.empty(), 0);

    for (MSG message; GetMessageW(&message, nullptr, 0, 0) > 0;) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    if (g_setup) g_setup->cancel = true;
    g_supervisor.quit = true;
    SetEvent(g_supervisor.wake);
    g_startDistance.quit = true;
    SetEvent(g_startDistance.wake);
    supervisor.join();
    startDistance.join();
    if (g_setup) for (int i = 0; i < 50 && !g_setup->done; i++) Sleep(100);
    ExitProcess(0);
}
