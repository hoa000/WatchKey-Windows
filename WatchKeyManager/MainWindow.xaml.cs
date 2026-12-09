using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Windows;
using System.Windows.Interop;
using System.Windows.Media;
using System.Windows.Threading;
using Color = System.Windows.Media.Color;
using Forms = System.Windows.Forms;

namespace WatchKeyManager;

public partial class MainWindow : Window
{
    private readonly DispatcherTimer _pollTimer;
    private readonly Forms.NotifyIcon _trayIcon;
    private readonly Forms.ToolStripMenuItem _trayAutoLockItem;
    private WatchKeyConfig _cfg = new();
    private bool _loadingUi = true;
    private bool _reallyExit;

    public MainWindow(bool startMinimized)
    {
        InitializeComponent();

        TxtVaultUser.Text = Environment.UserName;
        LoadConfigToUi();
        ChkAutoStart.IsChecked = WatchKeyBackend.IsAutoStartEnabled();

        // System Tray
        _trayIcon = new Forms.NotifyIcon
        {
            Text = "WatchKey for Windows",
            Icon = WatchKeyBackend.CreateWatchTrayIcon(false),
            Visible = true
        };
        var menu = new Forms.ContextMenuStrip();
        menu.Items.Add("打开 WatchKey 面板", null, (_, _) => ShowMainWindow());
        menu.Items.Add(new Forms.ToolStripSeparator());
        _trayAutoLockItem = new Forms.ToolStripMenuItem("离开自动锁屏") { CheckOnClick = true, Checked = _cfg.AutoLock };
        _trayAutoLockItem.Click += (_, _) =>
        {
            _cfg.AutoLock = _trayAutoLockItem.Checked;
            ChkQuickAutoLock.IsChecked = _cfg.AutoLock;
            SaveConfigAndRestartSilent("已切换离开自动锁屏");
        };
        menu.Items.Add(_trayAutoLockItem);
        menu.Items.Add("重启后台服务", null, (_, _) => Task.Run(() => WatchKeyBackend.ControlService("restart")));
        menu.Items.Add(new Forms.ToolStripSeparator());
        menu.Items.Add("退出控制面板", null, (_, _) =>
        {
            _reallyExit = true;
            _trayIcon.Visible = false;
            _trayIcon.Dispose();
            System.Windows.Application.Current.Shutdown();
        });
        _trayIcon.ContextMenuStrip = menu;
        _trayIcon.DoubleClick += (_, _) => ShowMainWindow();

        SourceInitialized += (_, _) =>
        {
            var hwnd = new WindowInteropHelper(this).Handle;
            WatchKeyBackend.ApplyWin11Styling(hwnd, true);
        };

        _pollTimer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(1) };
        _pollTimer.Tick += (_, _) => RefreshLiveState();
        _pollTimer.Start();
        RefreshLiveState();
        RefreshLogs();

        if (startMinimized)
        {
            Hide();
        }
    }

    private void ShowMainWindow()
    {
        Show();
        WindowState = WindowState.Normal;
        Activate();
    }

    protected override void OnClosing(CancelEventArgs e)
    {
        if (!_reallyExit)
        {
            e.Cancel = true;
            Hide();
            return;
        }
        _pollTimer.Stop();
        _trayIcon.Visible = false;
        _trayIcon.Dispose();
        base.OnClosing(e);
    }

    private void ShowToast(string message, bool isError = false)
    {
        ToastText.Text = message;
        ToastBar.Background = new SolidColorBrush(isError ? Color.FromRgb(76, 29, 36) : Color.FromRgb(29, 53, 43));
        ToastBar.BorderBrush = new SolidColorBrush(isError ? Color.FromRgb(127, 45, 56) : Color.FromRgb(46, 107, 82));
        ToastText.Foreground = new SolidColorBrush(isError ? Color.FromRgb(252, 165, 165) : Color.FromRgb(167, 243, 208));
        ToastBar.Visibility = Visibility.Visible;
    }

    private void LoadConfigToUi()
    {
        _loadingUi = true;
        _cfg = WatchKeyBackend.LoadConfig();

        TxtBtAddr.Text = _cfg.WatchBtAddr;
        SldNearRssi.Value = _cfg.NearRssi;
        SldPreRssi.Value = _cfg.PreconnectRssi;
        SldFarRssi.Value = _cfg.FarRssi;
        SldNearSamples.Value = _cfg.NearSamples;
        SldFarSamples.Value = _cfg.FarSamples;
        SldFarTimeout.Value = _cfg.FarTimeoutSec;
        SldLockGrace.Value = _cfg.LockGraceSec;
        SldPostLock.Value = _cfg.PostLockCooldownSec;
        SldRetryCooldown.Value = _cfg.RetryCooldownSec;
        SldGrantTtl.Value = _cfg.GrantTtlSec;
        SldMaxRtt.Value = _cfg.MaxRttMs;
        ChkQuickAutoLock.IsChecked = _cfg.AutoLock;
        ChkQuickAutoSubmit.IsChecked = _cfg.AutoSubmit;

        UpdateSliderLabels();
        _loadingUi = false;
    }

    private void UpdateSliderLabels()
    {
        if (ValMaxRtt == null || SldMaxRtt == null || LblThresholdSummary == null) return;
        ValNearRssi.Text = $"{(int)SldNearRssi.Value} dBm";
        ValPreRssi.Text = $"{(int)SldPreRssi.Value} dBm";
        ValFarRssi.Text = $"{(int)SldFarRssi.Value} dBm";
        ValPostLock.Text = $"{(int)SldPostLock.Value} s";
        ValLockGrace.Text = $"{(int)SldLockGrace.Value} s";
        ValNearSamples.Text = $"{(int)SldNearSamples.Value} 次";
        ValFarSamples.Text = $"{(int)SldFarSamples.Value} 次";
        ValFarTimeout.Text = $"{(int)SldFarTimeout.Value} s";
        ValRetryCooldown.Text = $"{(int)SldRetryCooldown.Value} s";
        ValGrantTtl.Text = $"{(int)SldGrantTtl.Value} s";
        ValMaxRtt.Text = $"{(int)SldMaxRtt.Value} ms";
        LblThresholdSummary.Text = $"远离 {(int)SldFarRssi.Value} | 预建连 {(int)SldPreRssi.Value} | 靠近 {(int)SldNearRssi.Value}";
    }

    private void CollectUiToConfig()
    {
        _cfg.WatchBtAddr = TxtBtAddr.Text.Trim();
        _cfg.NearRssi = (int)SldNearRssi.Value;
        _cfg.PreconnectRssi = (int)SldPreRssi.Value;
        _cfg.FarRssi = (int)SldFarRssi.Value;
        _cfg.NearSamples = (int)SldNearSamples.Value;
        _cfg.FarSamples = (int)SldFarSamples.Value;
        _cfg.FarTimeoutSec = (int)SldFarTimeout.Value;
        _cfg.LockGraceSec = (int)SldLockGrace.Value;
        _cfg.PostLockCooldownSec = (int)SldPostLock.Value;
        _cfg.RetryCooldownSec = (int)SldRetryCooldown.Value;
        _cfg.GrantTtlSec = (int)SldGrantTtl.Value;
        _cfg.MaxRttMs = (int)SldMaxRtt.Value;
        _cfg.AutoLock = ChkQuickAutoLock.IsChecked == true;
        _cfg.AutoSubmit = ChkQuickAutoSubmit.IsChecked == true;
    }

    private void RefreshLiveState()
    {
        var (exists, status) = WatchKeyBackend.GetServiceState();
        bool running = status == "运行中";
        LblSvcStatus.Text = status;
        LblSvcStatus.Foreground = new SolidColorBrush(running ? Color.FromRgb(52, 211, 153) : Color.FromRgb(248, 113, 113));
        SideSvcText.Text = $"服务：{status}";
        SideDot.Fill = new SolidColorBrush(running ? Color.FromRgb(52, 211, 153) : Color.FromRgb(248, 113, 113));

        bool cpReg = WatchKeyBackend.IsCredentialProviderRegistered();
        LblCpStatus.Text = cpReg ? "已注册" : "未注册";
        LblCpStatus.Foreground = new SolidColorBrush(cpReg ? Color.FromRgb(52, 211, 153) : Color.FromRgb(251, 191, 36));

        var live = WatchKeyBackend.ReadLiveStatus();
        if (live != null && running)
        {
            LblSvcDetail.Text = $"PID {live.Pid} · Session {live.SessionId} · 更新于 {live.UpdatedAt}";
            if (live.LastSeenAgeMs >= 0 && live.LastSeenAgeMs < 15000 && live.SmoothedRssi > -120)
            {
                LblLiveRssi.Text = $"{live.SmoothedRssi} dBm";
                LblLiveSeen.Text = $"原始 {live.RawRssi} dBm · {live.LastSeenAgeMs / 1000.0:F1}s 前";
                SideRssiText.Text = $"手表 RSSI: {live.SmoothedRssi} dBm";
                BarRssi.Value = Math.Clamp(live.SmoothedRssi, -100, -30);

                if (live.SmoothedRssi >= _cfg.NearRssi)
                {
                    LblSignalZone.Text = "近距区（可触发解锁）";
                    LblSignalZone.Foreground = new SolidColorBrush(Color.FromRgb(52, 211, 153));
                }
                else if (live.SmoothedRssi <= _cfg.FarRssi)
                {
                    LblSignalZone.Text = "远离区";
                    LblSignalZone.Foreground = new SolidColorBrush(Color.FromRgb(251, 191, 36));
                }
                else
                {
                    LblSignalZone.Text = "过渡区";
                    LblSignalZone.Foreground = new SolidColorBrush(Color.FromRgb(76, 194, 255));
                }
                _trayIcon.Text = $"WatchKey · 运行中 ({live.SmoothedRssi} dBm)";
            }
            else
            {
                LblLiveRssi.Text = "-- dBm";
                LblLiveSeen.Text = live.BleStatus == 4 ? "BLE 适配器不可用" : "未检测到手表广播";
                SideRssiText.Text = "手表未在附近";
                BarRssi.Value = -100;
                LblSignalZone.Text = "未检测到手表";
                LblSignalZone.Foreground = new SolidColorBrush(Color.FromRgb(156, 163, 175));
            }
            LblLastRtt.Text = live.LastUnwrapRttMs > 0 ? $"最近解包 RTT: {live.LastUnwrapRttMs} ms" : "最近解包 RTT: --";
        }
        else
        {
            LblSvcDetail.Text = exists ? "服务已停止" : "尚未安装后台服务";
            LblLiveRssi.Text = "-- dBm";
            LblLiveSeen.Text = "后台服务未运行";
            SideRssiText.Text = "RSSI: -- dBm";
            BarRssi.Value = -100;
        }

        // Update vault file summary
        bool hasId = File.Exists(WatchKeyBackend.IdPubPath);
        bool hasVp = File.Exists(WatchKeyBackend.VaultPubPath);
        bool hasVault = File.Exists(WatchKeyBackend.VaultPath);
        LblVaultFiles.Text =
            $"身份公钥: {(hasId ? "已就绪" : "缺失")}   |   " +
            $"手表 RSA-2048 公钥: {(hasVp ? "已验签" : "未拉取")}   |   " +
            $"密码保险库 (vault.bin): {(hasVault ? "已封存" : "未封存")}";
    }

    private void RefreshLogs()
    {
        if (TxtLogs == null) return;
        string path = TabCpLog.IsChecked == true ? WatchKeyBackend.CpLogPath : WatchKeyBackend.ServiceLogPath;
        TxtLogs.Text = WatchKeyBackend.ReadLogTail(path, 150);
        TxtLogs.ScrollToEnd();
    }

    private void Nav_Checked(object sender, RoutedEventArgs e)
    {
        if (PageOverview == null) return;
        PageOverview.Visibility = NavOverview.IsChecked == true ? Visibility.Visible : Visibility.Collapsed;
        PageTuning.Visibility = NavTuning.IsChecked == true ? Visibility.Visible : Visibility.Collapsed;
        PageVault.Visibility = NavVault.IsChecked == true ? Visibility.Visible : Visibility.Collapsed;
        PageLogs.Visibility = NavLogs.IsChecked == true ? Visibility.Visible : Visibility.Collapsed;
        if (NavLogs.IsChecked == true) RefreshLogs();
    }

    private void Slider_Changed(object sender, RoutedPropertyChangedEventArgs<double> e)
    {
        if (!_loadingUi && ValNearRssi != null) UpdateSliderLabels();
    }

    private void SaveConfigAndRestartSilent(string okMsg)
    {
        try
        {
            WatchKeyBackend.SaveConfig(_cfg);
            _trayAutoLockItem.Checked = _cfg.AutoLock;
            Task.Run(() =>
            {
                var (rc, output) = WatchKeyBackend.ControlService("restart");
                Dispatcher.Invoke(() =>
                {
                    ShowToast(rc == 0 ? $"{okMsg}，后台服务已重启生效。" : $"{okMsg}（服务重启返回 {rc}：{output}）", rc != 0);
                    RefreshLiveState();
                });
            });
        }
        catch (Exception ex)
        {
            ShowToast($"保存配置失败：{ex.Message}", true);
        }
    }

    private void QuickToggle_Click(object sender, RoutedEventArgs e)
    {
        if (_loadingUi) return;
        CollectUiToConfig();
        SaveConfigAndRestartSilent("快捷开关已保存");
    }

    private void ChkAutoStart_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            WatchKeyBackend.SetAutoStart(ChkAutoStart.IsChecked == true);
            ShowToast(ChkAutoStart.IsChecked == true ? "已开启开机托盘自启。" : "已关闭开机托盘自启。");
        }
        catch (Exception ex)
        {
            ShowToast($"设置开机自启失败：{ex.Message}", true);
        }
    }

    private void BtnSaveConfig_Click(object sender, RoutedEventArgs e)
    {
        CollectUiToConfig();
        SaveConfigAndRestartSilent("参数配置已写入 config.ini");
    }

    private void BtnResetDefaults_Click(object sender, RoutedEventArgs e)
    {
        _loadingUi = true;
        var def = new WatchKeyConfig { WatchBtAddr = _cfg.WatchBtAddr };
        SldNearRssi.Value = def.NearRssi;
        SldPreRssi.Value = def.PreconnectRssi;
        SldFarRssi.Value = def.FarRssi;
        SldNearSamples.Value = def.NearSamples;
        SldFarSamples.Value = def.FarSamples;
        SldFarTimeout.Value = def.FarTimeoutSec;
        SldLockGrace.Value = def.LockGraceSec;
        SldPostLock.Value = def.PostLockCooldownSec;
        SldRetryCooldown.Value = def.RetryCooldownSec;
        SldGrantTtl.Value = def.GrantTtlSec;
        SldMaxRtt.Value = def.MaxRttMs;
        UpdateSliderLabels();
        _loadingUi = false;
        ShowToast("已恢复推荐默认值（点击「保存并重启服务」后生效）。");
    }

    private async void BtnStartSvc_Click(object sender, RoutedEventArgs e) => await RunServiceActionAsync("start", "启动服务");
    private async void BtnRestartSvc_Click(object sender, RoutedEventArgs e) => await RunServiceActionAsync("restart", "重启服务");
    private async void BtnStopSvc_Click(object sender, RoutedEventArgs e) => await RunServiceActionAsync("stop", "停止服务");

    private async Task RunServiceActionAsync(string action, string label)
    {
        var (rc, outStr) = await Task.Run(() => WatchKeyBackend.ControlService(action));
        ShowToast(rc == 0 ? $"{label}成功。" : $"{label}失败 ({rc})：{outStr}", rc != 0);
        RefreshLiveState();
    }

    private async void BtnEnroll_Click(object sender, RoutedEventArgs e)
    {
        string addr = TxtBtAddr.Text.Trim();
        TxtVaultOutput.Text = "正在通过经典蓝牙 RFCOMM 拉取并验签手表 RSA-2048 公钥...\n";
        var (rc, stdout, stderr) = await Task.Run(() => WatchKeyBackend.RunVaultCli($"enroll --addr {addr}"));
        TxtVaultOutput.Text += $"{stdout}\n{stderr}".Trim();
        ShowToast(rc == 0 ? "手表保险库公钥拉取并验签成功！" : "拉取手表公钥失败，请确认手表在腕且已解锁。", rc != 0);
        RefreshLiveState();
    }

    private async void BtnSealVault_Click(object sender, RoutedEventArgs e)
    {
        string user = TxtVaultUser.Text.Trim();
        string pw = PwdVaultPassword.Password;
        if (string.IsNullOrEmpty(user) || string.IsNullOrEmpty(pw))
        {
            ShowToast("请输入本地用户名和 Windows 登录密码。", true);
            return;
        }
        PwdVaultPassword.Clear();
        TxtVaultOutput.Text = $"正在为用户 {user} 生成信封加密保险库...\n";
        var (rc, stdout, stderr) = await Task.Run(() => WatchKeyBackend.RunVaultCli($"seal --username \"{user}\"", pw));
        pw = string.Empty;
        TxtVaultOutput.Text += $"{stdout}\n{stderr}".Trim();
        ShowToast(rc == 0 ? "密码已安全封存到 C:\\ProgramData\\WatchKey\\vault.bin！" : "封存失败，请先拉取手表保险库公钥。", rc != 0);
        RefreshLiveState();
    }

    private async void BtnUnwrapTest_Click(object sender, RoutedEventArgs e)
    {
        string addr = TxtBtAddr.Text.Trim();
        TxtVaultOutput.Text = "正在向手表发起 RFCOMM 解包测试...\n";
        var (rc, stdout, stderr) = await Task.Run(() => WatchKeyBackend.RunVaultCli($"unwrap-test --addr {addr}"));
        TxtVaultOutput.Text += $"{stdout}\n{stderr}".Trim();
        ShowToast(rc == 0 ? "真手表解包测试通过！" : "解包测试失败，请确认手表在腕/已解锁且已封存保险库。", rc != 0);
    }

    private void BtnRegCp_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            WatchKeyBackend.RegisterCredentialProvider();
            ShowToast("已注册 WatchKeyCredentialProvider.dll。");
            RefreshLiveState();
        }
        catch (Exception ex)
        {
            ShowToast($"注册失败：{ex.Message}", true);
        }
    }

    private void BtnUnregCp_Click(object sender, RoutedEventArgs e)
    {
        WatchKeyBackend.UnregisterCredentialProvider();
        ShowToast("已卸载 WatchKey Credential Provider 注册表项（不影响系统自带登录方式）。");
        RefreshLiveState();
    }

    private void BtnOpenDataDir_Click(object sender, RoutedEventArgs e)
    {
        Directory.CreateDirectory(WatchKeyBackend.DataDir);
        Process.Start(new ProcessStartInfo("explorer.exe", WatchKeyBackend.DataDir) { UseShellExecute = true });
    }

    private void BtnRefreshLogs_Click(object sender, RoutedEventArgs e) => RefreshLogs();
    private void LogTab_Changed(object sender, RoutedEventArgs e) => RefreshLogs();
}
