// SPDX-License-Identifier: GPL-3.0-only
// How far a finger has to move before the touch keyboard takes it for a swipe. Windows uses one distance for all layouts,
// nearly two keys on Compact, so short words such as "as" can't be swiped. The app has Windows load this DLL into the
// keyboard's interface process, where it changes one instruction: the one that reads that distance then reads ours. When
// the app ends, however it ends, the instruction is put back and the DLL leaves.
#include <windows.h>
#include <tlhelp32.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <iterator>
#include <vector>

#ifdef SWIPE_TEST  // a stand-in, never the real keyboard
constexpr PCWSTR HOST = L"swipe-start-host.exe";
constexpr PCWSTR CHANGED = L"Local\\swipe-app-test-start-distance";
#else
constexpr PCWSTR HOST = L"TextInputHost.exe";
constexpr PCWSTR CHANGED = L"Local\\touch-keyboard-swipe-app-start-distance";
#endif

enum Result : LONG { None, Applied, NotRecognised };  // also in src/start-distance.h
#define SHARED __attribute__((section(".shared"), used))
SHARED volatile LONG g_owner = 0;     // the app's process
SHARED volatile LONG g_host = 0;      // the keyboard process this is at work in
SHARED volatile LONG g_result = 0;
SHARED volatile float g_distance = 0;  // in the keyboard's units; 0: Windows' own
asm(".section .drectve,\"yn\"\n.ascii \" -section:.shared,rws\"\n.text\n");

namespace {
// DefaultPointerHandler::IsTraveledEnoughToStartShapewriting, from the first comparison to the end; -1 is any byte. The
// whole of it has to match, once: on a Windows build where it doesn't, nothing is changed.
constexpr short ANY = -1;
constexpr short CODE[] = {
    0xF3, 0x0F, 0x10, 0x43, ANY,                       // movss  xmm0, [rbx + start.x]
    0xF3, 0x0F, 0x5C, 0x07,                            // subss  xmm0, [rdi]
    0x66, 0x0F, 0x6F, 0x25, ANY, ANY, ANY, ANY,        // movdqa xmm4, [without the sign]
    0xF3, 0x0F, 0x10, 0x9B, ANY, ANY, ANY, ANY,        // movss  xmm3, [rbx + distance]
    0x0F, 0x54, 0xC4, 0x0F, 0x2F, 0xC3, 0x76, ANY, 0xB0, 0x01, 0xEB, ANY,
    0xF3, 0x0F, 0x10, 0x4B, ANY,                       // movss  xmm1, [rbx + start.y]
    0xF3, 0x0F, 0x10, 0x83, ANY, ANY, ANY, ANY,
    0x0F, 0x2F, 0xC1, 0xF3, 0x0F, 0x10, 0x57, 0x04, 0x76, ANY, 0xF3, 0x0F, 0x5C, 0xD1, 0x0F, 0x2F, 0xD3, 0xEB, ANY,
    0xF3, 0x0F, 0x5C, 0xCA, 0x0F, 0x54, 0xCC, 0x0F, 0x2F, 0xCB, 0x0F, 0x97, 0xC0,
};
constexpr size_t READS_DISTANCE = 17, LENGTH = 8;

HMODULE g_self;
std::atomic<bool> g_started;

BYTE* Find(HMODULE module) {
    const auto image = (BYTE*)module;
    const auto header = (const IMAGE_NT_HEADERS*)(image + ((const IMAGE_DOS_HEADER*)image)->e_lfanew);
    const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(header);
    BYTE* found = nullptr;
    for (int s = 0; s < header->FileHeader.NumberOfSections; s++, section++) {
        if (memcmp(section->Name, ".text", 6)) continue;
        BYTE* const begin = image + section->VirtualAddress;
        BYTE* const end = begin + section->Misc.VirtualSize;
        for (BYTE* at = begin; at + std::size(CODE) <= end && (at = (BYTE*)memchr(at, CODE[0], end - at - std::size(CODE) + 1)); at++) {
            size_t i = 1;
            while (i < std::size(CODE) && (CODE[i] == ANY || CODE[i] == at[i])) i++;
            if (i < std::size(CODE)) continue;
            if (found) return nullptr;
            found = at;
        }
    }
    return found ? found + READS_DISTANCE : nullptr;
}

// Memory that the instruction can reach.
float* Near(const BYTE* code) {
    constexpr LONGLONG REACH = 0x7FF00000, STEP = 0x10000;
    for (int direction : {-1, 1})
        for (LONGLONG away = STEP; away < REACH;) {
            const auto address = (BYTE*)(((ULONGLONG)code + direction * away) & ~(ULONGLONG)(STEP - 1));
            MEMORY_BASIC_INFORMATION memory;
            if (!VirtualQuery(address, &memory, sizeof(memory))) break;
            if (memory.State == MEM_FREE)
                if (void* page = VirtualAlloc(address, sizeof(float), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)) return (float*)page;
            // On to the next region.
            const LONGLONG edge = direction > 0 ? (LONGLONG)((BYTE*)memory.BaseAddress + memory.RegionSize - code) : (LONGLONG)(code - (BYTE*)memory.BaseAddress) + 1;
            away = std::max(away + STEP, memory.State == MEM_FREE ? 0 : edge);
        }
    return nullptr;
}

// With every other thread standing still, so none meets half an instruction.
bool Write(BYTE* code, const BYTE* expected, const BYTE* bytes) {
    std::vector<HANDLE> threads;
    const HANDLE list = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (list == INVALID_HANDLE_VALUE) return false;
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Thread32First(list, &entry); more; more = Thread32Next(list, &entry))
        if (entry.th32OwnerProcessID == GetCurrentProcessId() && entry.th32ThreadID != GetCurrentThreadId())
            if (const HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, entry.th32ThreadID)) threads.push_back(thread);
    CloseHandle(list);
    DWORD protection;
    bool ok = VirtualProtect(code, LENGTH, PAGE_EXECUTE_READWRITE, &protection);
    if (ok) {
        // Nothing in here may wait for another thread: no memory is allocated.
        for (HANDLE& thread : threads) {
            CONTEXT context;
            context.ContextFlags = CONTEXT_CONTROL;
            if (SuspendThread(thread) == (DWORD)-1) CloseHandle(thread), thread = nullptr;
            else GetThreadContext(thread, &context);  // returns once it really stands still
        }
        ok = !memcmp(code, expected, LENGTH);
        if (ok) memcpy(code, bytes, LENGTH);
        for (HANDLE thread : threads) if (thread) ResumeThread(thread);
        VirtualProtect(code, LENGTH, protection, &protection);
        FlushInstructionCache(GetCurrentProcess(), code, LENGTH);
    }
    for (HANDLE thread : threads) if (thread) CloseHandle(thread);
    return ok;
}

DWORD WINAPI Worker(void*) {
    const HANDLE owner = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)g_owner), changed = OpenEventW(SYNCHRONIZE, FALSE, CHANGED);
    HMODULE keyboard = nullptr;  // held, so the code stays where it is
    BYTE* code = nullptr;
    float* distance = nullptr;
    BYTE original[LENGTH], ours[LENGTH];
    if (owner && changed) {
        if (GetModuleHandleExW(0, L"TextInput.dll", &keyboard)) code = Find(keyboard);
        if (code) distance = Near(code);
        if (distance) {
            memcpy(original, code, LENGTH);
            memcpy(ours, code, 4);
            ours[3] = (BYTE)((code[3] & 0x38) | 5);  // the same register, from an address relative to the next instruction
            const LONG offset = (LONG)((BYTE*)distance - (code + LENGTH));
            memcpy(ours + 4, &offset, 4);
        }
        g_result = distance ? None : NotRecognised;
        InterlockedExchange(&g_host, (LONG)GetCurrentProcessId());
        bool applied = false;
        const HANDLE wait[] = {owner, changed};
        do {
            const float wanted = g_distance;
            if (!distance) continue;
            if (wanted > 0) *distance = wanted;
            if ((wanted > 0) != applied && Write(code, applied ? ours : original, applied ? original : ours)) applied = !applied;
            g_result = applied ? Applied : wanted > 0 ? NotRecognised : None;
        } while (g_owner && WaitForMultipleObjects(2, wait, FALSE, INFINITE) == WAIT_OBJECT_0 + 1 && g_owner);
        if (applied && !Write(code, ours, original)) distance = nullptr;  // something else changed it since: leave the value there
        if (distance) VirtualFree(distance, 0, MEM_RELEASE);
        g_result = None;
    }
    if (keyboard) FreeLibrary(keyboard);
    if (changed) CloseHandle(changed);
    if (owner) CloseHandle(owner);
    g_started = false;
    InterlockedExchange(&g_host, 0);
    FreeLibraryAndExitThread(g_self, 0);
}
}  // namespace

extern "C" __declspec(dllexport) LRESULT CALLBACK Entry(int code, WPARAM w, LPARAM l) {
    if (g_owner && (DWORD)g_owner != GetCurrentProcessId() && !g_host && !g_started.exchange(true)) {
        HANDLE thread = nullptr;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (PCWSTR)&Entry, &g_self)) {
            thread = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
            if (thread) CloseHandle(thread);
            else FreeLibrary(g_self);
        }
        if (!thread) g_started = false;
    }
    return CallNextHookEx(nullptr, code, w, l);
}

// The app calls the rest, all from one thread.

// Sets the distance and returns the result so far. Finds the keyboard process when needed; does nothing while there is none.
extern "C" __declspec(dllexport) LONG Apply(float distance) {
    static const HANDLE changed = CreateEventW(nullptr, FALSE, FALSE, CHANGED);
    static HANDLE process;
    if (process && WaitForSingleObject(process, 0) != WAIT_TIMEOUT) {  // the keyboard process ended
        CloseHandle(process);
        process = nullptr;
        g_host = 0;
    }
    if (g_distance != distance) {
        g_distance = distance;
        SetEvent(changed);
    }
    if (g_host && process) return g_result;

    for (int i = 0; i < 20 && g_host; i++) Sleep(100);  // one from an earlier run of the app is still leaving
    g_host = 0;
    g_result = None;
    g_owner = (LONG)GetCurrentProcessId();
    HMODULE self;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (PCWSTR)&Entry, &self)) return None;
    const HANDLE list = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS | TH32CS_SNAPTHREAD, 0);
    if (list == INVALID_HANDLE_VALUE) return None;
    DWORD pid = 0, ourSession = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &ourSession);
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Process32FirstW(list, &entry); more && !pid; more = Process32NextW(list, &entry)) {
        DWORD session;
        if (!_wcsicmp(entry.szExeFile, HOST) && ProcessIdToSessionId(entry.th32ProcessID, &session) && session == ourSession) pid = entry.th32ProcessID;
    }
    THREADENTRY32 one{};
    one.dwSize = sizeof(one);
    for (BOOL more = pid && Thread32First(list, &one); more && !g_host; more = Thread32Next(list, &one)) {
        GUITHREADINFO info{};
        info.cbSize = sizeof(info);
        if (one.th32OwnerProcessID != pid || !GetGUIThreadInfo(one.th32ThreadID, &info)) continue;
        const HHOOK hook = SetWindowsHookExW(WH_GETMESSAGE, Entry, self, one.th32ThreadID);
        if (!hook) continue;
        PostThreadMessageW(one.th32ThreadID, WM_NULL, 0, 0);
        for (int i = 0; i < 20 && !g_host; i++) Sleep(10);
        UnhookWindowsHookEx(hook);
        PostThreadMessageW(one.th32ThreadID, WM_NULL, 0, 0);
    }
    CloseHandle(list);
    if (g_host) process = OpenProcess(SYNCHRONIZE, FALSE, pid);
    for (int i = 0; i < 30 && g_host && g_result == None && distance > 0; i++) Sleep(10);
    return g_result;
}

// Puts Windows' own distance back and lets the keyboard process unload this.
extern "C" __declspec(dllexport) void Leave() {
    g_distance = 0;
    g_owner = 0;
    if (const HANDLE changed = OpenEventW(EVENT_MODIFY_STATE, FALSE, CHANGED)) {
        SetEvent(changed);
        CloseHandle(changed);
    }
    for (int i = 0; i < 100 && g_host; i++) Sleep(10);
}
