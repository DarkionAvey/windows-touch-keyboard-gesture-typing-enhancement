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

readonly record struct State(bool Running, Phase Phase, Connection Connection, bool Wanted, bool SettingUp, bool Ready, int Percent, Problem Problem, Step Step);

/// <summary>The background part of the app: its state, its commands and the settings both share.</summary>
static class Background
{
    private const uint App = 0x8000;
    public const uint Switch = App + 2, SettingsChanged = App + 3, BeginSetup = App + 4, Quit = App + 6;

    private static readonly Dictionary<string, string> Options = Environment.GetCommandLineArgs().Where(a => a.StartsWith("--"))
        .Select(a => a[2..].Split('=', 2)).ToDictionary(a => a[0], a => a.Length > 1 ? a[1] : "");

    public static bool Started => Options.ContainsKey("background");
    public static bool IsNew => Options.ContainsKey("new");
    public static bool AskToUninstall => Options.ContainsKey("uninstall");
    public static string InstallFolder => Path.GetDirectoryName(Installed)!;
    private static string Installed => Options["installed"];
    private static string Settings => Path.Combine(Options["data"], "settings.ini");

    [DllImport("user32", CharSet = CharSet.Unicode)] private static extern nint FindWindowW(string type, string? title);
    [DllImport("user32")] private static extern nint SendMessageTimeoutW(nint window, uint message, nint w, nint l, uint flags, uint timeout, out nint result);
    [DllImport("user32")] private static extern bool PostMessageW(nint window, uint message, nint w, nint l);
    [DllImport("kernel32", CharSet = CharSet.Unicode)] private static extern uint GetPrivateProfileStringW(string section, string name, string fallback, StringBuilder value, uint size, string file);
    [DllImport("kernel32", CharSet = CharSet.Unicode)] private static extern bool WritePrivateProfileStringW(string section, string name, string value, string file);

    private static nint Window => FindWindowW(Options["background"], null);

    public static State Read()
    {
        if (Window is var window && (window == 0 || SendMessageTimeoutW(window, App + 1, 0, 0, 2, 200, out var s) == 0 || (s & 1) == 0)) return default;
        return new(true, (Phase)(s >> 4 & 15), (Connection)(s >> 8 & 15), (s >> 12 & 1) != 0, (s >> 13 & 1) != 0, (s >> 15 & 1) != 0, (int)(s >> 16 & 255),
                   (Problem)(s >> 24 & 15), (Step)(s >> 28 & 15));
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
