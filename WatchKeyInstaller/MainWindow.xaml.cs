using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Windows;
using System.Windows.Interop;
using Microsoft.Win32;

namespace WatchKeyInstaller;

public partial class MainWindow : Window
{
    private const string ServiceName = "WatchKeyService";
    private const string InstallDir = @"C:\Program Files\WatchKey";
    private const string DataDir = @"C:\ProgramData\WatchKey";
    private const string ProviderClsid = "{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}";
    private const string UninstallRegPath = @"SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\WatchKey";

    private readonly bool _uninstallMode;
    private bool _finished;

    [DllImport("dwmapi.dll")]
    private static extern int DwmSetWindowAttribute(IntPtr hwnd, int attr, ref int attrValue, int attrSize);

    public MainWindow(bool uninstallMode)
    {
        InitializeComponent();
        _uninstallMode = uninstallMode;

        SourceInitialized += (_, _) =>
        {
            try
            {
                var hwnd = new WindowInteropHelper(this).Handle;
                int dark = 1; DwmSetWindowAttribute(hwnd, 20, ref dark, sizeof(int));
                int corner = 2; DwmSetWindowAttribute(hwnd, 33, ref corner, sizeof(int));
            }
            catch { }
        };

        if (_uninstallMode)
        {
            Title = "卸载 WatchKey for Windows";
            LblSub.Text = "标准卸载向导 · 清理服务与锁屏组件";
            PanelInstall.Visibility = Visibility.Collapsed;
            PanelUninstall.Visibility = Visibility.Visible;
            ChkLaunchAfter.Visibility = Visibility.Collapsed;
            BtnAction.Content = "确认卸载";
        }
    }

    private void BtnClose_Click(object sender, RoutedEventArgs e) => Close();

    private async void BtnAction_Click(object sender, RoutedEventArgs e)
    {
        if (_finished)
        {
            if (!_uninstallMode && ChkLaunchAfter.IsChecked == true)
            {
                string mgr = Path.Combine(InstallDir, "WatchKeyManager.exe");
                if (File.Exists(mgr))
                {
                    Process.Start(new ProcessStartInfo(mgr) { UseShellExecute = true });
                }
            }
            Close();
            return;
        }

        BtnAction.IsEnabled = false;
        BtnClose.IsEnabled = false;

        try
        {
            if (_uninstallMode)
            {
                bool purge = ChkPurgeData.IsChecked == true;
                await Task.Run(() => PerformUninstall(purge));
                LblUninstallLog.Text = "卸载完成！WatchKey 已从系统中干净移除。";
                PrgUninstall.Value = 100;
            }
            else
            {
                bool doSvc = ChkInstallService.IsChecked == true;
                bool doCp = ChkInstallCp.IsChecked == true;
                bool doStartMenu = ChkStartMenu.IsChecked == true;
                bool doDesktop = ChkDesktop.IsChecked == true;
                bool doAutoStart = ChkAutoStart.IsChecked == true;

                await Task.Run(() => PerformInstall(doSvc, doCp, doStartMenu, doDesktop, doAutoStart));
                LblInstallLog.Text = "安装成功！可在开始菜单或右下角托盘打开 WatchKey 控制面板。";
                PrgInstall.Value = 100;
            }

            _finished = true;
            BtnAction.Content = "完成";
            BtnAction.IsEnabled = true;
            BtnClose.Visibility = Visibility.Collapsed;
        }
        catch (Exception ex)
        {
            string msg = $"操作失败：{ex.Message}";
            if (_uninstallMode) LblUninstallLog.Text = msg;
            else LblInstallLog.Text = msg;
            MessageBox.Show(msg, "WatchKey 安装程序", MessageBoxButton.OK, MessageBoxImage.Error);
            BtnAction.IsEnabled = true;
            BtnClose.IsEnabled = true;
        }
    }

    private void Report(int pct, string text)
    {
        Dispatcher.Invoke(() =>
        {
            if (_uninstallMode) { PrgUninstall.Value = pct; LblUninstallLog.Text = text; }
            else { PrgInstall.Value = pct; LblInstallLog.Text = text; }
        });
    }

    private void PerformInstall(bool doSvc, bool doCp, bool doStartMenu, bool doDesktop, bool doAutoStart)
    {
        Report(10, "正在停止已有 WatchKey 进程与服务...");
        KillRunningManager();
        StopAndDeleteService("WatchKeyMockAuth");
        StopAndDeleteService(ServiceName);

        Report(25, "正在创建程序目录并加固数据目录 ACL...");
        Directory.CreateDirectory(InstallDir);
        Directory.CreateDirectory(DataDir);
        RunHidden("icacls.exe", $"\"{DataDir}\" /inheritance:r /grant:r \"SYSTEM:(OI)(CI)F\" \"Administrators:(OI)(CI)F\"");

        Report(45, "正在释放 WatchKey 核心文件...");
        var asm = Assembly.GetExecutingAssembly();
        using (var stream = asm.GetManifestResourceStream("WatchKeyInstaller.payload.zip")
               ?? throw new InvalidOperationException("安装载荷缺失 (WatchKeyInstaller.payload.zip)"))
        using (var zip = new ZipArchive(stream, ZipArchiveMode.Read))
        {
            foreach (var entry in zip.Entries)
            {
                if (string.IsNullOrEmpty(entry.Name)) continue;
                if (entry.Name.Equals("watchkey_public_key.der", StringComparison.OrdinalIgnoreCase))
                {
                    string idDst = Path.Combine(DataDir, entry.Name);
                    if (!File.Exists(idDst)) entry.ExtractToFile(idDst, true);
                    continue;
                }
                string dst = Path.Combine(InstallDir, entry.Name);
                entry.ExtractToFile(dst, true);
            }
        }

        // Copy self as uninstaller
        string? selfExe = Environment.ProcessPath;
        string uninstExe = Path.Combine(InstallDir, "WatchKeyUninstall.exe");
        if (!string.IsNullOrEmpty(selfExe) && File.Exists(selfExe) &&
            !selfExe.Equals(uninstExe, StringComparison.OrdinalIgnoreCase))
        {
            File.Copy(selfExe, uninstExe, true);
        }

        // Write default config.ini if absent
        string cfgPath = Path.Combine(DataDir, "config.ini");
        if (!File.Exists(cfgPath))
        {
            File.WriteAllText(cfgPath,
                "[WatchKey]\r\n" +
                "watch_bt_addr=04:24:05:2A:E6:AC\r\n" +
                "near_rssi=-62\r\n" +
                "preconnect_rssi=-72\r\n" +
                "far_rssi=-80\r\n" +
                "near_samples=2\r\n" +
                "far_samples=4\r\n" +
                "far_timeout_sec=10\r\n" +
                "lock_grace_sec=3\r\n" +
                "post_lock_cooldown_sec=5\r\n" +
                "retry_cooldown_sec=3\r\n" +
                "grant_ttl_sec=15\r\n" +
                "max_rtt_ms=2000\r\n" +
                "auto_lock=0\r\n" +
                "auto_submit=1\r\n" +
                "id_pub_path=C:\\ProgramData\\WatchKey\\watchkey_public_key.der\r\n" +
                "vault_path=C:\\ProgramData\\WatchKey\\vault.bin\r\n",
                Encoding.ASCII);
        }

        if (doSvc)
        {
            Report(65, "正在注册并启动 Session 0 后台服务...");
            string svcExe = Path.Combine(InstallDir, "WatchKeyService.exe");
            RunHidden("sc.exe", $"create {ServiceName} binPath= \"\\\"{svcExe}\\\"\" start= auto obj= LocalSystem DisplayName= \"WatchKey Native Bluetooth Auth Service\"");
            RunHidden("sc.exe", $"failure {ServiceName} reset= 86400 actions= restart/3000/restart/5000/restart/10000");
            RunHidden("sc.exe", $"start {ServiceName}");
        }

        if (doCp)
        {
            Report(78, "正在注册 Windows 锁屏解锁组件 (Credential Provider)...");
            string dllPath = Path.Combine(InstallDir, "WatchKeyCredentialProvider.dll");
            using (var k = Registry.LocalMachine.CreateSubKey($@"SOFTWARE\Classes\CLSID\{ProviderClsid}"))
                k.SetValue("", "WatchKey Bluetooth Credential Provider");
            using (var k = Registry.LocalMachine.CreateSubKey($@"SOFTWARE\Classes\CLSID\{ProviderClsid}\InprocServer32"))
            {
                k.SetValue("", dllPath);
                k.SetValue("ThreadingModel", "Apartment");
            }
            using (var k = Registry.LocalMachine.CreateSubKey($@"SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\{ProviderClsid}"))
                k.SetValue("", "WatchKey Bluetooth Credential Provider");
        }

        Report(88, "正在写入控制面板卸载信息与快捷方式...");
        string mgrExe = Path.Combine(InstallDir, "WatchKeyManager.exe");
        using (var u = Registry.LocalMachine.CreateSubKey(UninstallRegPath))
        {
            u.SetValue("DisplayName", "WatchKey for Windows");
            u.SetValue("DisplayVersion", "1.0.0");
            u.SetValue("Publisher", "WatchKey");
            u.SetValue("InstallLocation", InstallDir);
            u.SetValue("DisplayIcon", mgrExe);
            u.SetValue("UninstallString", $"\"{uninstExe}\" --uninstall");
            u.SetValue("NoModify", 1, RegistryValueKind.DWord);
            u.SetValue("NoRepair", 1, RegistryValueKind.DWord);
        }

        if (doStartMenu)
        {
            string smDir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.CommonPrograms), "WatchKey");
            Directory.CreateDirectory(smDir);
            CreateShortcut(Path.Combine(smDir, "WatchKey.lnk"), mgrExe, "WatchKey 蓝牙手表解锁控制面板");
            CreateShortcut(Path.Combine(smDir, "卸载 WatchKey.lnk"), uninstExe, "卸载 WatchKey for Windows", "--uninstall");
        }
        if (doDesktop)
        {
            string desk = Environment.GetFolderPath(Environment.SpecialFolder.CommonDesktopDirectory);
            CreateShortcut(Path.Combine(desk, "WatchKey.lnk"), mgrExe, "WatchKey 蓝牙手表解锁控制面板");
        }
        if (doAutoStart)
        {
            using var rk = Registry.CurrentUser.CreateSubKey(@"Software\Microsoft\Windows\CurrentVersion\Run");
            rk.SetValue("WatchKeyManager", $"\"{mgrExe}\" --minimized");
        }
    }

    private void PerformUninstall(bool purgeData)
    {
        Report(15, "正在移除 Credential Provider 注册表项...");
        try { Registry.LocalMachine.DeleteSubKeyTree($@"SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\{ProviderClsid}", false); } catch { }
        try { Registry.LocalMachine.DeleteSubKeyTree($@"SOFTWARE\Classes\CLSID\{ProviderClsid}", false); } catch { }

        Report(35, "正在停止控制面板与后台服务...");
        KillRunningManager();
        StopAndDeleteService(ServiceName);
        StopAndDeleteService("WatchKeyMockAuth");

        Report(55, "正在移除开机自启与快捷方式...");
        try
        {
            using var rk = Registry.CurrentUser.OpenSubKey(@"Software\Microsoft\Windows\CurrentVersion\Run", true);
            rk?.DeleteValue("WatchKeyManager", false);
        }
        catch { }

        try
        {
            string smDir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.CommonPrograms), "WatchKey");
            if (Directory.Exists(smDir)) Directory.Delete(smDir, true);
            string deskLnk = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.CommonDesktopDirectory), "WatchKey.lnk");
            if (File.Exists(deskLnk)) File.Delete(deskLnk);
        }
        catch { }

        Report(75, "正在移除控制面板卸载项...");
        try { Registry.LocalMachine.DeleteSubKeyTree(UninstallRegPath, false); } catch { }

        if (purgeData && Directory.Exists(DataDir))
        {
            try { Directory.Delete(DataDir, true); } catch { }
        }

        Report(90, "正在清理安装目录...");
        // Delete other files now and schedule self-cleanup after exit
        if (Directory.Exists(InstallDir))
        {
            foreach (var f in Directory.GetFiles(InstallDir))
            {
                try { File.Delete(f); } catch { }
            }
            Process.Start(new ProcessStartInfo("cmd.exe", $"/c timeout /t 2 /nobreak >nul & rmdir /s /q \"{InstallDir}\"")
            {
                CreateNoWindow = true,
                UseShellExecute = false
            });
        }
    }

    private static void KillRunningManager()
    {
        foreach (var p in Process.GetProcessesByName("WatchKeyManager"))
        {
            try { p.Kill(true); p.WaitForExit(2000); } catch { }
        }
    }

    private static void StopAndDeleteService(string name)
    {
        RunHidden("sc.exe", $"stop {name}");
        Thread.Sleep(500);
        RunHidden("sc.exe", $"delete {name}");
        Thread.Sleep(300);
    }

    private static void CreateShortcut(string lnkPath, string targetPath, string description, string args = "")
    {
        string ps = $"$s=(New-Object -COM WScript.Shell).CreateShortcut('{lnkPath.Replace("'", "''")}');" +
                    $"$s.TargetPath='{targetPath.Replace("'", "''")}';" +
                    $"$s.Arguments='{args.Replace("'", "''")}';" +
                    $"$s.WorkingDirectory='{Path.GetDirectoryName(targetPath)!.Replace("'", "''")}';" +
                    $"$s.Description='{description.Replace("'", "''")}';$s.Save()";
        RunHidden("powershell.exe", $"-NoProfile -ExecutionPolicy Bypass -Command \"{ps}\"");
    }

    private static void RunHidden(string file, string args)
    {
        using var p = new Process();
        p.StartInfo = new ProcessStartInfo
        {
            FileName = file,
            Arguments = args,
            UseShellExecute = false,
            CreateNoWindow = true
        };
        p.Start();
        p.WaitForExit(15000);
    }
}
