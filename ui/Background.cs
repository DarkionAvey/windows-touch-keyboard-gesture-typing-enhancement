// SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Security.Principal;
using System.Text;
using Microsoft.Win32;

namespace GestureEnhancement;

// In the same order as in src/supervisor.h, src/shared.h and src/setup.h.
enum Phase { Off, Loading, Working, HelperFailed, AnotherCopy, CannotConnect, Paused, NoWindowsSupport }
enum Connection { Starting, WaitingForMod, WaitingForEngine, Connected, NotRecognised, UnsupportedWindows, KeyboardRestarting, LoadFailed }
enum Problem { None, NoSpace, NoInternet, WrongFile, CannotSave, Stopped, CannotUnpack, Unexpected }
enum Step { Preparing, GettingFuto, GettingCleverKeys, GettingWords, GettingOnnxRuntime, Unpacking }

readonly record struct State(bool Running, Phase Phase, Connection Connection, bool Wanted, bool SettingUp, bool Ready, int Percent, Problem Problem, Step Step, bool NoStartDistance);

/// <summary>The background part of the app: its state, its commands and the settings both share.</summary>
static class Background
{
    private const uint App = 0x8000;
    public const uint Switch = App + 2, SettingsChanged = App + 3, BeginSetup = App + 4, Quit = App + 6;

    private static readonly Dictionary<string, string> Options = Environment.GetCommandLineArgs().Where(a => a.StartsWith("--"))
        .Select(a => a[2..].Split('=', 2)).ToDictionary(a => a[0], a => a.Length > 1 ? a[1] : "");

    public static bool Started => Options.ContainsKey("background");
    /// <summary>Whether this window belongs to a downloaded file that isn't the installed version.</summary>
    public static bool IsNew => Options.ContainsKey("new") && InstalledVersion != Version;
    public static string? InstalledVersion => File.Exists(Installed) ? FileVersionInfo.GetVersionInfo(Installed).FileVersion : null;
    public static bool AskToUninstall => Options.ContainsKey("uninstall");
    public static string InstallFolder => Path.GetDirectoryName(Installed)!;
    private static string Installed => Options["installed"];
    private static string Settings => Path.Combine(Options["data"], "settings.ini");

    [DllImport("user32", CharSet = CharSet.Unicode)] private static extern nint FindWindowW(string type, string? title);
    [DllImport("user32")] private static extern nint SendMessageTimeoutW(nint window, uint message, nint w, nint l, uint flags, uint timeout, out nint result);
    [DllImport("user32")] private static extern bool PostMessageW(nint window, uint message, nint w, nint l);
    [DllImport("kernel32", CharSet = CharSet.Unicode)] private static extern uint GetPrivateProfileStringW(string section, string? name, string fallback, StringBuilder value, uint size, string file);
    [DllImport("kernel32", CharSet = CharSet.Unicode)] private static extern uint GetPrivateProfileStringW(string section, string? name, string fallback, char[] value, uint size, string file);
    [DllImport("kernel32", CharSet = CharSet.Unicode)] private static extern bool WritePrivateProfileStringW(string section, string? name, string? value, string file);

    private static nint Window => FindWindowW(Options["background"], null);

    public static State Read()
    {
        if (Window is var window && (window == 0 || SendMessageTimeoutW(window, App + 1, 0, 0, 2, 200, out var s) == 0 || (s & 1) == 0)) return default;
        return new(true, (Phase)(s >> 4 & 15), (Connection)(s >> 8 & 15), (s >> 12 & 1) != 0, (s >> 13 & 1) != 0, (s >> 15 & 1) != 0, (int)(s >> 16 & 255),
                   (Problem)(s >> 24 & 15), (Step)(s >> 28 & 15), (s >> 14 & 1) != 0);
    }

    public static bool Send(uint command, nint value = 0) => Window is var window && window != 0 && PostMessageW(window, command, value, 0);

    public static void Start(string arguments) => Process.Start(new ProcessStartInfo(Installed, arguments) { UseShellExecute = true });

    /// <summary>Installs the program that opened this window. Windows asks for permission.</summary>
    public static async Task<bool> InstallAsync()
    {
        Send(Quit);  // an older copy has to let go of its files
        for (var i = 0; i < 100 && Window != 0; i++) await Task.Delay(100);
        try
        {
            using var identity = WindowsIdentity.GetCurrent();
            using var process = Process.Start(new ProcessStartInfo(Options["exe"], "--install " + identity.User) { UseShellExecute = true, Verb = "runas" });
            if (process == null) return false;
            await process.WaitForExitAsync();
            if (process.ExitCode != 0) return false;
            Start("--setup");
            return true;
        }
        catch (System.ComponentModel.Win32Exception) { return false; }  // no permission
    }

    // --- settings ---

    private static string Get(string name)
    {
        var value = new StringBuilder(128);
        GetPrivateProfileStringW("swipe", name, "", value, 128, Settings);
        return value.ToString();
    }

    /// <summary>The models (0: both, 1: FUTO, 2: CleverKeys), and whether SwiftKey's words count too.</summary>
    public static (int Models, bool SwiftKey) Engine
    {
        get => Get("engine") switch { "futo-clever" => (0, false), "futo" => (1, false), "blend" => (1, true), "clever" => (2, false), "clever-swiftkey" => (2, true), _ => (0, true) };
        set
        {
            WritePrivateProfileStringW("swipe", "engine", value switch { (1, false) => "futo", (1, true) => "blend", (2, false) => "clever", (2, true) => "clever-swiftkey", (_, false) => "futo-clever", _ => "all" }, Settings);
            Send(SettingsChanged);
        }
    }

    /// <summary>Whether swipes are saved to debug.log. The engine restarts by itself when this changes.</summary>
    public static bool Records
    {
        get => Get("log") is not ("" or "0");
        set
        {
            WritePrivateProfileStringW("swipe", "log", value ? "1" : "0", Settings);
            Send(SettingsChanged);
        }
    }

    /// <summary>Whether swipes start at our own distance, and that distance in percent of a key's width (src/start-distance.h).</summary>
    public static bool CustomStart
    {
        get => Get("start_distance") is not ("" or "0");
        set
        {
            WritePrivateProfileStringW("swipe", "start_distance", value ? "1" : "0", Settings);
            Send(SettingsChanged);
        }
    }

    public static int StartPercent
    {
        get => int.TryParse(Get("start_distance_percent"), out var percent) ? Math.Clamp(percent, 10, 200) : 50;
        set
        {
            WritePrivateProfileStringW("swipe", "start_distance_percent", value.ToString(), Settings);
            Send(SettingsChanged);
        }
    }

    /// <summary>About what Windows does by itself, in the same percent. It takes 50 * sqrt(width * height / 161280), of the whole
    /// keyboard: 55 units on Compact, where a key is 30 wide, and 109 on the larger layouts, where a key is 75 wide.</summary>
    public static int WindowsStartPercent(string layout) => layout.StartsWith("narrow") ? 185 : 145;

    // --- calibration: the engine writes down where swipes start and end while this is on ---

    private static string Swipes => Path.Combine(Options["data"], "calibration.txt");

    public static bool Calibrating
    {
        set
        {
            WritePrivateProfileStringW("swipe", "calibrating", value ? "1" : null, Settings);
            try { File.Delete(Swipes); } catch (IOException) { }  // written to right now; the next start deletes it
        }
    }

    public static string[] CalibrationSwipes()
    {
        try
        {
            using var file = new StreamReader(new FileStream(Swipes, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete));
            var text = file.ReadToEnd();
            return text[..(text.LastIndexOf('\n') + 1)].Split('\n', StringSplitOptions.RemoveEmptyEntries);
        }
        catch (IOException) { return []; }
    }

    /// <summary>The layout the touch keyboard has now, named as in engine/layout.h, such as "wide-docked-1".</summary>
    public static string CurrentLayout()
    {
        string mode = "default", position = "default";
        try
        {
            using var keyboard = Windows.Management.Core.ApplicationDataManager.CreateForPackageFamily("MicrosoftWindows.Client.CBS_cw5n1h2txyewy");
            mode = Setting("KeyboardMode");
            position = Setting(mode == "narrow" ? "NarrowKeyboardLayoutPosition" : "KeyboardLayoutPosition");
            string Setting(string name) => keyboard.LocalSettings.Values[name] is string text && string.Concat(text.Where(char.IsAsciiLetterOrDigit)) is { Length: > 0 } plain ? plain : "default";
        }
        catch (Exception) { }  // the engine falls back to the same name
        using var settings = Registry.CurrentUser.OpenSubKey(@"Software\Microsoft\TabletTip\1.7");
        return $"{mode}-{position}-{(uint)(settings?.GetValue("EdgeTargetDockedState") as int? ?? 0)}";
    }

    /// <summary>By the names in the touch keyboard's settings.</summary>
    public static string LayoutName(string layout)
    {
        var parts = layout.Split('-');
        var name = parts[0] switch { "wide" => "default", "narrow" => "compact", "controller" => "gamepad", "full" => "traditional", var other => other };
        return parts.Length > 1 && parts[1] == "floating" ? "floating " + name : name;
    }

    public static bool CanSwipe(string layout) => layout.Split('-')[0] is not ("split" or "full");

    public static string[] CalibratedLayouts()
    {
        var names = new char[2048];
        var size = GetPrivateProfileStringW("calibration", null, "", names, (uint)names.Length, Settings);
        return new string(names, 0, (int)size).Split('\0', StringSplitOptions.RemoveEmptyEntries);
    }

    public static string SavedCalibration(string layout) => Get("calibration", layout);
    public static string SavedSwipes(string layout) => Get("calibration-swipes", layout);

    public static string SavedKeys(string layout) => Get("calibration-keys", layout);

    private static string Get(string section, string name)
    {
        var value = new char[2048];
        return new string(value, 0, (int)GetPrivateProfileStringW(section, name, "", value, (uint)value.Length, Settings));
    }

    /// <param name="swipes">Where the swipes of the calibration words started and ended, so more can be added later.</param>
    /// <param name="keys">What the keyboard itself said, if it did.</param>
    public static void SaveCalibration(string layout, string? values, string? swipes, string? keys)
    {
        WritePrivateProfileStringW("calibration", layout, values, Settings);
        WritePrivateProfileStringW("calibration-swipes", layout, swipes, Settings);
        WritePrivateProfileStringW("calibration-keys", layout, keys, Settings);
    }

    public static void DeleteCalibration(string layout) => SaveCalibration(layout, null, null, null);

    public static string Recording => Path.Combine(Options["data"], "debug.log");
    public static void ShowRecording() => Process.Start("explorer.exe", $"/select,\"{Recording}\"");
    public static string Version => FileVersionInfo.GetVersionInfo(Options["exe"]).FileVersion ?? "";

    private const string Run = @"Software\Microsoft\Windows\CurrentVersion\Run", Approved = @"Software\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\Run";

    public static bool StartsWithWindows
    {
        get
        {
            using var run = Registry.CurrentUser.OpenSubKey(Run);
            using var approved = Registry.CurrentUser.OpenSubKey(Approved);
            // An odd first byte means that it was turned off in Task Manager or Settings.
            return run?.GetValue(Options["run"]) != null && !(approved?.GetValue(Options["run"]) is byte[] { Length: > 0 } state && (state[0] & 1) != 0);
        }
        set
        {
            using var run = Registry.CurrentUser.CreateSubKey(Run);
            using var approved = Registry.CurrentUser.OpenSubKey(Approved, true);
            approved?.DeleteValue(Options["run"], false);
            if (value) run.SetValue(Options["run"], $"\"{Installed}\" --startup");
            else run.DeleteValue(Options["run"], false);
        }
    }
}
