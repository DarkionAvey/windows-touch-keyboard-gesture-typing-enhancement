// SPDX-License-Identifier: GPL-3.0-only
using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using System.Runtime.InteropServices;
using Windows.Graphics;
using Windows.UI.ViewManagement;

namespace GestureEnhancement;

/// <summary>Shows what the background part is doing. Closing it ends this program; the background part stays.</summary>
public sealed partial class MainWindow : Window
{
    [DllImport("user32")] private static extern uint GetDpiForWindow(nint window);

    private readonly DispatcherTimer _timer = new() { Interval = TimeSpan.FromMilliseconds(400) };
    private readonly UISettings _system = new();
    private readonly nint _handle;
    private InputPane? _keyboard;
    private State? _shown;
    private bool? _installer;  // which of the two window shapes is in use
    private bool _loading = true, _installing, _declined, _asked;
    private DateTime _waitUntil;  // the background part is starting, so don't show that it isn't running

    public MainWindow()
    {
        InitializeComponent();
        _handle = WinRT.Interop.WindowNative.GetWindowHandle(this);
        ExtendsContentIntoTitleBar = true;
        SetTitleBar(Bar);
        Activated += (_, e) => BarTitle.Opacity = e.WindowActivationState == WindowActivationState.Deactivated ? 0.6 : 1;
        AppWindow.SetIcon(Path.Combine(AppContext.BaseDirectory, "app.ico"));
        Location.Text = "Installs to " + Background.InstallFolder;

        (var models, SwiftKeySwitch.IsOn) = Background.Engine;
        new[] { Both, Futo, Clever }[models].IsChecked = true;
        StartupSwitch.IsOn = Background.StartsWithWindows;
        _loading = false;
        ShowStates();

        Root.SizeChanged += (_, _) => Arrange();
        Root.ActualThemeChanged += (_, _) => { _shown = null; Update(); };
        _system.TextScaleFactorChanged += (_, _) => DispatcherQueue.TryEnqueue(Arrange);
        Setup.SizeChanged += (_, _) => FitInstaller();
        _timer.Tick += (_, _) => Update();
        _timer.Start();
        Closed += (_, _) => _timer.Stop();
        Root.Loaded += async (_, _) =>
        {
            Arrange();
            FollowKeyboard();
            if (Background.AskToUninstall && !_asked) { _asked = true; await AskToUninstallAsync(); }
        };
        _waitUntil = DateTime.UtcNow.AddSeconds(3);
        Update();
    }

    // --- size: handheld screens have little room, and people enlarge the text ---

    // The installer is a small dialog of a fixed size; the settings are a normal window.
    private void Fit(bool installer)
    {
        if (_installer == installer) return;
        _installer = installer;
        var area = DisplayArea.GetFromWindowId(AppWindow.Id, DisplayAreaFallback.Primary).WorkArea;
        var scale = GetDpiForWindow(_handle) / 96.0;
        var text = installer ? _system.TextScaleFactor : 1;
        int width = (int)((installer ? 480 : 760) * scale * Math.Min(text, 1.4)), height = (int)((installer ? 470 : 800) * scale * text);
        var presenter = AppWindow.Presenter as OverlappedPresenter;
        if (presenter != null) presenter.IsResizable = presenter.IsMaximizable = !installer;
        AppWindow.MoveAndResize(new RectInt32(area.X + Math.Max(0, area.Width - width) / 2, area.Y + Math.Max(0, area.Height - height) / 2, Math.Min(width, area.Width), Math.Min(height, area.Height)));
        if (presenter == null || installer) return;
        presenter.PreferredMinimumWidth = Math.Min((int)(320 * scale), area.Width);
        presenter.PreferredMinimumHeight = Math.Min((int)(320 * scale), area.Height);
        if (width >= area.Width || height >= area.Height) presenter.Maximize();
    }

    // As high as its first page, also with enlarged text or a message, and the same while it installs.
    private void FitInstaller()
    {
        if (_installer != true || Welcome.Visibility != Visibility.Visible || Root.XamlRoot == null) return;
        var area = DisplayArea.GetFromWindowId(AppWindow.Id, DisplayAreaFallback.Primary).WorkArea;
        var size = AppWindow.Size;
        var height = Math.Min(area.Height, (int)Math.Ceiling((Bar.ActualHeight + Setup.ActualHeight + 24) * Root.XamlRoot.RasterizationScale) + size.Height - AppWindow.ClientSize.Height);
        if (Math.Abs(height - size.Height) > 2) AppWindow.MoveAndResize(new RectInt32(AppWindow.Position.X, area.Y + (area.Height - height) / 2, size.Width, height));
    }

    private void Arrange()
    {
        var room = Root.ActualWidth / _system.TextScaleFactor;
        Bar.Padding = new Thickness(0, 0, AppWindow.TitleBar.RightInset / (GetDpiForWindow(_handle) / 96.0), 0);  // the window buttons
        var side = room < 500 ? 12 : 24;
        Pages.Width = Math.Min(1000, Root.ActualWidth);
        Pages.Padding = new Thickness(side, 0, side, Pages.Padding.Bottom);
        var edge = (Root.ActualWidth - Pages.Width) / 2 + side + 16;
        Master.Padding = new Thickness(edge, 12, edge, 12);  // lines up with the content of the cards
        var wide = room >= 560;
        var cards = new[] { Both, Futo, Clever };
        for (var i = 0; i < cards.Length; i++)
        {
            Grid.SetColumn(cards[i], wide ? i : 0);
            Grid.SetRow(cards[i], wide ? 0 : i);
            Grid.SetColumnSpan(cards[i], wide ? 1 : 3);
            cards[i].MinHeight = wide ? 84 : 60;
        }
    }

    // Keeps the box to type in above the touch keyboard.
    private void FollowKeyboard()
    {
        try
        {
            _keyboard = InputPaneInterop.GetForWindow(_handle);
            _keyboard.Showing += (pane, args) =>
            {
                if (TryBox.FocusState == FocusState.Unfocused) return;
                var bottom = AppWindow.Position.Y + AppWindow.Size.Height;
                var covered = bottom / Root.XamlRoot.RasterizationScale - pane.OccludedRect.Top;
                SetBottom(Math.Max(24, covered + 24));
                args.EnsuredFocusedElementInView = true;
                DispatcherQueue.TryEnqueue(() => TryCard.StartBringIntoView(new BringIntoViewOptions { VerticalAlignmentRatio = 0, AnimationDesired = true }));
            };
            _keyboard.Hiding += (_, _) => SetBottom(24);
        }
        catch (Exception) { _keyboard = null; }  // the page still scrolls by hand
    }

    private void SetBottom(double bottom) => Pages.Padding = new Thickness(Pages.Padding.Left, 0, Pages.Padding.Right, bottom);

    private void TryBox_Tapped(object sender, TappedRoutedEventArgs e)
    {
        _keyboard?.TryShow();  // also for a mouse: the box says so
    }

    // --- state ---

    private void Update()
    {
        var state = Background.Read();
        if (state.Running) _waitUntil = default;
        else if (DateTime.UtcNow < _waitUntil && !Background.IsNew) state = new State { Running = true, Phase = Phase.Loading, Wanted = true, Ready = true };
        if (state == _shown) return;  // nothing is touched unless something changed
        _shown = state;

        var welcome = state.Running ? !state.Ready && !state.SettingUp : Background.IsNew && !_installing;
        var progress = state.SettingUp || (_installing && !state.Ready && !welcome);
        Fit(welcome || progress);
        SetVisible(Setup, welcome || progress);
        SetVisible(Welcome, welcome);
        SetVisible(Progress, progress);
        SetVisible(Main, !welcome && !progress);
        SetVisible(Master, !welcome && !progress);

        if (welcome)
        {
            _installing = false;
            InstallButton.IsEnabled = true;
            SetupProblem.Message = _declined ? "Windows didn't get permission, so nothing was installed." : Describe(state.Problem);
            SetupProblem.IsOpen = SetupProblem.Message.Length > 0;
        }
        else if (progress)
        {
            ProgressStep.Text = state.SettingUp ? Describe(state.Step) : "Waiting for your permission to install";
            ProgressValue.IsIndeterminate = !state.SettingUp;
            ProgressValue.Value = state.Percent;
            ProgressText.Text = state.SettingUp ? $"{state.Percent}%" : "";
        }
        else
        {
            var (title, text, icon) = Describe(state);
            StatusTitle.Text = title;
            StatusText.Text = text;
            SetVisible(StatusText, text.Length > 0);
            var busy = icon == Look.Busy;
            StatusRing.IsActive = busy;
            SetVisible(StatusIcon, !busy);
            StatusIcon.Glyph = icon == Look.Trouble ? "\uE7BA" : "\uE765";
            StatusIcon.Foreground = (Brush)Application.Current.Resources[icon switch { Look.Trouble => "SystemFillColorCautionBrush", Look.On => "AccentTextFillColorPrimaryBrush", _ => "TextFillColorSecondaryBrush" }];
            _loading = true;
            MainSwitch.IsOn = state.Running && state.Wanted;
            StartupSwitch.IsOn = Background.StartsWithWindows;
            _loading = false;
            ShowStates();
            Enable(state.Wanted && icon != Look.Trouble);
        }
    }

    // Without the main switch these do nothing. Startup and Uninstall stay available.
    private void Enable(bool on)
    {
        foreach (var control in new Control[] { Both, Futo, Clever, SwiftKeySwitch, TryBox }) control.IsEnabled = on;
        foreach (var part in new UIElement[] { ModelTitle, SwiftKeyText, SwiftKeyState, TryTitle }) part.Opacity = on ? 1 : 0.4;
    }

    private static void SetVisible(UIElement element, bool visible) => element.Visibility = visible ? Visibility.Visible : Visibility.Collapsed;

    private void ShowStates()
    {
        foreach (var (text, toggle) in new[] { (MainState, MainSwitch), (SwiftKeyState, SwiftKeySwitch), (StartupState, StartupSwitch) }) text.Text = toggle.IsOn ? "On" : "Off";
    }

    private enum Look { Off, On, Busy, Trouble }

    private static (string, string, Look) Describe(State s) => (s.Running, s.Phase, s.Connection) switch
    {
        (false, _, _) => ("Not running", "Turn it on to start it again.", Look.Trouble),
        (_, Phase.Working, Connection.Connected or Connection.WaitingForEngine) => ("Enhanced swiping is on", "", Look.On),
        (_, Phase.Working, Connection.WaitingForMod) => ("Waiting", "Turn off the old Windhawk swipe mod first.", Look.Trouble),
        (_, Phase.Loading or Phase.Working, _) => ("Enhanced swiping is starting", "", Look.Busy),
        (_, Phase.HelperFailed, _) => ("The models keep stopping", "Turn it on to try again.", Look.Trouble),
        (_, Phase.AnotherCopy, _) => ("Another copy is running", "Close it, then turn this on.", Look.Trouble),
        (_, Phase.CannotConnect, _) => ("Can't connect to the touch keyboard", "Turn it on to try again.", Look.Trouble),
        (_, Phase.Paused, _) => ("Paused to be safe", "The touch keyboard restarted. Turn it on to try again.", Look.Trouble),
        (_, Phase.NoWindowsSupport, _) => ("This Windows version isn't supported", "It works on Windows 11 24H2 and 25H2.", Look.Trouble),
        _ => ("Enhanced swiping is off", "", Look.Off),
    };

    private static string Describe(Step step) => step switch
    {
        Step.GettingFuto => "Downloading the FUTO Swipe models from Hugging Face",
        Step.GettingCleverKeys => "Downloading the CleverKeys model from GitHub",
        Step.GettingWords => "Downloading the English word list from Codeberg",
        Step.GettingOnnxRuntime => "Downloading ONNX Runtime from PyPI",
        Step.Unpacking => "Unpacking ONNX Runtime",
        _ => "Preparing the download",
    };

    private static string Describe(Problem problem) => problem switch
    {
        Problem.None => "",
        Problem.NoSpace => "There isn't enough free space. Setup needs about 150 MB more.",
        Problem.NoInternet => "The download stopped. Check your internet connection and try again.",
        Problem.WrongFile => "A downloaded file wasn't the expected one, so it was thrown away. Try again later.",
        Problem.CannotSave => "A downloaded file couldn't be saved. Try again.",
        Problem.Stopped => "Setup was stopped. What was downloaded so far is kept.",
        Problem.CannotUnpack => "The download couldn't be unpacked. Try again.",
        _ => "Something went wrong. Try again.",
    };

    // --- actions ---

    // A tap anywhere on a card counts for its switch.
    private void Card_Tapped(object sender, TappedRoutedEventArgs e)
    {
        if (sender is not FrameworkElement { Tag: ToggleSwitch { IsEnabled: true } toggle }) return;
        for (var at = e.OriginalSource as DependencyObject; at != null && !ReferenceEquals(at, sender); at = VisualTreeHelper.GetParent(at))
            if (ReferenceEquals(at, toggle)) return;  // it handled the tap itself
        toggle.IsOn = !toggle.IsOn;
    }

    private void MainSwitch_Toggled(object sender, RoutedEventArgs e)
    {
        ShowStates();
        if (_loading) return;
        if (!Background.Send(Background.Switch, MainSwitch.IsOn ? 1 : 0) && MainSwitch.IsOn)
        {
            _waitUntil = DateTime.UtcNow.AddSeconds(5);
            Background.Start("--startup");
        }
    }

    private void Model_Checked(object sender, RoutedEventArgs e) => SaveEngine();
    private void SwiftKey_Toggled(object sender, RoutedEventArgs e) { ShowStates(); SaveEngine(); }

    private void SaveEngine()
    {
        if (!_loading) Background.Engine = (Futo.IsChecked == true ? 1 : Clever.IsChecked == true ? 2 : 0, SwiftKeySwitch.IsOn);
    }

    private void Startup_Toggled(object sender, RoutedEventArgs e)
    {
        ShowStates();
        if (!_loading) Background.StartsWithWindows = StartupSwitch.IsOn;
    }

    private async void Install_Click(object sender, RoutedEventArgs e)
    {
        InstallButton.IsEnabled = false;
        if (!Background.IsNew) { Background.Send(Background.BeginSetup); return; }  // installed, only files are missing
        _installing = true;
        _declined = false;
        _shown = null;
        Update();
        if (await Background.InstallAsync()) return;
        _installing = false;
        _declined = true;
        _shown = null;
        Update();
    }

    private async void Uninstall_Click(object sender, RoutedEventArgs e) => await AskToUninstallAsync();

    private async Task AskToUninstallAsync()
    {
        var dialog = new ContentDialog
        {
            XamlRoot = Root.XamlRoot,
            Title = "Uninstall Touch Keyboard Gesture Enhancement?",
            Content = "This removes the app, models, and user settings.",
            PrimaryButtonText = "Uninstall",
            CloseButtonText = "Cancel",
            DefaultButton = ContentDialogButton.Close,
        };
        if (await dialog.ShowAsync() != ContentDialogResult.Primary) return;
        Background.Start("--remove-all");
        Close();
    }
}
