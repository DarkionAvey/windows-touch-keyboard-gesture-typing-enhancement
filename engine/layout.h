// SPDX-License-Identifier: GPL-3.0-only
// Which layout the touch keyboard shows, and where the keys of that layout are (the calibration made in ui/Calibration.cs).
#pragma once
#include <windows.h>
#include <roapi.h>
#include <winstring.h>
#include <algorithm>
#include <cstdio>
#include <iterator>
#include <optional>
#include <string>

class Layout {
    // Calls a Windows Runtime method by its place in the interface.
    template <class... A>
    static HRESULT call(IUnknown* object, size_t slot, A... arguments) {
        return (*(HRESULT(STDMETHODCALLTYPE***)(void*, A...))object)[slot](object, arguments...);
    }

    struct Text {
        HSTRING_HEADER header;
        HSTRING value = nullptr;
        explicit Text(PCWSTR text) { WindowsCreateStringReference(text, (UINT32)wcslen(text), &header, &value); }
    };

    static std::string setting(IUnknown* settings, PCWSTR name) {
        static constexpr GUID PROPERTY_VALUE = {0x4bd682dd, 0x7554, 0x40e9, {0x9a, 0x9b, 0x82, 0x65, 0x4e, 0xde, 0x7e, 0x62}};
        IUnknown *found = nullptr, *value = nullptr;
        HSTRING text = nullptr;
        std::string result;
        if (settings && SUCCEEDED(call(settings, 6, Text(name).value, &found)) && found && SUCCEEDED(found->QueryInterface(PROPERTY_VALUE, (void**)&value)) &&
            SUCCEEDED(call(value, 19, &text)))
            for (PCWSTR c = WindowsGetStringRawBuffer(text, nullptr); *c; c++) if (iswalnum(*c) && *c < 128) result += (char)*c;
        WindowsDeleteString(text);
        if (value) value->Release();
        if (found) found->Release();
        return result.empty() ? "default" : result;
    }

    // The touch keyboard's own settings, an IMap<String, Object>. Opened anew each time (half a millisecond), so a change
    // is never missed.
    static IUnknown* open() {
        static constexpr GUID MANAGER = {0x1e1862e3, 0x698e, 0x49a1, {0x97, 0x52, 0xde, 0xe9, 0x49, 0x25, 0xb9, 0xb3}};
        static constexpr GUID MAP = {0x1b0d3570, 0x0877, 0x5ec2, {0x8a, 0x2c, 0x3b, 0x95, 0x39, 0x50, 0x6a, 0xca}};
        IUnknown *settings = nullptr, *manager = nullptr, *data = nullptr, *local = nullptr, *values = nullptr;
        if (SUCCEEDED(RoGetActivationFactory(Text(L"Windows.Management.Core.ApplicationDataManager").value, MANAGER, (void**)&manager)) &&
            SUCCEEDED(call(manager, 6, Text(L"MicrosoftWindows.Client.CBS_cw5n1h2txyewy").value, &data)) && data && SUCCEEDED(call(data, 10, &local)) && local &&
            SUCCEEDED(call(local, 8, &values)) && values)
            values->QueryInterface(MAP, (void**)&settings);
        for (IUnknown* object : {values, local, data, manager}) if (object) object->Release();
        return settings;
    }

public:
    Layout() { RoInitialize(RO_INIT_MULTITHREADED); }

    // Such as "wide-docked-1". What the last part means isn't documented; it only has to tell layouts apart.
    std::string name() const {
        DWORD edge = 0, size = sizeof(edge);
        RegGetValueA(HKEY_CURRENT_USER, R"(Software\Microsoft\TabletTip\1.7)", "EdgeTargetDockedState", RRF_RT_REG_DWORD, nullptr, &edge, &size);
        IUnknown* settings = open();
        const std::string mode = setting(settings, L"KeyboardMode");  // "narrow" is Compact
        const std::string position = setting(settings, mode == "narrow" ? L"NarrowKeyboardLayoutPosition" : L"KeyboardLayoutPosition");
        if (settings) settings->Release();
        return mode + "-" + position + "-" + std::to_string(edge);
    }
};

// Where a layout's keys are compared with the default one: scale, and how far each row is moved.
struct Calibration {
    double scale_x = 1, row[3] = {}, scale_y = 1, y = 0;

    static std::optional<Calibration> of(const std::string& layout) {
        wchar_t file[MAX_PATH], text[128];
        GetFullPathNameW(L"settings.ini", MAX_PATH, file, nullptr);
        Calibration c;
        GetPrivateProfileStringW(L"calibration", std::wstring(layout.begin(), layout.end()).c_str(), L"", text, std::size(text), file);
        const bool good = swscanf(text, L"%lf %lf %lf %lf %lf %lf", &c.scale_x, &c.row[0], &c.row[1], &c.row[2], &c.scale_y, &c.y) == 6 && c.scale_x > .3 && c.scale_x < 9 &&
                          c.scale_y > .3 && c.scale_y < 9;
        return good ? std::optional(c) : std::nullopt;
    }

    // To where the point would be on the default layout. Rows are 45 high.
    void apply(double& px, double& py) const {
        py = (py - y) / scale_y;
        const double at = std::clamp((py - 22.5) / 45, 0., 2.);
        const int above = std::min((int)at, 1);
        px = (px - row[above] - (row[above + 1] - row[above]) * (at - above)) / scale_x;
    }
};

// While the app calibrates, it only needs to know where each swipe started and ended.
[[maybe_unused]] static bool calibrating() {
    wchar_t file[MAX_PATH];
    GetFullPathNameW(L"settings.ini", MAX_PATH, file, nullptr);
    return GetPrivateProfileIntW(L"swipe", L"calibrating", 0, file) != 0;
}
