// SPDX-License-Identifier: GPL-3.0-only
// First use: downloads the models and ONNX Runtime, and checks them.
#pragma once
#include "common.h"
#include "downloads.h"
#include <bcrypt.h>
#include <winhttp.h>
#include <algorithm>

// The window has a sentence for each (ui/Background.cs), in the same order.
enum Problem { None, NoSpace, NoInternet, WrongFile, CannotSave, Stopped, CannotUnpack, Unexpected };

// What it is doing, also in the window's order.
enum Step { Preparing, GettingFuto, GettingCleverKeys, GettingWords, GettingOnnxRuntime, Unpacking };

struct Setup {
    std::atomic<bool> cancel{false}, done{false};
    std::atomic<int> percent{0};
    std::atomic<Step> step{Preparing};
    std::atomic<Problem> problem{None};
};

static bool HaveModels() {
    return std::all_of(std::begin(MODEL_FILES), std::end(MODEL_FILES), [](const File& f) { return Exists(DataFolder() + f.path); });
}
static bool HaveRuntime() { return Exists(DataFolder() + L"onnxruntime\\onnxruntime.dll"); }
static bool Ready() { return HaveModels() && HaveRuntime(); }

static bool Sha256(const std::wstring& path, std::string& hex) {
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    BCRYPT_HASH_HANDLE hash = nullptr;
    bool ok = !BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash, nullptr, 0, nullptr, 0, 0);
    std::vector<BYTE> data(1 << 20);
    for (DWORD read = 1; ok && read;) ok = ReadFile(file, data.data(), (DWORD)data.size(), &read, nullptr) && !BCryptHashData(hash, data.data(), read, 0);
    BYTE digest[32];
    ok = ok && !BCryptFinishHash(hash, digest, sizeof(digest), 0);
    if (hash) BCryptDestroyHash(hash);
    CloseHandle(file);
    hex.clear();
    for (BYTE b : digest) {
        char two[3];
        snprintf(two, sizeof(two), "%02x", b);
        hex += two;
    }
    return ok;
}

// One attempt. Counts the bytes it adds in "received".
static bool Fetch(HINTERNET session, const File& file, const std::wstring& path, const std::atomic<bool>& cancel, std::atomic<LONGLONG>& received) {
    WCHAR host[256], object[2048];
    URL_COMPONENTSW url{};
    url.dwStructSize = sizeof(url);
    url.lpszHostName = host;
    url.dwHostNameLength = std::size(host);
    url.lpszUrlPath = object;
    url.dwUrlPathLength = std::size(object);
    if (!WinHttpCrackUrl(file.url, 0, 0, &url)) return false;
    const HINTERNET connection = WinHttpConnect(session, host, url.nPort, 0);
    const HINTERNET request = connection ? WinHttpOpenRequest(connection, L"GET", object, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr;
    DWORD status = 0, size = sizeof(status);
    bool ok = request && WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) && WinHttpReceiveResponse(request, nullptr) &&
              WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &size, nullptr) && status == 200;
    const HANDLE out = ok ? CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr) : INVALID_HANDLE_VALUE;
    ok = ok && out != INVALID_HANDLE_VALUE;
    LONGLONG total = 0;
    std::vector<BYTE> data(1 << 16);
    for (DWORD read = 1, written; ok && read;) {
        ok = !cancel && WinHttpReadData(request, data.data(), (DWORD)data.size(), &read) && WriteFile(out, data.data(), read, &written, nullptr) && written == read &&
             (total += read) <= file.size;
        received += read;
    }
    if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
    if (request) WinHttpCloseHandle(request);
    if (connection) WinHttpCloseHandle(connection);
    if (!ok || total != file.size) received -= total;
    return ok && total == file.size;
}

static void MakeFolders(const std::wstring& file) { SHCreateDirectoryExW(nullptr, file.substr(0, file.rfind(L'\\')).c_str(), nullptr); }

static bool Remove(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) return true;
    if (!(attributes & FILE_ATTRIBUTE_DIRECTORY) || attributes & FILE_ATTRIBUTE_REPARSE_POINT)
        return attributes & FILE_ATTRIBUTE_DIRECTORY ? RemoveDirectoryW(path.c_str()) : DeleteFileW(path.c_str());
    WIN32_FIND_DATAW found;
    const HANDLE search = FindFirstFileW((path + L"\\*").c_str(), &found);
    if (search != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(found.cFileName, L".") && wcscmp(found.cFileName, L"..")) Remove(path + L"\\" + found.cFileName);
        } while (FindNextFileW(search, &found));
        FindClose(search);
    }
    return RemoveDirectoryW(path.c_str());
}

static Step StepOf(const File& file) {
    const std::wstring path = file.path;
    if (path.starts_with(L"models\\cleverkeys")) return GettingCleverKeys;
    if (path.starts_with(L"models")) return GettingFuto;
    return path.starts_with(L"downloads") ? GettingOnnxRuntime : GettingWords;
}

static Problem SetupSteps(Setup& s) {
    const std::wstring data = DataFolder();
    SHCreateDirectoryExW(nullptr, data.substr(0, data.size() - 1).c_str(), nullptr);
    std::vector<const File*> files;
    LONGLONG total = 0;
    const bool runtime = !HaveRuntime();
    const auto add = [&](const File& f) {
        if (Exists(data + f.path)) return;  // files only get their final name after they were checked
        files.push_back(&f);
        total += f.size;
    };
    for (const File& f : MODEL_FILES) add(f);
    if (runtime)
        for (const File& f : RUNTIME_FILES) add(f);
    ULARGE_INTEGER space;
    if (GetDiskFreeSpaceExW(data.c_str(), &space, nullptr, nullptr) && space.QuadPart < (ULONGLONG)total + 100000000ull)
        return NoSpace;

    const HINTERNET session = WinHttpOpen(L"Touch-Keyboard-Gesture-Enhancement", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) return NoInternet;
    WinHttpSetTimeouts(session, 20000, 20000, 20000, 30000);
    std::atomic<LONGLONG> received{0};
    std::atomic<size_t> next{0};
    std::vector<std::atomic<bool>> have(files.size());
    std::atomic<Problem> problem{None};
    const auto work = [&] {
        for (size_t i; (i = next++) < files.size() && !problem && !s.cancel;) {
            const std::wstring path = data + files[i]->path, partial = path + L".partial";
            MakeFolders(path);
            bool ok = false;
            for (int attempt = 0; !ok && attempt < 4 && !s.cancel; attempt++) {
                for (int wait = 0; wait < attempt * 20 && !s.cancel; wait++) Sleep(100);
                ok = Fetch(session, *files[i], partial, s.cancel, received);
            }
            std::string hash;
            if (!ok) problem = NoInternet;
            else if (!Sha256(partial, hash) || hash != files[i]->sha256) problem = WrongFile;
            else if (!MoveFileExW(partial.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) problem = CannotSave;
            if (problem) DeleteFileW(partial.c_str());
            else have[i] = true;
        }
    };
    std::vector<std::thread> workers;
    for (int i = 0; i < 4; i++) workers.emplace_back(work);
    const int share = runtime ? 95 : 100;  // the rest is for unpacking
    std::atomic<bool> finished{false};
    std::thread progress([&] {
        while (!finished) {
            // Several files arrive at once. The first unfinished one stands for them all.
            size_t at = 0;
            while (at < files.size() && have[at]) at++;
            if (at < files.size()) s.step = StepOf(*files[at]);
            s.percent = total ? (int)(received * share / total) : share;
            Sleep(100);
        }
    });
    for (auto& worker : workers) worker.join();
    finished = true;
    progress.join();
    WinHttpCloseHandle(session);
    if (s.cancel) return Stopped;
    if (problem) return problem;
    Remove(data + L"models\\hungry_jellyfish");  // the context model of version 1.0.0
    if (!runtime) return None;

    s.percent = share;
    s.step = Unpacking;
    const std::wstring target = data + L"onnxruntime.partial", tar = L"\"" + System32(L"tar.exe") + L"\" -xf ..\\downloads\\", from = L" msvc_runtime-14.51.36231.data/data/Scripts/";
    Remove(target);
    CreateDirectoryW(target.c_str(), nullptr);
    for (const std::wstring& what : {std::wstring(L"onnxruntime.zip --strip-components=2 onnxruntime/capi/onnxruntime.dll"), std::wstring(L"onnxruntime.zip --strip-components=1 onnxruntime/LICENSE onnxruntime/ThirdPartyNotices.txt"),
                                     L"msvc_runtime.zip --strip-components=3" + from + L"msvcp140.dll" + from + L"msvcp140_1.dll" + from + L"vcruntime140.dll" + from + L"vcruntime140_1.dll"})
        if (RunHidden(tar + what, target, s.cancel)) return s.cancel ? Stopped : CannotUnpack;
    Remove(data + L"onnxruntime");
    bool moved = false;  // a virus scanner may still have files open
    for (int i = 0; i < 20 && !(moved = MoveFileExW(target.c_str(), (data + L"onnxruntime").c_str(), 0)); i++) Sleep(500);
    if (!moved) return CannotUnpack;
    Remove(data + L"downloads");
    s.percent = 100;
    return None;
}

static void RunSetup(Setup& s) {
    Problem problem = Unexpected;
    try {
        problem = SetupSteps(s);
    } catch (...) {
    }
    s.problem = problem;
    Log(std::string("setup: ") + (problem ? "problem " + std::to_string(problem) : "done"));
    s.done = true;
}
