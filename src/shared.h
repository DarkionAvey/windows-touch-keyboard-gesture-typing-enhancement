// SPDX-License-Identifier: GPL-3.0-only
// What the app and the connector DLL both need to know.
#pragma once
#include <windows.h>

#ifdef SWIPE_TEST  // separate names, so tests never touch the real keyboard
#define SWIPE_NAME L"swipe-app-test"
#define PIPE_NAME LR"(\\.\pipe\swipe-test)"
#else
#define SWIPE_NAME L"touch-keyboard-swipe-app"
#define PIPE_NAME LR"(\\.\pipe\touch-keyboard-futo-swipe)"
#endif
// The app's window owns this mutex. However the app ends, Windows releases it and the connector lets go.
constexpr PCWSTR ALIVE_NAME = L"Local\\" SWIPE_NAME L"-alive";
constexpr PCWSTR STATUS_NAME = L"Local\\" SWIPE_NAME L"-status";

enum State : LONG { Starting, WaitingForMod, WaitingForEngine, Connected, NotRecognised, UnsupportedWindows, KeyboardRestarting, LoadFailed };

struct Status {
    volatile LONG state, pid;            // pid: the keyboard process the connector is in
    volatile LONG host, beat;            // the elevated process that placed it there, and its count of seconds
    volatile LONG engine, timeout;
    volatile LONG stuck;                 // the helper stopped answering in time
    volatile LONG error;                 // Windows error code from loading the connector
    volatile LONG swipes, kept;          // kept: SwiftKey's words were left alone; counts only, never words
};

struct Engine { PCWSTR setting; const char* engines; };
constexpr Engine ENGINES[] = {
    {L"futo", "futo"}, {L"clever", "cleverkeys"}, {L"blend", "futo,swiftkey"}, {L"clever-swiftkey", "cleverkeys,swiftkey"},
    {L"futo-clever", "futo,cleverkeys"}, {L"all", "futo,cleverkeys,swiftkey"},
};
