// SPDX-License-Identifier: GPL-3.0-only
// Loaded by Windows into the keyboard process (ctfmon.exe) at the app's request. Replaces one entry,
// GetCandidates, in the COM interface of the swipe engine, and puts it back when the app ends.
#include "words.h"
#include <psapi.h>

static constexpr GUID CLSID_FluencySource = {0x285E403A, 0x14CE, 0x41C9, {0x8E, 0x55, 0x92, 0x92, 0x1C, 0xA0, 0xDF, 0xB3}};
static constexpr GUID IID_SuggestionDataSource = {0xb9445657, 0x3559, 0x4c2b, {0xb6, 0x05, 0x67, 0x77, 0xf7, 0xae, 0x03, 0x99}};
static constexpr GUID IID_Primitive = {0x92445657, 0x1419, 0x4aaa, {0xa9, 0x2f, 0x48, 0x6a, 0xb2, 0x94, 0x70, 0xc0}};
static constexpr GUID KEY_TouchPoints = {0x44bce269, 0x118b, 0x46df, {0x88, 0x87, 0x75, 0xb2, 0xfe, 0xd6, 0xb0, 0x30}};

struct QueryProperty {
    DWORD mask;
    DWORD flags;
    BYTE unused1[8];
    void* context;
    BYTE unused2[0x28];
    void* bag;
    BYTE unused3[0x18];
};
static_assert(sizeof(QueryProperty) == 0x60 && offsetof(QueryProperty, context) == 0x10 && offsetof(QueryProperty, bag) == 0x40);

using GetCandidates_t = HRESULT (*)(void*, void*, void**);
static GetCandidates_t g_original;
static void** g_slot;
static Status* g_status;
static HMODULE g_self;
static std::atomic<bool> g_started;
static std::atomic<int> g_active;

// Reads the swipe the way FluencyDS::GetCandidates does.
static bool Improve(void* query, void* list, bool& swiped) {
    QueryProperty property{};
    property.mask = 0x200D;
    if (FAILED(Call(query, 0x18, &property))) return false;
    Ref context, bag;
    context.p = property.context;
    bag.p = property.bag;
    constexpr DWORD swipe = 0x10000;
    if (property.flags != swipe || !bag.p) return false;
    swiped = true;

    // All points, then all times.
    constexpr DWORD each = sizeof(POINT) + sizeof(UINT);
    DWORD size = 0;
    if (FAILED(Call(bag.p, 0x20, &KEY_TouchPoints, &size)) || size < 2 * each || size > 4096 * each || size % each) return false;
    std::vector<BYTE> data(size);
    if (FAILED(Call(bag.p, 0x28, &KEY_TouchPoints, data.data(), size))) return false;
    const size_t count = size / each;

    std::vector<std::wstring> previous;
    DWORD available = 0;
    if (context.p && FAILED(Call(context.p, 0x18, &available))) available = 0;
    for (DWORD i = 0; i < std::min(available, 8ul); i++) {
        Ref element, primitive;
        PrimitiveProperty strings{};
        strings.mask = 2;
        if (FAILED(Call(context.p, 0x20, i, &element.p)) || !element.p ||
            FAILED(((IUnknown*)element.p)->QueryInterface(IID_Primitive, &primitive.p)) || FAILED(Call(primitive.p, 0x28, &strings)))
            break;
        previous.emplace_back(strings.reading ? strings.reading : L"", SysStringLen(strings.reading));
    }
    std::vector<const wchar_t*> words;
    std::vector<UINT> lengths;
    for (const auto& word : previous) {
        words.push_back(word.c_str());
        lengths.push_back((UINT)word.size());
    }
    const LONG engine = g_status->engine;
    if (engine < 0 || engine >= (LONG)std::size(ENGINES)) return false;
    return ImproveList(ENGINES[engine].engines, list, (const POINT*)data.data(), (const UINT*)(data.data() + count * sizeof(POINT)), count,
                    words.data(), lengths.data(), (UINT)words.size());
}

static HRESULT GetCandidatesHook(void* self, void* query, void** list) {
    g_active++;
    const HRESULT hr = g_original(self, query, list);
    if (SUCCEEDED(hr) && query && list && *list) {
        bool swiped = false;
        bool improved = false;
        try {
            improved = Improve(query, *list, swiped);
        } catch (...) {  // out of memory, for example: keep SwiftKey's words
        }
        if (g_reportSlow.exchange(false)) g_status->stuck = 1;
        if (swiped) InterlockedIncrement(&g_status->swipes);
        if (swiped && !improved) InterlockedIncrement(&g_status->kept);
    }
    g_active--;
    return hr;
}

static bool ReplaceSlot(void* expected, void* value) {
    DWORD protection;
    if (!VirtualProtect(g_slot, sizeof(void*), PAGE_READWRITE, &protection)) return false;
    const bool ok = InterlockedCompareExchangePointer(g_slot, value, expected) == expected;
    VirtualProtect(g_slot, sizeof(void*), protection, &protection);
    return ok;
}

static bool WindhawkModLoaded() {
    HMODULE modules[1024];
    DWORD bytes = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &bytes)) return false;
    for (DWORD i = 0; i < std::min<DWORD>(bytes / sizeof(HMODULE), 1024); i++) {
        WCHAR name[MAX_PATH] = L"";
        if (K32GetModuleBaseNameW(GetCurrentProcess(), modules[i], name, MAX_PATH) && wcsstr(name, L"touch-keyboard-futo-swipe")) return true;
    }
    return false;
}

// Windows updates may rebuild the engine. This accepts a new build only if GetCandidates still asks for the same
// query fields and still reads the touch points by the same key.
static bool LooksFamiliar(const BYTE* code, const BYTE* image) {
    const auto header = (const IMAGE_NT_HEADERS*)(image + ((const IMAGE_DOS_HEADER*)image)->e_lfanew);
    const BYTE* end = image + header->OptionalHeader.SizeOfImage;
    const BYTE* text = image + header->OptionalHeader.BaseOfCode + header->OptionalHeader.SizeOfCode;
    constexpr int LENGTH = 0x800;
    if (code + LENGTH > text) return false;
    bool fields = false, points = false;
    for (int i = 0; i < LENGTH - 4 && !(fields && points); i++) {
        LONG value;
        memcpy(&value, code + i, 4);
        const BYTE* target = code + i + 4 + value;  // if this is the operand of a "lea"
        if (value == 0x200D) fields = true;
        else if (target > text && target + sizeof(GUID) <= end && value > 0) {
            MEMORY_BASIC_INFORMATION memory{};
            points |= VirtualQuery(target, &memory, sizeof(memory)) && memory.State == MEM_COMMIT && !(memory.Protect & (PAGE_NOACCESS | PAGE_GUARD)) &&
                      target + sizeof(GUID) <= (BYTE*)memory.BaseAddress + memory.RegionSize && !memcmp(target, &KEY_TouchPoints, sizeof(GUID));
        }
    }
    return fields && points;
}

static bool Connect() {
    HMODULE image;  // pinned: the entry must outlive the hook
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN, L"FluencyDS.dll", &image)) return false;
    Ref source;
    if (FAILED(CoCreateInstance(CLSID_FluencySource, nullptr, CLSCTX_INPROC_SERVER, IID_SuggestionDataSource, &source.p))) return false;
    g_slot = *(void***)source.p + 0x50 / sizeof(void*);
    MEMORY_BASIC_INFORMATION table{}, code{};
    VirtualQuery(g_slot, &table, sizeof(table));
    VirtualQuery(*g_slot, &code, sizeof(code));
    // Both still belong to the engine: nothing else has replaced the entry.
#ifdef SWIPE_TEST_REPLAY  // the test host replays recorded SwiftKey answers from its own function
    code.AllocationBase = image;
#endif
    if (table.AllocationBase != image || code.AllocationBase != image || !(code.Protect & (PAGE_EXECUTE_READ | PAGE_EXECUTE_WRITECOPY))) return false;
#ifndef SWIPE_TEST_REPLAY
    if (!LooksFamiliar((const BYTE*)*g_slot, (const BYTE*)image)) return false;
#endif
    g_original = (GetCandidates_t)*g_slot;
    return ReplaceSlot((void*)g_original, (void*)GetCandidatesHook);
}

static DWORD WINAPI Worker(void*) {
    const HANDLE alive = OpenMutexW(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE, ALIVE_NAME);
    const HANDLE mapping = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, STATUS_NAME);
    g_status = mapping ? (Status*)MapViewOfFile(mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(Status)) : nullptr;
    bool connected = false, unload = true;
    if (alive && g_status) {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        g_timeout = (DWORD)std::clamp((LONG)g_status->timeout, 20L, 1000L);
        g_status->pid = (LONG)GetCurrentProcessId();
        DWORD wait = WAIT_TIMEOUT;
        while (wait == WAIT_TIMEOUT) {
            if (!connected && g_status->state != NotRecognised) {
                if (WindhawkModLoaded()) g_status->state = WaitingForMod;
                else if (!GetModuleHandleW(L"FluencyDS.dll")) g_status->state = WaitingForEngine;  // loads with the keyboard
                else g_status->state = (connected = Connect()) ? Connected : NotRecognised;
            }
            wait = WaitForSingleObject(alive, connected ? INFINITE : 500);
        }
        if (connected) {
            // If something else replaced the entry after us, it may still call us, so stay loaded.
            unload = ReplaceSlot((void*)GetCandidatesHook, (void*)g_original);
            Sleep(50);
            while (g_active) Sleep(5);
            Sleep(50);
        }
        CoUninitialize();
        g_status->state = Starting;
        g_status->pid = 0;
        if (unload) UnmapViewOfFile(g_status);
        if (unload) g_started = false;
        if (wait != WAIT_FAILED) ReleaseMutex(alive);
    } else {
        g_started = false;
    }
    if (mapping) CloseHandle(mapping);
    if (alive) CloseHandle(alive);
    if (!unload) return 0;
    FreeLibraryAndExitThread(g_self, 0);
}

extern "C" __declspec(dllexport) LRESULT CALLBACK Entry(int code, WPARAM w, LPARAM l) {
    if (!g_started.exchange(true)) {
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
