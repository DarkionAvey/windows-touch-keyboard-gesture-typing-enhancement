// SPDX-License-Identifier: GPL-3.0-only
// Reads where the letter keys of the touch keyboard are. Scan, called by the app's window, has Windows load this DLL into the
// keyboard's interface process for a moment; there Entry looks up the keys, only their letters, places and sizes. Both
// sides see the same shared section. Nothing is changed, and Windows unloads the DLL again when the hook is removed.
#include <windows.h>
#include <roapi.h>
#include <winstring.h>
#include <tlhelp32.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <string_view>

struct Key { float x, y, width, height; };  // x, y: the middle
enum Result : LONG { Waiting, Reading, Found, NoKeys };
#define SHARED __attribute__((section(".shared"), used))
SHARED volatile LONG g_result = 0;
SHARED volatile LONG g_wanted = 0;  // the thread that should look
SHARED Key g_keys[26] = {};
SHARED float g_size[2] = {};
asm(".section .drectve,\"yn\"\n.ascii \" -section:.shared,rws\"\n.text\n");

namespace {
struct Ref {
    IUnknown* p = nullptr;
    Ref() = default;
    Ref(const Ref&) = delete;
    ~Ref() { if (p) p->Release(); }
    void** out() { return (void**)&p; }
    explicit operator bool() const { return p; }
};

// Calls a Windows Runtime method by its place in the interface.
template <class... A>
HRESULT Call(IUnknown* object, size_t slot, A... arguments) {
    return (*(HRESULT(STDMETHODCALLTYPE***)(void*, A...))object)[slot](object, arguments...);
}

constexpr GUID IID_WindowStatics = {0x93328409, 0x4EA1, 0x4AFA, {0x83, 0xDC, 0x0C, 0x4E, 0x73, 0xE8, 0x8B, 0xB1}};
constexpr GUID IID_FrameworkElement = {0xA391D09B, 0x4A99, 0x4B7C, {0x9D, 0x8D, 0x6F, 0xA5, 0xD0, 0x1F, 0x6F, 0xBF}};
constexpr GUID IID_UIElement = {0x676D0BE9, 0xB65C, 0x41C6, {0xBA, 0x40, 0x58, 0xCF, 0x87, 0xF2, 0x01, 0xC1}};
constexpr GUID IID_VisualTreeHelperStatics = {0xE75758C4, 0xD25D, 0x4B1D, {0x97, 0x1F, 0x59, 0x6F, 0x17, 0xF1, 0x2B, 0xAA}};
constexpr GUID IID_TextBlock = {0xAE2D9271, 0x3B4A, 0x45FC, {0x84, 0x68, 0xF7, 0x94, 0x95, 0x48, 0xF4, 0xD5}};
constexpr GUID IID_DependencyObject = {0x5C526665, 0xF60E, 0x4912, {0xAF, 0x59, 0x5F, 0xE0, 0x68, 0x0F, 0x08, 0x9D}};

HRESULT Factory(PCWSTR name, const GUID& id, void** out) {
    HSTRING_HEADER header;
    HSTRING text;
    const HRESULT hr = WindowsCreateStringReference(name, (UINT32)wcslen(name), &header, &text);
    return FAILED(hr) ? hr : RoGetActivationFactory(text, id, out);
}

class Tree {
    Ref helper_;

    template <class F>
    static bool Text(IUnknown* element, const GUID& id, size_t slot, F use) {
        Ref typed;
        HSTRING text = nullptr;
        if (FAILED(element->QueryInterface(id, typed.out())) || !typed || FAILED(Call(typed.p, slot, &text))) return false;
        UINT32 length = 0;
        const PCWSTR raw = WindowsGetStringRawBuffer(text, &length);
        const bool result = use(std::wstring_view(raw, length));
        WindowsDeleteString(text);
        return result;
    }

public:
    Tree() { Factory(L"Windows.UI.Xaml.Media.VisualTreeHelper", IID_VisualTreeHelperStatics, helper_.out()); }
    explicit operator bool() const { return (bool)helper_; }

    template <class F>
    bool Children(IUnknown* element, F each) {
        Ref object;
        INT32 count = 0;
        if (FAILED(element->QueryInterface(IID_DependencyObject, object.out())) || FAILED(Call(helper_.p, 11, (void*)object.p, &count))) return false;
        for (INT32 i = 0; i < count; i++) {
            Ref child;
            if (SUCCEEDED(Call(helper_.p, 10, (void*)object.p, i, child.out())) && child && each(child.p)) return true;
        }
        return false;
    }

    // The first element below this one with a name.
    bool Named(IUnknown* element, std::wstring_view name, IUnknown** found, int depth = 0) {
        if (Text(element, IID_FrameworkElement, 33, [&](std::wstring_view text) { return text == name; })) {
            (*found = element)->AddRef();
            return true;
        }
        return depth < 60 && Children(element, [&](IUnknown* child) { return Named(child, name, found, depth + 1); });
    }

    wchar_t Letter(IUnknown* key) {
        Ref label;
        wchar_t letter = 0;
        if (Named(key, L"TEMPLATE_PART_KeyLabel", &label.p))
            Text(label.p, IID_TextBlock, 26, [&](std::wstring_view text) { if (text.size() == 1) letter = text[0] | 32; return true; });
        return letter >= 'a' && letter <= 'z' ? letter : 0;
    }

    static bool Size(IUnknown* element, double& width, double& height) {
        Ref frame;
        return SUCCEEDED(element->QueryInterface(IID_FrameworkElement, frame.out())) && SUCCEEDED(Call(frame.p, 13, &width)) && SUCCEEDED(Call(frame.p, 14, &height)) &&
               width > 0 && height > 0;
    }

    static bool Place(IUnknown* element, IUnknown* inside, Key& key) {
        struct Point { float x, y; } middle;
        Ref visual, base, transform;
        double width, height;
        INT32 hidden = 1;
        if (!Size(element, width, height) || FAILED(element->QueryInterface(IID_UIElement, visual.out())) || FAILED(inside->QueryInterface(IID_UIElement, base.out())) ||
            FAILED(Call(visual.p, 21, &hidden)) || hidden || FAILED(Call(visual.p, 98, (void*)base.p, transform.out())) || !transform ||
            FAILED(Call(transform.p, 7, Point{(float)width / 2, (float)height / 2}, &middle)))
            return false;
        key = {middle.x, middle.y, (float)width, (float)height};
        return std::isfinite(middle.x) && std::isfinite(middle.y);
    }
};

bool Look() {
    Ref statics, window, content, keyboard, grid;
    if (FAILED(Factory(L"Windows.UI.Xaml.Window", IID_WindowStatics, statics.out())) || FAILED(Call(statics.p, 6, window.out())) || !window ||
        FAILED(Call(window.p, 8, content.out())) || !content)
        return false;
    Tree tree;
    double width, height;
    if (!tree || !tree.Named(content.p, L"TEMPLATE_PART_KeyboardGrid", &keyboard.p) || !tree.Named(keyboard.p, L"TEMPLATE_PART_KeyGrid", &grid.p) || !Tree::Size(grid.p, width, height))
        return false;
    int count = 0;
    for (Key& key : g_keys) key = {};
    tree.Children(grid.p, [&](IUnknown* child) {
        const wchar_t letter = tree.Letter(child);
        if (letter && !g_keys[letter - 'a'].width && Tree::Place(child, grid.p, g_keys[letter - 'a'])) count++;
        return false;
    });
    g_size[0] = (float)width, g_size[1] = (float)height;
    return count == 26;
}
}  // namespace

extern "C" __declspec(dllexport) LRESULT CALLBACK Entry(int code, WPARAM w, LPARAM l) {
    if (code >= 0 && (DWORD)g_wanted == GetCurrentThreadId() && InterlockedCompareExchange(&g_result, Reading, Waiting) == Waiting)
        InterlockedExchange(&g_result, Look() ? Found : NoKeys);
    return CallNextHookEx(nullptr, code, w, l);
}

// Fills keys with x, y, width and height of A to Z. False if the keyboard isn't there or doesn't show the letters.
extern "C" __declspec(dllexport) BOOL Scan(float* keys, float* size) {
    HMODULE self;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (PCWSTR)&Entry, &self)) return FALSE;
    // By thread, not by window: while the keyboard is open, its window is inside another one and isn't listed.
    const HANDLE list = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS | TH32CS_SNAPTHREAD, 0);
    if (list == INVALID_HANDLE_VALUE) return FALSE;
    DWORD pid = 0;
    PROCESSENTRY32W process{};
    process.dwSize = sizeof(process);
    for (BOOL more = Process32FirstW(list, &process); more && !pid; more = Process32NextW(list, &process))
        if (!_wcsicmp(process.szExeFile, L"TextInputHost.exe")) pid = process.th32ProcessID;
    bool found = false;
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = pid && Thread32First(list, &entry); more && !found; more = Thread32Next(list, &entry)) {
        const DWORD thread = entry.th32ThreadID;
        GUITHREADINFO info{};
        info.cbSize = sizeof(info);
        if (entry.th32OwnerProcessID != pid || !GetGUIThreadInfo(thread, &info)) continue;
        g_wanted = (LONG)thread;
        InterlockedExchange(&g_result, Waiting);
        const HHOOK hook = SetWindowsHookExW(WH_GETMESSAGE, Entry, self, thread);
        if (!hook) continue;
        PostThreadMessageW(thread, WM_NULL, 0, 0);
        for (int i = 0; i < 12 && g_result < Found; i++) Sleep(10);
        g_wanted = 0;
        // Not begun: it never will. Begun: wait for the end, as the DLL is in use.
        if (InterlockedCompareExchange(&g_result, NoKeys, Waiting) == Reading) for (int i = 0; i < 100 && g_result == Reading; i++) Sleep(10);
        UnhookWindowsHookEx(hook);
        PostThreadMessageW(thread, WM_NULL, 0, 0);  // the DLL goes with the next message
        found = g_result == Found;
    }
    CloseHandle(list);
    g_wanted = 0;
    if (!found) return FALSE;
    memcpy(keys, g_keys, sizeof(g_keys));
    memcpy(size, g_size, sizeof(g_size));
    return TRUE;
}
