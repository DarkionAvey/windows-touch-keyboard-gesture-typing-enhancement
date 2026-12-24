// SPDX-License-Identifier: GPL-3.0-only
using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Hosting;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Animation;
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
    private readonly DispatcherTimer _swipes = new() { Interval = TimeSpan.FromMilliseconds(120) };
    private Calibration? _calibration;
    private DateTime? _typed;  // something was written during the calibration, and no swipe seen yet
    private bool? _asking;  // to switch to the layout that is being calibrated
    private string? _layout;  // the one the card was last shown for
    private bool _on, _usable, _narrow, _scanning;
    private DateTime _swiped;  // the keyboard writes the word only after its swipe was read
    private bool? _installer;  // which of the two window shapes is in use
    private bool _loading = true, _installing, _installed, _declined, _asked;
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
        if (Background.IsNew && Background.InstalledVersion is { } older)
        {
            var update = $"Update {older} \u2192 {Background.Version}";
            InstallButton.Content = new TextBlock { Text = update, TextWrapping = TextWrapping.Wrap, TextAlignment = TextAlignment.Center };
            AutomationProperties.SetName(InstallButton, update);
            foreach (var part in new[] { WelcomeText, WelcomeSize, Location, Licenses }) SetVisible(part, false);
        }

        (var models, SwiftKeySwitch.IsOn) = Background.Engine;
        new[] { Both, Futo, Clever }[models].IsChecked = true;
        StartupSwitch.IsOn = Background.StartsWithWindows;
        DebugSwitch.IsOn = Background.Records;
        StartSwitch.IsOn = Background.CustomStart;
        StartSlider.Value = Background.StartPercent;
        StartValue.Text = $"{StartSlider.Value}%";
        SetVisible(StartSlide, StartSwitch.IsOn);
        StartSlide.Tag = StartSwitch.IsOn;
        About.Text = $"Version {Background.Version}. {About.Text}";
        _loading = false;
        ShowStates();

        Root.SizeChanged += (_, _) => Arrange();
        Root.ActualThemeChanged += (_, _) => { _shown = null; Update(); };
        _system.TextScaleFactorChanged += (_, _) => DispatcherQueue.TryEnqueue(Arrange);
        Setup.SizeChanged += (_, _) => FitInstaller();
        Background.Calibrating = false;  // if the last window was closed the hard way
        ShowCalibration();
        _swipes.Tick += (_, _) => FollowCalibration();
        _timer.Tick += (_, _) => Update();
        _timer.Start();
        Closed += (_, _) => { _timer.Stop(); if (_calibration != null) StopCalibration(); };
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
        if (_narrow == wide && _calibration == null) ShowCalibration();
        var cards = new[] { Both, Futo, Clever };
        for (var i = 0; i < cards.Length; i++)
        {
            Grid.SetColumn(cards[i], wide ? i : 0);
            Grid.SetRow(cards[i], wide ? 0 : i);
            Grid.SetColumnSpan(cards[i], wide ? 1 : 3);
            cards[i].MinHeight = wide ? 84 : 60;
        }
    }

    // Keeps the box in use above the touch keyboard.
    private void FollowKeyboard()
    {
        try
        {
            _keyboard = InputPaneInterop.GetForWindow(_handle);
            _keyboard.Showing += (pane, args) =>
            {
                var card = CalibrationBox.FocusState != FocusState.Unfocused ? CalibrateCard : TryBox.FocusState != FocusState.Unfocused ? TryCard : null;
                if (card == null) return;
                if (card == CalibrateCard) ScanKeys(500);  // the keys come in with an animation
                var bottom = AppWindow.Position.Y + AppWindow.Size.Height;
                var covered = bottom / Root.XamlRoot.RasterizationScale - pane.OccludedRect.Top;
                SetBottom(Math.Max(24, covered + 24));
                args.EnsuredFocusedElementInView = true;
                DispatcherQueue.TryEnqueue(() => card.StartBringIntoView(new BringIntoViewOptions { VerticalAlignmentRatio = 0, AnimationDesired = true }));
            };
            _keyboard.Hiding += (_, _) => SetBottom(24);
        }
        catch (Exception) { _keyboard = null; }  // the page still scrolls by hand
    }

    private void SetBottom(double bottom) => Pages.Padding = new Thickness(Pages.Padding.Left, 0, Pages.Padding.Right, bottom);

    private void Box_Tapped(object sender, TappedRoutedEventArgs e)
    {
        _keyboard?.TryShow();  // also for a mouse: the box says so
        if (ReferenceEquals(sender, CalibrationBox)) ScanKeys(500);
    }

    // --- state ---

    private void Update()
    {
        SetVisible(ShowRecording, File.Exists(Background.Recording));
        var outdated = Background.IsNew && !_installed;  // an older version may be running: its state doesn't matter
        var state = outdated ? default : Background.Read();
        if (state.Running) _waitUntil = default;
        else if (DateTime.UtcNow < _waitUntil && !outdated && !_installing) state = new State { Running = true, Phase = Phase.Loading, Wanted = true, Ready = true };
        if (_layout != Background.CurrentLayout()) _shown = null;
        if (state == _shown) return;  // nothing is touched unless something changed
        _shown = state;

        var welcome = outdated ? !_installing : state.Running && !state.Ready && !state.SettingUp;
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
            _on = icon == Look.On;
            _usable = state.Wanted && icon != Look.Trouble;
            var layout = Background.CurrentLayout();
            if (_on && Background.CanSwipe(layout) && !Background.CalibratedLayouts().Contains(layout))  // the engine leaves these swipes to Windows
                (title, text, icon) = ("On, but blocked", $"Calibrate the {Background.LayoutName(layout)} layout first. Until then, Windows' own swiping is used.", Look.Trouble);
            StatusTitle.Text = title;
            StatusText.Text = text;
            SetVisible(StatusText, text.Length > 0);
            var busy = icon == Look.Busy;
            StatusRing.IsActive = busy;
            SetVisible(StatusIcon, !busy);
            SetVisible(StatusMark, busy || icon == Look.Trouble);
            _loading = true;
            MainSwitch.IsOn = state.Running && state.Wanted;
            StartupSwitch.IsOn = Background.StartsWithWindows;
            _loading = false;
            ShowStates();
            ShowCalibration();
            if (_calibration != null && !_on && icon != Look.Busy) StopCalibration();
        }
    }

    // Without the main switch these do nothing. The box stays usable, to compare with the keyboard's own words.
    // The models also wait for the current layout's calibration.
    private void Enable(bool calibrated)
    {
        var models = _usable && calibrated;
        foreach (var control in new Control[] { Both, Futo, Clever, SwiftKeySwitch }) control.IsEnabled = models;
        foreach (var part in new UIElement[] { ModelTitle, SwiftKeyText, SwiftKeyState }) part.Opacity = models ? 1 : 0.4;
        CalibrateText.Opacity = _usable ? 1 : 0.4;
        StartSwitch.IsEnabled = StartSlider.IsEnabled = _usable;
        foreach (var part in new UIElement[] { StartText, StartState, StartSlide }) part.Opacity = _usable ? 1 : 0.4;
        StartHint.Text = StartSwitch.IsOn && _shown?.NoStartDistance == true ? "Not possible on this Windows build yet, so Windows' own distance is used."
            : "Makes short words of nearby letters, such as \u201Cas\u201D and \u201Cill\u201D, easier to swipe.";
        ModelHint.Text = "Calibrate this layout first";
        SetVisible(ModelHint, _usable && !calibrated);
    }

    private static void SetVisible(UIElement element, bool visible) => element.Visibility = visible ? Visibility.Visible : Visibility.Collapsed;

    private void ShowStates()
    {
        foreach (var (text, toggle) in new[] { (MainState, MainSwitch), (SwiftKeyState, SwiftKeySwitch), (StartState, StartSwitch), (StartupState, StartupSwitch), (DebugState, DebugSwitch) }) text.Text = toggle.IsOn ? "On" : "Off";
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

    private void Start_Toggled(object sender, RoutedEventArgs e)
    {
        ShowStates();
        if (_loading) return;
        Background.CustomStart = StartSwitch.IsOn;
        Slide(StartSlide, StartSwitch.IsOn);
        _shown = null;
    }

    private void Start_ValueChanged(object sender, Microsoft.UI.Xaml.Controls.Primitives.RangeBaseValueChangedEventArgs e)
    {
        if (_loading) return;  // also while the page is being made
        StartValue.Text = $"{e.NewValue}%";
        Background.StartPercent = (int)e.NewValue;
    }

    private void Marks_SizeChanged(object sender, SizeChangedEventArgs e) => PlaceMarks();

    private void PlaceMarks()
    {
        const double thumb = 20;  // its middle stops half a thumb before the ends of the track
        var width = Marks.ActualWidth;
        if (width == 0) return;
        double end = 0;
        foreach (var (value, tick, text) in new[] { (50, RecommendedTick, RecommendedMark), (Background.WindowsStartPercent(Background.CurrentLayout()), WindowsTick, WindowsMark) })
        {
            var x = thumb / 2 + (value - StartSlider.Minimum) / (StartSlider.Maximum - StartSlider.Minimum) * (width - thumb);
            text.Measure(new(double.PositiveInfinity, double.PositiveInfinity));
            var size = text.DesiredSize.Width - text.Margin.Left - text.Margin.Right;
            var left = Math.Clamp(x - size / 2, 0, Math.Max(0, width - size));
            tick.Margin = new Thickness(x, 0, 0, 0);
            text.Margin = new Thickness(left, left < end + 8 && end > 0 ? 8 + text.ActualHeight : 8, 0, 0);  // on a second line with large text
            end = left + size;
        }
    }

    private void Calibrate_Click(object sender, RoutedEventArgs e)
    {
        if (_calibration != null) StopCalibration();
        else StartCalibration(Background.CurrentLayout(), false);
    }

    private void StartCalibration(string layout, bool improve)
    {
        _calibration = new Calibration(layout, improve);
        Background.Calibrating = true;
        _asking = null;
        _swiped = default;
        ShowWord();
        Slide(CalibrationSlide, true, () => CalibrateCard.StartBringIntoView(new BringIntoViewOptions { VerticalAlignmentRatio = 0, AnimationDesired = true }));
        ShowCalibration();
        _swipes.Start();
        CalibrationBox.Focus(FocusState.Programmatic);
        _keyboard?.TryShow();
    }

    // Opens or closes a part of a card as in the Settings app: its content comes down from behind what is above it. The box
    // is a StackPanel, so its content keeps its full height meanwhile.
    private readonly Dictionary<StackPanel, Storyboard> _slides = [];

    private void Slide(StackPanel box, bool open, Action? done = null)
    {
        if (box.Tag is bool now ? now == open : !open) return;
        box.Tag = open;
        var content = (FrameworkElement)box.Children[0];
        var from = box.Visibility == Visibility.Visible ? box.ActualHeight : 0;
        if (_slides.Remove(box, out var running)) running.Stop();  // turned round halfway
        box.Visibility = Visibility.Visible;
        box.Height = double.NaN;
        box.UpdateLayout();
        var full = content.ActualHeight;
        if (!_system.AnimationsEnabled || full == 0) { Finish(); return; }

        var to = open ? full : 0;
        box.Height = from;
        var visual = ElementCompositionPreview.GetElementVisual(box);
        visual.Clip = visual.Compositor.CreateInsetClip();  // follows the height by itself
        content.RenderTransform = new TranslateTransform { Y = from - full };
        var story = _slides[box] = new Storyboard();
        Animate(box, "Height", from, to);
        Animate(content.RenderTransform, "Y", from - full, to - full);
        story.Completed += (_, _) =>
        {
            if (!_slides.TryGetValue(box, out var current) || current != story) return;
            _slides.Remove(box);
            story.Stop();
            Finish();
        };
        story.Begin();

        void Finish()
        {
            ElementCompositionPreview.GetElementVisual(box).Clip = null;
            content.RenderTransform = null;
            box.Height = double.NaN;
            SetVisible(box, open);
            done?.Invoke();
        }

        void Animate(DependencyObject target, string property, double start, double end)
        {
            var animation = new DoubleAnimationUsingKeyFrames { EnableDependentAnimation = true };
            animation.KeyFrames.Add(new DiscreteDoubleKeyFrame { KeyTime = TimeSpan.Zero, Value = start });
            animation.KeyFrames.Add(new SplineDoubleKeyFrame
            {
                KeyTime = TimeSpan.FromMilliseconds(open ? 333 : 167), Value = end,
                KeySpline = new KeySpline { ControlPoint1 = open ? new(0, 0) : new(1, 1), ControlPoint2 = new(0, 1) },
            });
            Storyboard.SetTarget(animation, target);
            Storyboard.SetTargetProperty(animation, property);
            story.Children.Add(animation);
        }
    }

    private void TurnArrow(bool up)
    {
        var turn = (RotateTransform)LayoutsGlyph.RenderTransform;
        if (turn.Angle == (up ? 180 : 0)) return;
        var animation = new DoubleAnimation { To = up ? 180 : 0, Duration = TimeSpan.FromMilliseconds(_system.AnimationsEnabled ? 167 : 0) };
        Storyboard.SetTarget(animation, turn);
        Storyboard.SetTargetProperty(animation, "Angle");
        var story = new Storyboard();
        story.Children.Add(animation);
        story.Begin();
    }

    // Asks the keyboard for the places of its keys, beside the words. Whether that works shows only on the card afterwards.
    private async void ScanKeys(int wait)
    {
        if (_scanning || _calibration is not { } calibration) return;
        _scanning = true;
        try
        {
            await Task.Delay(wait);
            if (calibration.Layout != Background.CurrentLayout()) return;
            var keys = await Task.Run(KeyScan.Read);
            if (keys.Length > 0 && calibration.Layout == Background.CurrentLayout()) calibration.Keys = keys;
        }
        finally { _scanning = false; }
    }

    private string Letters => string.Join(" \u2192 ", _calibration!.Word.ToUpperInvariant().ToCharArray());

    private void ShowWord()
    {
        CalibrationBox.Text = "";
        _typed = null;
        _asking = _calibration!.Layout != Background.CurrentLayout();
        if (_asking == true)
        {
            CalibrationWord.Text = $"Switch to the {Background.LayoutName(_calibration.Layout)} layout";
            CalibrationHint.Text = "Change the layout in the touch keyboard's settings menu. The calibration then continues by itself.";
            return;
        }
        CalibrationProgress.Maximum = _calibration.Words.Length;
        CalibrationProgress.Value = _calibration.Done;
        CalibrationWord.Text = $"{_calibration.Done + 1} of {_calibration.Words.Length}: swipe \u201C{_calibration.Word}\u201D";
        CalibrationHint.Text = $"Slide your finger over {Letters} on the touch keyboard, then lift it. The next word comes by itself.";
    }

    private void FollowCalibration()
    {
        if (_calibration == null) return;
        if (_asking != (_calibration.Layout != Background.CurrentLayout())) ShowWord();
        if (_asking == true) { _calibration.Read(); return; }
        var right = _calibration.Read();
        if (right == null)
        {
            // Words without a swipe were tapped, key by key.
            if (_typed == null && CalibrationBox.Text.Length > 0 && DateTime.UtcNow - _swiped > TimeSpan.FromSeconds(1)) CalibrationBox.Text = "";
            if (_typed is { } since && DateTime.UtcNow - since > TimeSpan.FromSeconds(1.5)) TryAgain("No swipe arrived");
            return;
        }
        _swiped = DateTime.UtcNow;
        if (!_calibration.Finished) ScanKeys(0);
        if (right == false) { TryAgain("That was another word"); return; }
        if (!_calibration.Finished) { ShowWord(); return; }
        _calibration.Save();
        StopCalibration();
    }

    private void TryAgain(string why)
    {
        CalibrationHint.Text = $"{why}. Slide over {Letters} in one go, without lifting your finger.";
        CalibrationBox.Text = "";
        _typed = null;
    }

    private void CalibrationBox_TextChanged(object sender, TextChangedEventArgs e)
    {
        // Not the word of the last swipe, nor a period or space that the keyboard adds by itself.
        if (_calibration != null && CalibrationBox.Text.Any(char.IsLetter) && DateTime.UtcNow - _swiped > TimeSpan.FromSeconds(1)) _typed = DateTime.UtcNow;
    }

    private void CalibrationBox_KeyDown(object sender, KeyRoutedEventArgs e)
    {
        if (e.Key != Windows.System.VirtualKey.Enter) return;
        e.Handled = true;
        FollowCalibration();
        if (_calibration != null && _calibration.Read() == null && (_typed != null || CalibrationBox.Text.Length == 0)) TryAgain("Enter isn't needed");
    }

    private void StopCalibration()
    {
        _swipes.Stop();
        _calibration = null;
        Background.Calibrating = false;
        _shown = null;
        Update();
        // Otherwise the focus goes from the closing box to the models, and the page scrolls there.
        CalibrateCard.UpdateLayout();
        if (!LayoutsButton.Focus(FocusState.Programmatic)) CalibrateButton.Focus(FocusState.Programmatic);
        Slide(CalibrationSlide, false);
    }

    private void ShowCalibration()
    {
        var current = _layout = Background.CurrentLayout();
        var name = Background.LayoutName(current);
        var layouts = Background.CalibratedLayouts();
        var known = layouts.Contains(current);
        var swipes = Background.CanSwipe(current);
        CalibrateButton.Content = _calibration != null ? "Cancel" : layouts.Length > 0 && !known && swipes ? $"Calibrate {name} layout" : "Calibrate";
        CalibrateButton.IsEnabled = _calibration != null || (_on && swipes && !known);
        CalibrateButton.Style = (Style)Application.Current.Resources[_calibration == null && swipes && !known ? "AccentButtonStyle" : "DefaultButtonStyle"];
        Enable(known || !swipes);
        PlaceMarks();
        CalibrateHint.Text = !swipes ? $"The {name} layout doesn't support swiping."
            : known ? $"The {name} layout is calibrated."
            : layouts.Length > 0 ? $"The {name} layout isn't calibrated yet."
            : "Swipe four words so the models learn where your keys are. Each keyboard layout is calibrated separately.";

        SetVisible(LayoutsButton, layouts.Length > 0 && _calibration == null);
        var narrow = _narrow = Root.ActualWidth / _system.TextScaleFactor < 560;
        Layouts.Children.Clear();
        foreach (var layout in layouts)
        {
            var row = new Grid { Padding = new Thickness(16, 12, 16, 12), ColumnSpacing = 8, BorderThickness = new Thickness(0, 1, 0, 0), BorderBrush = (Brush)Application.Current.Resources["DividerStrokeColorDefaultBrush"] };
            foreach (var width in new[] { new GridLength(1, GridUnitType.Star), GridLength.Auto }) row.ColumnDefinitions.Add(new ColumnDefinition { Width = width });
            row.RowDefinitions.Add(new RowDefinition());
            row.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
            var title = Background.LayoutName(layout);
            title = char.ToUpperInvariant(title[0]) + title[1..];
            var same = layouts.TakeWhile(l => l != layout).Count(l => Background.LayoutName(l) == Background.LayoutName(layout));
            if (same > 0) title += $" ({same + 1})";
            var text = new StackPanel { VerticalAlignment = VerticalAlignment.Center };
            text.Children.Add(new TextBlock { Text = title, Style = (Style)Application.Current.Resources["Name"] });
            text.Children.Add(new TextBlock { Text = $"{(Background.SavedKeys(layout) != "" ? "Key positions scanned, " : "")}{Calibration.SwipedWords(layout)} words swiped", TextWrapping = TextWrapping.Wrap, Style = (Style)Application.Current.Resources["Hint"] });
            row.Children.Add(text);
            var buttons = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
            Grid.SetColumn(buttons, narrow ? 0 : 1);  // below the name where there is little room
            Grid.SetRow(buttons, narrow ? 1 : 0);
            Grid.SetColumnSpan(buttons, narrow ? 2 : 1);
            if (narrow) buttons.Margin = new Thickness(0, 8, 0, 0);
            row.Children.Add(buttons);
            Add("Improve", _on, () => StartCalibration(layout, true));
            Add("Recalibrate", _on, () => StartCalibration(layout, false));
            Add("Delete", true, () => { Background.DeleteCalibration(layout); _shown = null; Update(); });
            Layouts.Children.Add(row);

            void Add(string label, bool enabled, Action action)
            {
                var button = new Button { Content = label, MinHeight = 44, IsEnabled = enabled };
                if (narrow) button.Padding = new Thickness(8, 5, 8, 6);
                AutomationProperties.SetName(button, $"{label} {title}");
                button.Click += (_, _) => action();
                buttons.Children.Add(button);
            }
        }
        var open = LayoutsButton.IsChecked == true && LayoutsButton.Visibility == Visibility.Visible;
        Slide(LayoutsSlide, open);
        TurnArrow(LayoutsButton.IsChecked == true);
    }

    private void Layouts_Click(object sender, RoutedEventArgs e) => ShowCalibration();

    private void Debug_Toggled(object sender, RoutedEventArgs e)
    {
        ShowStates();
        if (!_loading) Background.Records = DebugSwitch.IsOn;
    }

    private void ShowRecording_Click(object sender, RoutedEventArgs e) => Background.ShowRecording();

    private async void Install_Click(object sender, RoutedEventArgs e)
    {
        InstallButton.IsEnabled = false;
        if (!Background.IsNew) { Background.Send(Background.BeginSetup); return; }  // installed, only files are missing
        _installing = true;
        _declined = false;
        _shown = null;
        Update();
        if (await Background.InstallAsync())
        {
            _installed = true;  // from here on it follows the new version, which was just started
            return;
        }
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
