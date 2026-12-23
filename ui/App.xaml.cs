// SPDX-License-Identifier: GPL-3.0-only
using Microsoft.UI.Xaml;

namespace GestureEnhancement;

public partial class App : Application
{
    private MainWindow? _window;

    public App() => InitializeComponent();

    protected override void OnLaunched(LaunchActivatedEventArgs args)
    {
        if (!Background.Started) { Exit(); return; }  // only the background part opens this window
        _window = new MainWindow();
        _window.Activate();
    }
}
