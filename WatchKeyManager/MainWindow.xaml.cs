using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Threading;
using Wpf.Ui;
using Wpf.Ui.Appearance;
using Wpf.Ui.Controls;
using Color = System.Windows.Media.Color;
using Forms = System.Windows.Forms;

namespace WatchKeyManager;

public partial class MainWindow : FluentWindow
{
    private readonly DispatcherTimer _pollTimer;
    private readonly Forms.NotifyIcon _trayIcon;
    private readonly Forms.ToolStripMenuItem _trayAutoLockItem;
    private readonly SnackbarService _snackbarService;
    private readonly ContentDialogService _dialogService;

    private WatchKeyConfig _cfg = new();
    private WatchKeyLiveStatus? _lastLive;
    private bool _loadingUi = true;
    private bool _reallyExit;
    private bool _lastTrayConnected;

    public MainWindow(bool startMinimized)
    {
        InitializeComponent();

        _snackbarService = new SnackbarService();
        _snackbarService.SetSnackbarPresenter(RootSnackbar);
        _dialogService = new ContentDialogService();
        _dialogService.SetDialogHost(RootContentDialog);

        LoadConfigToUi();
        TglAutoStart.IsChecked = WatchKeyBackend.IsAutoStartEnabled();
        TglCpReg.IsChecked = WatchKeyBackend.IsCredentialProviderRegistered();

        // System Tray (monochrome transparent single-line icon)
        _trayIcon = new Forms.NotifyIcon
        {
            Text = "WatchKey for Windows",
            Icon = WatchKeyBackend.CreateWatchTrayIcon(false),
            Visible = true
        };
        var menu = new Forms.ContextMenuStrip();
        menu.Items.Add("打开 WatchKey 设置", null, (_, _) => ShowMainWindow());
        menu.Items.Add(new Forms.ToolStripSeparator());
        _trayAutoLockItem = new Forms.ToolStripMenuItem("离开自动锁屏") { CheckOnClick = true, Checked = _cfg.AutoLock };
        _trayAutoLockItem.Click += (_, _) =>
        {
            _cfg.AutoLock = _trayAutoLockItem.Checked;
            _loadingUi = true;
            TglAutoLock.IsChecked = _cfg.AutoLock;
            _loadingUi = false;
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

    private void Notify(string title, string message, ControlAppearance appearance = ControlAppearance.Success)
    {
        var icon = appearance == ControlAppearance.Danger
            ? SymbolRegular.ErrorCircle24
            : SymbolRegular.CheckmarkCircle24;
        _snackbarService.Show(title, message, appearance, new SymbolIcon(icon), TimeSpan.FromSeconds(2.5));
    }

    private void LoadConfigToUi()
    {
        _loadingUi = true;
        _cfg = WatchKeyBackend.LoadConfig();

        TglAutoLock.IsChecked = _cfg.AutoLock;
        TglAutoSubmit.IsChecked = _cfg.AutoSubmit;
        NumHomePostLock.Value = _cfg.PostLockCooldownSec;

        SldNear.Value = _cfg.NearRssi;
        NumNear.Value = _cfg.NearRssi;
        SldPre.Value = _cfg.PreconnectRssi;
        NumPre.Value = _cfg.PreconnectRssi;
        SldFar.Value = _cfg.FarRssi;
        NumFar.Value = _cfg.FarRssi;

        TxtBtAddr.Text = _cfg.WatchBtAddr;
        NumNearSamples.Value = _cfg.NearSamples;
        NumFarSamples.Value = _cfg.FarSamples;
        NumLockGrace.Value = _cfg.LockGraceSec;
        NumFarTimeout.Value = _cfg.FarTimeoutSec;
        NumRetryCooldown.Value = _cfg.RetryCooldownSec;
        NumGrantTtl.Value = _cfg.GrantTtlSec;
        NumMaxRtt.Value = _cfg.MaxRttMs;

        UpdatePresetHighlight();
        PendingBar.Visibility = Visibility.Collapsed;
        _loadingUi = false;
    }

    private void UpdatePresetHighlight()
    {
        int n = (int)Math.Round(SldNear.Value);
        int f = (int)Math.Round(SldFar.Value);
        BtnPresetTight.Appearance = (n == -54 && f == -72) ? ControlAppearance.Primary : ControlAppearance.Secondary;
        BtnPresetBalanced.Appearance = (n == -62 && f == -80) ? ControlAppearance.Primary : ControlAppearance.Secondary;
        BtnPresetRelaxed.Appearance = (n == -70 && f == -86) ? ControlAppearance.Primary : ControlAppearance.Secondary;
    }

    private void CollectDistanceAndAdvancedToConfig()
    {
        _cfg.NearRssi = (int)Math.Round(SldNear.Value);
        _cfg.PreconnectRssi = (int)Math.Round(SldPre.Value);
        _cfg.FarRssi = (int)Math.Round(SldFar.Value);
        _cfg.WatchBtAddr = TxtBtAddr.Text.Trim();
        _cfg.NearSamples = (int)(NumNearSamples.Value ?? 2);
        _cfg.FarSamples = (int)(NumFarSamples.Value ?? 4);
        _cfg.LockGraceSec = (int)(NumLockGrace.Value ?? 3);
        _cfg.FarTimeoutSec = (int)(NumFarTimeout.Value ?? 10);
        _cfg.RetryCooldownSec = (int)(NumRetryCooldown.Value ?? 3);
        _cfg.GrantTtlSec = (int)(NumGrantTtl.Value ?? 15);
        _cfg.MaxRttMs = (int)(NumMaxRtt.Value ?? 2000);
        _cfg.PostLockCooldownSec = (int)(NumHomePostLock.Value ?? 5);
        _cfg.AutoLock = TglAutoLock.IsChecked == true;
        _cfg.AutoSubmit = TglAutoSubmit.IsChecked == true;
    }

    private void UpdateSignalBars(int rssi, bool active)
    {
        var onBrush = new SolidColorBrush(Color.FromRgb(0, 120, 212));
        var offBrush = new SolidColorBrush(Color.FromRgb(203, 213, 225));
        int level = !active ? 0 : rssi >= -55 ? 4 : rssi >= -68 ? 3 : rssi >= -80 ? 2 : 1;

        SigBar1.Background = level >= 1 ? onBrush : offBrush;
        SigBar2.Background = level >= 2 ? onBrush : offBrush;
        SigBar3.Background = level >= 3 ? onBrush : offBrush;
        SigBar4.Background = level >= 4 ? onBrush : offBrush;
    }

    private void RefreshLiveState()
    {
        var (exists, status) = WatchKeyBackend.GetServiceState();
        bool running = status == "运行中";

        LblSvcBadge.Text = running ? "服务运行中" : status;
        BadgeSvc.Background = new SolidColorBrush(running ? Color.FromRgb(230, 244, 234) : Color.FromRgb(253, 236, 234));
        LblSvcBadge.Foreground = new SolidColorBrush(running ? Color.FromRgb(19, 115, 51) : Color.FromRgb(197, 34, 31));
        SideStatusLine.Text = running ? "Session 0 服务运行中" : $"服务：{status}";
        BtnToggleSvc.Content = running ? "停止" : "启动";

        var live = WatchKeyBackend.ReadLiveStatus();
        _lastLive = live;

        bool watchSeen = false;
        if (live != null && running)
        {
            LblHeroSub.Text = $"PID {live.Pid} · 会话 {live.SessionId} · 阈值 {_cfg.NearRssi} / {_cfg.FarRssi} dBm";
            if (live.LastSeenAgeMs >= 0 && live.LastSeenAgeMs < 15000 && live.SmoothedRssi > -120)
            {
                watchSeen = true;
                LblHeroRssi.Text = $"实时信号：{live.SmoothedRssi} dBm（原始 {live.RawRssi} dBm）";
                SideRssiValue.Text = $"{live.SmoothedRssi} dBm";
                BarHeroRssi.Value = Math.Clamp(live.SmoothedRssi, -100, -30);

                string zone = live.SmoothedRssi >= _cfg.NearRssi
                    ? "近距区 · 可触发解锁"
                    : live.SmoothedRssi <= _cfg.FarRssi ? "远离区" : "过渡区";
                LblHeroZone.Text = zone;
                SideZoneText.Text = zone;
                LblCalibLive.Text = $"当前平滑信号：{live.SmoothedRssi} dBm（原始 {live.RawRssi} dBm）— 位于理想位置后点击右侧校准";
                _trayIcon.Text = $"WatchKey · 运行中 ({live.SmoothedRssi} dBm)";
            }
            else
            {
                LblHeroRssi.Text = "实时信号：-- dBm";
                LblHeroZone.Text = live.BleStatus == 4 ? "蓝牙适配器不可用" : "未检测到手表广播";
                SideRssiValue.Text = "-- dBm";
                SideZoneText.Text = "手表未在附近";
                BarHeroRssi.Value = -100;
                LblCalibLive.Text = "当前未检测到手表广播，请保持手表开启广播并靠近电脑";
            }
            LblHeroRtt.Text = live.LastUnwrapRttMs > 0 ? $"最近解包：{live.LastUnwrapRttMs} ms" : "最近解包：--";
        }
        else
        {
            LblHeroSub.Text = exists ? "后台服务已停止，点击右侧「启动」恢复" : "后台服务尚未安装";
            LblHeroRssi.Text = "实时信号：-- dBm";
            LblHeroZone.Text = "服务未运行";
            SideRssiValue.Text = "-- dBm";
            SideZoneText.Text = "服务未运行";
            BarHeroRssi.Value = -100;
        }

        UpdateSignalBars(live?.SmoothedRssi ?? -127, watchSeen);

        if (watchSeen != _lastTrayConnected)
        {
            _lastTrayConnected = watchSeen;
            var oldIcon = _trayIcon.Icon;
            _trayIcon.Icon = WatchKeyBackend.CreateWatchTrayIcon(watchSeen);
            oldIcon?.Dispose();
        }

        // Security page status
        bool hasId = File.Exists(WatchKeyBackend.IdPubPath);
        bool hasVp = File.Exists(WatchKeyBackend.VaultPubPath);
        bool hasVault = File.Exists(WatchKeyBackend.VaultPath);
        LblSecVaultState.Text = $"身份公钥：{(hasId ? "已就绪" : "缺失")}  ·  手表 RSA 公钥：{(hasVp ? "已验签" : "未拉取")}  ·  密码保险库：{(hasVault ? "已封存" : "未封存")}";
    }

    private void RefreshLogs()
    {
        if (TxtLogs == null) return;
        string path = TabCpLog.IsChecked == true ? WatchKeyBackend.CpLogPath : WatchKeyBackend.ServiceLogPath;
        TxtLogs.Text = WatchKeyBackend.ReadLogTail(path, 150);
        TxtLogs.ScrollToEnd();
    }

    private void Nav_Click(object sender, RoutedEventArgs e)
    {
        if (sender is not Wpf.Ui.Controls.Button btn) return;
        string tag = btn.Tag?.ToString() ?? "Home";

        NavHome.Appearance = tag == "Home" ? ControlAppearance.Secondary : ControlAppearance.Transparent;
        NavDistance.Appearance = tag == "Distance" ? ControlAppearance.Secondary : ControlAppearance.Transparent;
        NavSecurity.Appearance = tag == "Security" ? ControlAppearance.Secondary : ControlAppearance.Transparent;

        PageHome.Visibility = tag == "Home" ? Visibility.Visible : Visibility.Collapsed;
        PageDistance.Visibility = tag == "Distance" ? Visibility.Visible : Visibility.Collapsed;
        PageSecurity.Visibility = tag == "Security" ? Visibility.Visible : Visibility.Collapsed;

        if (tag == "Security") RefreshLogs();
    }

    private void SaveConfigAndRestartSilent(string title)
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
                    if (rc == 0) Notify(title, "配置已保存，后台服务已平滑重启生效。");
                    else Notify(title, $"配置已保存，但服务重启返回 {rc}：{output}", ControlAppearance.Danger);
                    RefreshLiveState();
                });
            });
        }
        catch (Exception ex)
        {
            Notify("保存失败", ex.Message, ControlAppearance.Danger);
        }
    }

    private void ImmediateToggle_Click(object sender, RoutedEventArgs e)
    {
        if (_loadingUi) return;
        _cfg.AutoLock = TglAutoLock.IsChecked == true;
        _cfg.AutoSubmit = TglAutoSubmit.IsChecked == true;
        SaveConfigAndRestartSilent("已更新设置");
    }

    private void HomePostLock_ValueChanged(object sender, RoutedEventArgs args)
    {
        if (_loadingUi || sender is not NumberBox nb || nb.Value == null) return;
        _cfg.PostLockCooldownSec = (int)Math.Round(nb.Value.Value);
        SaveConfigAndRestartSilent("冷却时间已更新");
    }

    private void TglAutoStart_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            bool enable = TglAutoStart.IsChecked == true;
            WatchKeyBackend.SetAutoStart(enable);
            Notify("开机自启", enable ? "已开启开机托盘自启。" : "已关闭开机托盘自启。");
        }
        catch (Exception ex)
        {
            Notify("操作失败", ex.Message, ControlAppearance.Danger);
        }
    }

    private void Preset_Click(object sender, RoutedEventArgs e)
    {
        if (sender is not Wpf.Ui.Controls.Button btn) return;
        string mode = btn.Tag?.ToString() ?? "Balanced";
        int near = -62, pre = -72, far = -80;
        if (mode == "Tight") { near = -54; pre = -64; far = -72; }
        else if (mode == "Relaxed") { near = -70; pre = -78; far = -86; }

        _loadingUi = true;
        SldNear.Value = near; NumNear.Value = near;
        SldPre.Value = pre; NumPre.Value = pre;
        SldFar.Value = far; NumFar.Value = far;
        UpdatePresetHighlight();
        PendingBar.Visibility = Visibility.Collapsed;
        _loadingUi = false;

        CollectDistanceAndAdvancedToConfig();
        SaveConfigAndRestartSilent($"已切换「{(mode == "Tight" ? "紧凑" : mode == "Relaxed" ? "宽松" : "平衡")}」预设");
    }

    private void BtnCalibNear_Click(object sender, RoutedEventArgs e)
    {
        if (_lastLive == null || _lastLive.LastSeenAgeMs < 0 || _lastLive.LastSeenAgeMs > 15000 || _lastLive.SmoothedRssi <= -120)
        {
            Notify("无法校准", "当前未检测到手表广播，请靠近电脑后再试。", ControlAppearance.Danger);
            return;
        }
        int near = Math.Clamp(_lastLive.SmoothedRssi - 6, -85, -35);
        int pre = Math.Clamp(near - 10, -90, -45);
        _loadingUi = true;
        SldNear.Value = near; NumNear.Value = near;
        SldPre.Value = pre; NumPre.Value = pre;
        UpdatePresetHighlight();
        _loadingUi = false;
        PendingBar.Visibility = Visibility.Visible;
        Notify("已填入靠近校准值", $"靠近阈值设为 {near} dBm，点击底部「应用更改」生效。");
    }

    private void BtnCalibFar_Click(object sender, RoutedEventArgs e)
    {
        if (_lastLive == null || _lastLive.LastSeenAgeMs < 0 || _lastLive.LastSeenAgeMs > 15000 || _lastLive.SmoothedRssi <= -120)
        {
            Notify("无法校准", "当前未检测到手表广播。", ControlAppearance.Danger);
            return;
        }
        int far = Math.Clamp(_lastLive.SmoothedRssi - 4, -98, -55);
        _loadingUi = true;
        SldFar.Value = far; NumFar.Value = far;
        UpdatePresetHighlight();
        _loadingUi = false;
        PendingBar.Visibility = Visibility.Visible;
        Notify("已填入远离校准值", $"远离阈值设为 {far} dBm，点击底部「应用更改」生效。");
    }

    private void DistanceSlider_Changed(object sender, RoutedPropertyChangedEventArgs<double> e)
    {
        if (_loadingUi || NumNear == null || NumPre == null || NumFar == null) return;
        _loadingUi = true;
        int v = (int)Math.Round(e.NewValue);
        if (sender == SldNear) NumNear.Value = v;
        else if (sender == SldPre) NumPre.Value = v;
        else if (sender == SldFar) NumFar.Value = v;
        UpdatePresetHighlight();
        _loadingUi = false;
        PendingBar.Visibility = Visibility.Visible;
    }

    private void DistanceNumber_Changed(object sender, RoutedEventArgs args)
    {
        if (_loadingUi || sender is not NumberBox nb || nb.Value == null) return;
        _loadingUi = true;
        int v = (int)Math.Round(nb.Value.Value);
        if (sender == NumNear) SldNear.Value = v;
        else if (sender == NumPre) SldPre.Value = v;
        else if (sender == NumFar) SldFar.Value = v;
        UpdatePresetHighlight();
        _loadingUi = false;
        PendingBar.Visibility = Visibility.Visible;
    }

    private void AdvancedField_Changed(object sender, TextChangedEventArgs e)
    {
        if (!_loadingUi) PendingBar.Visibility = Visibility.Visible;
    }

    private void AdvancedNum_Changed(object sender, RoutedEventArgs args)
    {
        if (!_loadingUi) PendingBar.Visibility = Visibility.Visible;
    }

    private void BtnDiscardPending_Click(object sender, RoutedEventArgs e) => LoadConfigToUi();

    private void BtnApplyPending_Click(object sender, RoutedEventArgs e)
    {
        CollectDistanceAndAdvancedToConfig();
        PendingBar.Visibility = Visibility.Collapsed;
        SaveConfigAndRestartSilent("参数已应用");
    }

    private async void BtnRestartSvc_Click(object sender, RoutedEventArgs e)
    {
        var (rc, outStr) = await Task.Run(() => WatchKeyBackend.ControlService("restart"));
        Notify(rc == 0 ? "重启成功" : "重启失败", rc == 0 ? "WatchKeyService 已重启。" : outStr, rc == 0 ? ControlAppearance.Success : ControlAppearance.Danger);
        RefreshLiveState();
    }

    private async void BtnToggleSvc_Click(object sender, RoutedEventArgs e)
    {
        var (_, status) = WatchKeyBackend.GetServiceState();
        string action = status == "运行中" ? "stop" : "start";
        var (rc, outStr) = await Task.Run(() => WatchKeyBackend.ControlService(action));
        Notify(rc == 0 ? "操作成功" : "操作失败", rc == 0 ? $"服务已{(action == "stop" ? "停止" : "启动")}。" : outStr, rc == 0 ? ControlAppearance.Success : ControlAppearance.Danger);
        RefreshLiveState();
    }

    private async void BtnUnwrapTest_Click(object sender, RoutedEventArgs e)
    {
        Notify("正在测试", "正在通过经典蓝牙 RFCOMM 请求手表解包...");
        string addr = _cfg.WatchBtAddr;
        var (rc, stdout, stderr) = await Task.Run(() => WatchKeyBackend.RunVaultCli($"unwrap-test --addr {addr}"));
        if (rc == 0) Notify("真手表解包通过", stdout);
        else Notify("解包测试失败", string.IsNullOrWhiteSpace(stderr) ? stdout : stderr, ControlAppearance.Danger);
    }

    private async void BtnEnroll_Click(object sender, RoutedEventArgs e)
    {
        Notify("正在拉取公钥", "请保持手表在腕并靠近电脑...");
        string addr = _cfg.WatchBtAddr;
        var (rc, stdout, stderr) = await Task.Run(() => WatchKeyBackend.RunVaultCli($"enroll --addr {addr}"));
        if (rc == 0) Notify("手表公钥验签成功", stdout);
        else Notify("拉取公钥失败", string.IsNullOrWhiteSpace(stderr) ? stdout : stderr, ControlAppearance.Danger);
        RefreshLiveState();
    }

    private async void BtnOpenSealDialog_Click(object sender, RoutedEventArgs e)
    {
        var userBox = new Wpf.Ui.Controls.TextBox { Text = Environment.UserName, Margin = new Thickness(0, 4, 0, 12) };
        var pwdBox = new Wpf.Ui.Controls.PasswordBox { Margin = new Thickness(0, 4, 0, 6) };
        var panel = new StackPanel { Width = 340 };
        panel.Children.Add(new System.Windows.Controls.TextBlock { Text = "本地 Windows 用户名", FontSize = 12, Opacity = 0.7 });
        panel.Children.Add(userBox);
        panel.Children.Add(new System.Windows.Controls.TextBlock { Text = "Windows 登录密码（仅内存加密封存，不落盘）", FontSize = 12, Opacity = 0.7 });
        panel.Children.Add(pwdBox);

        var dialog = new ContentDialog
        {
            Title = "更新密码保险库",
            Content = panel,
            PrimaryButtonText = "加密封存",
            CloseButtonText = "取消",
            DefaultButton = ContentDialogButton.Primary
        };

        var res = await _dialogService.ShowAsync(dialog, CancellationToken.None);
        if (res != ContentDialogResult.Primary) return;

        string user = userBox.Text.Trim();
        string pw = pwdBox.Password;
        pwdBox.Password = string.Empty;

        if (string.IsNullOrEmpty(user) || string.IsNullOrEmpty(pw))
        {
            Notify("输入不完整", "用户名和密码均不能为空。", ControlAppearance.Danger);
            return;
        }

        var (rc, stdout, stderr) = await Task.Run(() => WatchKeyBackend.RunVaultCli($"seal --username \"{user}\"", pw));
        pw = string.Empty;
        if (rc == 0) Notify("封存成功", $"已为 {user} 更新密码保险库。");
        else Notify("封存失败", string.IsNullOrWhiteSpace(stderr) ? stdout : stderr, ControlAppearance.Danger);
        RefreshLiveState();
    }

    private void TglCpReg_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            bool enable = TglCpReg.IsChecked == true;
            if (enable) WatchKeyBackend.RegisterCredentialProvider();
            else WatchKeyBackend.UnregisterCredentialProvider();
            Notify("锁屏组件", enable ? "已注册 WatchKeyCredentialProvider.dll。" : "已卸载锁屏组件注册表项（不影响系统自带 PIN/密码）。");
        }
        catch (Exception ex)
        {
            Notify("操作失败", ex.Message, ControlAppearance.Danger);
            TglCpReg.IsChecked = WatchKeyBackend.IsCredentialProviderRegistered();
        }
    }

    private void CmbTheme_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (CmbTheme == null || !IsLoaded) return;
        var theme = CmbTheme.SelectedIndex switch
        {
            1 => ApplicationTheme.Dark,
            2 => WatchKeyBackend.IsSystemDarkTheme() ? ApplicationTheme.Dark : ApplicationTheme.Light,
            _ => ApplicationTheme.Light
        };
        ApplicationThemeManager.Apply(theme, WindowBackdropType.Mica, true);
    }

    private void BtnOpenDataDir_Click(object sender, RoutedEventArgs e)
    {
        Directory.CreateDirectory(WatchKeyBackend.DataDir);
        Process.Start(new ProcessStartInfo("explorer.exe", WatchKeyBackend.DataDir) { UseShellExecute = true });
    }

    private void BtnRefreshLogs_Click(object sender, RoutedEventArgs e) => RefreshLogs();
    private void LogTab_Changed(object sender, RoutedEventArgs e) => RefreshLogs();
}
