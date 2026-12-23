// SPDX-License-Identifier: GPL-3.0-only
// Windows' candidate list, the connection to the helper, and the choice of words.
#pragma once
#include "shared.h"
#include <oleauto.h>
#include <unknwn.h>
#include <algorithm>
#include <atomic>
#include <string>
#include <vector>

static std::atomic<DWORD> g_timeout;
// Swipes in a row that the helper was too slow for. After a few it is left alone for a while, so typing never lags.
static std::atomic<int> g_slow;
static std::atomic<ULONGLONG> g_pauseUntil;
static std::atomic<bool> g_reportSlow;  // once per pause, so a helper that was restarted since isn't blamed
constexpr int SLOW_LIMIT = 3;
constexpr ULONGLONG SLOW_PAUSE = 10000;

// --- Windows' candidate list ------------------------------------------------
// The interfaces aren't public. Slots and layouts come from MTF.dll,
// FluencyDS::ProcessPredictionResults (writing) and
// MtfShapeAdapter::SortShapewritingCandidates (reading).

template <class R = HRESULT, class... A>
static R Call(void* object, size_t offset, A... args) {
    return (*(R(**)(void*, A...))(*(BYTE**)object + offset))(object, args...);
}

struct Ref {
    void* p = nullptr;
    Ref() = default;
    Ref(const Ref&) = delete;
    Ref& operator=(const Ref&) = delete;
    ~Ref() {
        if (p) ((IUnknown*)p)->Release();
    }
};

static constexpr GUID IID_Element = {0x5f445657, 0x746b, 0x468a, {0x9e, 0xbb, 0xae, 0x80, 0xa7, 0x2c, 0x4f, 0x7a}};
static constexpr GUID IID_Candidate = {0xc4445657, 0x6908, 0x45eb, {0xa6, 0xb9, 0x2f, 0x1e, 0xa4, 0xb2, 0xa0, 0x3a}};

struct CandidateProperty {
    DWORD mask;
    BYTE unused1[0x0C];
    const wchar_t* text;  // owned by the candidate
    BYTE unused2[8];
    DWORD penalty;
    DWORD kind;
    WORD source;
    LANGID language;
    DWORD unused3;
    DWORD* flags;  // caller's buffer
    DWORD flagsSize;
    BYTE unused4[0x0C];
};
static_assert(sizeof(CandidateProperty) == 0x48 && offsetof(CandidateProperty, penalty) == 0x20 &&
              offsetof(CandidateProperty, language) == 0x2A && offsetof(CandidateProperty, flags) == 0x30);

struct PrimitiveProperty {
    DWORD mask;
    DWORD unused1;
    BSTR text;  // both strings are owned by the primitive once attached
    BSTR reading;
    BYTE unused2[0x20];
};
static_assert(sizeof(PrimitiveProperty) == 0x38);

struct Word {
    std::wstring text;
    DWORD penalty;  // lower is better
    LANGID language;
    DWORD flags;
};

static DWORD ListSize(void* list) {
    DWORD size = 0;
    return SUCCEEDED(Call(list, 0x18, &size)) ? size : 0;
}

static bool ReadWord(void* list, DWORD index, Word& word) {
    Ref element, candidate;
    if (FAILED(Call(list, 0x20, index, &element.p)) || !element.p) return false;
    if (FAILED(((IUnknown*)element.p)->QueryInterface(IID_Candidate, &candidate.p))) return false;
    DWORD flags = 0;
    CandidateProperty property{};
    property.mask = 0x2F2;
    property.flags = &flags;
    property.flagsSize = sizeof(flags);
    if (FAILED(Call(candidate.p, 0x18, &property)) || !property.text) return false;
    word = {property.text, property.penalty, property.language, flags};
    return true;
}

static bool SetPenalty(void* list, DWORD index, DWORD penalty) {
    Ref element;
    return SUCCEEDED(Call(list, 0x20, index, &element.p)) && element.p && SUCCEEDED(Call(element.p, 0x20, penalty));
}

static bool InsertWord(void* list, DWORD index, const std::wstring& text, DWORD penalty, LANGID language, DWORD flags) {
    Ref candidate, primitive, element;
    if (FAILED(Call(list, 0x68, &candidate.p)) || !candidate.p) return false;
    CandidateProperty property{};
    property.mask = 0x2C0;
    property.kind = 4;
    property.language = language;
    property.flags = &flags;
    property.flagsSize = sizeof(flags);
    if (FAILED(Call(candidate.p, 0x20, &property))) return false;
    if (FAILED(Call(candidate.p, 0x30, &primitive.p)) || !primitive.p) return false;
    PrimitiveProperty strings{};
    strings.mask = 3;
    strings.text = SysAllocString(text.c_str());
    strings.reading = SysAllocString(text.c_str());
    if (!strings.text || !strings.reading || FAILED(Call(primitive.p, 0x30, &strings))) {
        SysFreeString(strings.text);
        SysFreeString(strings.reading);
        return false;
    }
    return SUCCEEDED(Call(candidate.p, 0x48, primitive.p)) &&
           SUCCEEDED(((IUnknown*)candidate.p)->QueryInterface(IID_Element, &element.p)) &&
           SUCCEEDED(Call(element.p, 0x20, penalty)) && SUCCEEDED(Call(list, 0x40, index, element.p));
}

// --- helper connection ------------------------------------------------------

static std::string Utf8(const std::wstring& s) {
    std::string r(WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), r.data(), (int)r.size(), nullptr, nullptr);
    return r;
}

static std::wstring Utf16(const char* s, size_t size) {
    std::wstring r(MultiByteToWideChar(CP_UTF8, 0, s, (int)size, nullptr, 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, (int)size, r.data(), (int)r.size());
    return r;
}

// One overlapped transfer that never outlives this call.
static bool Transfer(HANDLE pipe, HANDLE event, bool write, void* data, DWORD size, ULONGLONG deadline, DWORD& done) {
    OVERLAPPED overlapped{};
    overlapped.hEvent = event;
    const BOOL ok = write ? WriteFile(pipe, data, size, nullptr, &overlapped) : ReadFile(pipe, data, size, nullptr, &overlapped);
    if (!ok && GetLastError() != ERROR_IO_PENDING) return false;
    const ULONGLONG now = GetTickCount64();
    if (WaitForSingleObject(event, deadline > now ? (DWORD)(deadline - now) : 0) != WAIT_OBJECT_0) CancelIoEx(pipe, &overlapped);
    return GetOverlappedResult(pipe, &overlapped, &done, TRUE);
}

static bool AskHelper(std::string request, std::string& reply) {
    const ULONGLONG deadline = GetTickCount64() + g_timeout;
    constexpr PCWSTR name = PIPE_NAME;
    HANDLE pipe;
    // Busy means the helper is still closing the previous swipe's connection. If it isn't running, this fails at once.
    while ((pipe = CreateFile(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                              FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr)) == INVALID_HANDLE_VALUE &&
           GetLastError() == ERROR_PIPE_BUSY) {
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline || !WaitNamedPipe(name, (DWORD)(deadline - now))) break;
    }
    if (pipe == INVALID_HANDLE_VALUE) return false;
    bool ok = false;
    DWORD mode = PIPE_READMODE_MESSAGE, done = 0;
    if (const HANDLE event = CreateEvent(nullptr, TRUE, FALSE, nullptr)) {
        reply.resize(4096);
        ok = SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr) &&
             Transfer(pipe, event, true, request.data(), (DWORD)request.size(), deadline, done) && done == request.size() &&
             Transfer(pipe, event, false, reply.data(), (DWORD)reply.size(), deadline, done) && done;
        reply.resize(ok ? done : 0);
        CloseHandle(event);
    }
    CloseHandle(pipe);
    return ok;
}

// --- swipe decision ---------------------------------------------------------

static bool SameWord(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), (int)a.size(), b.c_str(), (int)b.size(), TRUE) == CSTR_EQUAL;
}

// True when the helper answered and its words are in the list.
static bool ImproveList(const char* engines, void* list, const POINT* points, const UINT* times, size_t count, const wchar_t** context,
                        const UINT* contextLengths, UINT contextCount) {
    const DWORD size = ListSize(list);
    std::vector<Word> native(size);
    for (DWORD i = 0; i < size; i++)
        if (!ReadWord(list, i, native[i])) return false;
    // The list is also the only place that names the language, so without a word there is nothing safe to add.
    if (native.empty() || PRIMARYLANGID(native[0].language) != LANG_ENGLISH) return false;

    std::string request = std::string("engines=") + engines + "\n";
    for (size_t i = 0; i < count; i++)
        request += std::to_string(points[i].x) + ',' + std::to_string(points[i].y) + ',' + std::to_string(times[i] - times[0]) + ' ';
    request += '\n';
    for (UINT i = contextCount; i-- > 0;)  // Windows lists the nearest word first
        if (context[i]) request += Utf8({context[i], wcsnlen(context[i], contextLengths[i])}) + '\t';
    for (const Word& word : native) request += '\n' + Utf8(word.text) + '\t' + std::to_string(word.penalty);

    std::string reply;
    const ULONGLONG start = GetTickCount64();
    if (request.size() > 60000 || start < g_pauseUntil) return false;
    if (!AskHelper(std::move(request), reply)) {
        const ULONGLONG now = GetTickCount64();
        if (now - start + 20 >= g_timeout && ++g_slow >= SLOW_LIMIT) {
            g_pauseUntil = now + SLOW_PAUSE;
            g_reportSlow = true;
        }
        return false;
    }
    g_slow = 0;
    std::vector<std::wstring> words;
    for (size_t at = 0; at < reply.size() && words.size() < 8;) {
        const size_t end = std::min(reply.find('\n', at), reply.size());
        std::wstring word = Utf16(reply.data() + at, end - at);
        const bool plain = std::all_of(word.begin(), word.end(), [](wchar_t c) { return IsCharAlpha(c) || c == L'\'' || c == L'-'; });
        if (!word.empty() && word.size() < 48 && plain &&
            std::none_of(words.begin(), words.end(), [&](auto& w) { return SameWord(w, word); }))
            words.push_back(std::move(word));
        at = end + 1;
    }
    if (words.empty()) return false;

    // Windows sorts by penalty, then alphabetically, so every new word needs its own penalty below SwiftKey's.
    constexpr DWORD step = 4;
    const DWORD room = (DWORD)words.size() * step;
    DWORD best = native[0].penalty;
    for (const Word& word : native) best = std::min(best, word.penalty);
    const DWORD first = best > room ? best - room : 1;
    for (DWORD i = size; i-- > 0;) {
        if (std::any_of(words.begin(), words.end(), [&](auto& w) { return SameWord(w, native[i].text); })) Call(list, 0x38, i);
        else if (first + room > best) SetPenalty(list, i, native[i].penalty + (first + room - best));
    }
    // Bits 16 and 18 describe SwiftKey's own prediction, not the word.
    DWORD added = 0;
    for (const auto& word : words) {
        if (!InsertWord(list, added, word, first + added * step, native[0].language, native[0].flags & ~0x50000)) break;
        added++;
    }
    return added != 0;
}

