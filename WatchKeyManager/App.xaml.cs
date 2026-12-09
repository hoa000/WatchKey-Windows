using System.Threading;
using System.Windows;

namespace WatchKeyManager;

public partial class App : System.Windows.Application
{
    private Mutex? _singleInstanceMutex;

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

        _singleInstanceMutex = new Mutex(true, @"Global\WatchKeyManager_SingleInstance_v1", out bool createdNew);
        if (!createdNew)
        {
            System.Windows.MessageBox.Show(
                "WatchKey 控制面板已在运行中，请检查右下角系统托盘图标。",
                "WatchKey",
                MessageBoxButton.OK,
                MessageBoxImage.Information);
            Shutdown();
            return;
        }

        bool startMinimized = e.Args.Any(a => a.Equals("--minimized", StringComparison.OrdinalIgnoreCase));
        var win = new MainWindow(startMinimized);
        MainWindow = win;
        if (!startMinimized)
        {
            win.Show();
        }
    }

    protected override void OnExit(ExitEventArgs e)
    {
        _singleInstanceMutex?.ReleaseMutex();
        _singleInstanceMutex?.Dispose();
        base.OnExit(e);
    }
}
