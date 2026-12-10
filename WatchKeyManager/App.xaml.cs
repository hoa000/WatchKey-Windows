using System.Threading;
using System.Windows;

namespace WatchKeyManager;

public partial class App : System.Windows.Application
{
    private Mutex? _singleInstanceMutex;
    private bool _ownsMutex;

    protected override void OnStartup(StartupEventArgs e)
    {
        base.OnStartup(e);
        DispatcherUnhandledException += (_, args) =>
        {
            System.Windows.MessageBox.Show(
                $"WatchKey 控制面板发生未处理异常：\n{args.Exception.Message}",
                "WatchKey",
                MessageBoxButton.OK,
                MessageBoxImage.Error);
            args.Handled = true;
        };

        _singleInstanceMutex = new Mutex(true, @"Global\WatchKeyManager_SingleInstance_v1", out _ownsMutex);
        if (!_ownsMutex)
        {
            Shutdown();
            return;
        }

        var win = new MainWindow(false);
        MainWindow = win;
        win.Show();
    }

    protected override void OnExit(ExitEventArgs e)
    {
        if (_ownsMutex)
        {
            try { _singleInstanceMutex?.ReleaseMutex(); } catch { }
            _ownsMutex = false;
        }
        _singleInstanceMutex?.Dispose();
        base.OnExit(e);
    }
}
