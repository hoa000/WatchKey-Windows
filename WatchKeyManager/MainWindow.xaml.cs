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

        _trayIcon = new Forms.NotifyIcon
        {
            Text = "WatchKey",
            Icon = WatchKeyBackend.CreateWatchTrayIcon(false),
            Visible = true
        };
        var menu = new Forms.ContextMenuStrip();
        menu.Items.Add("打开 WatchKey", null, (_, _) => ShowMainWindow());
        menu.Items.Add(new Forms.ToolStripSeparator());
        _trayAutoLockItem = new Forms.ToolStripMenuItem("离开自动锁屏") { CheckOnClick = true, Checked = _cfg.AutoLock };
        _trayAutoLockItem.Click += (_, _) =>
        {
            _cfg.AutoLock = _trayAutoLockItem.Checked;
            _loadingUi = true;
            TglAutoLock.IsChecked = _cfg.AutoLock;
            _loadingUi = false;
            SaveConfigAndRestartSilent("已更新设置");
        };
        menu.Items.Add(_trayAutoLockItem);
        menu.Items.Add("重启服务", null, (_, _) => Task.Run(() => WatchKeyBackend.ControlService("restart")));
        menu.Items.Add(new Forms.ToolStripSeparator());
        menu.Items.Add("退出", null, (_, _) =>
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

    private string DescribeDistance(int rssi)
    {
        if (rssi >= _cfg.NearRssi) return "很近（满足解锁条件）";
        if (rssi <= _cfg.FarRssi) return "较远";
        return "适中";
    }

    private void RefreshLiveState()
    {
        var (exists, status) = WatchKeyBackend.GetServiceState();
        bool running = status == "运行中";

        LblSvcBadge.Text = running ? "运行正常" : (exists ? "已暂停" : "未安装");
        BadgeSvc.Background = new SolidColorBrush(running ? Color.FromRgb(230, 244, 234) : Color.FromRgb(253, 236, 234));
        LblSvcBadge.Foreground = new SolidColorBrush(running ? Color.FromRgb(19, 115, 51) : Color.FromRgb(197, 34, 31));
        SideStatusLine.Text = running ? "运行正常" : "已暂停";
        BtnToggleSvc.Content = running ? "暂停服务" : "启动服务";

        var live = WatchKeyBackend.ReadLiveStatus();
        _lastLive = live;

        bool watchSeen = false;
        if (live != null && running)
        {
            if (live.LastSeenAgeMs >= 0 && live.LastSeenAgeMs < 15000 && live.SmoothedRssi > -120)
            {
                watchSeen = true;
                string desc = DescribeDistance(live.SmoothedRssi);
                LblHeroSub.Text = $"已检测到手表 · 当前距离：{desc}";
                LblCalibLive.Text = $"当前手表距离：{desc} — 位于理想位置后点击右侧按钮";
                _trayIcon.Text = $"WatchKey · 手表{desc}";
            }
            else
            {
                LblHeroSub.Text = live.BleStatus == 4 ? "电脑蓝牙未开启" : "未检测到手表，请佩戴手表并靠近电脑";
                LblCalibLive.Text = "未检测到手表，请佩戴手表并靠近电脑后再校准";
                _trayIcon.Text = "WatchKey · 未检测到手表";
            }
        }
        else
        {
            LblHeroSub.Text = "后台解锁服务已暂停，可在「账户与系统 → 故障排查」中启动";
            LblCalibLive.Text = "后台服务未运行";
            _trayIcon.Text = "WatchKey · 已暂停";
        }

        UpdateSignalBars(live?.SmoothedRssi ?? -127, watchSeen);

        if (watchSeen != _lastTrayConnected)
        {
            _lastTrayConnected = watchSeen;
            var oldIcon = _trayIcon.Icon;
            _trayIcon.Icon = WatchKeyBackend.CreateWatchTrayIcon(watchSeen);
            oldIcon?.Dispose();
        }

        bool hasVault = File.Exists(WatchKeyBackend.VaultPath);
        LblSecVaultState.Text = hasVault ? "已加密保存（仅本机与配对手表可解开）" : "尚未设置，点击右侧按钮保存电脑密码";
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
                var (rc, _) = WatchKeyBackend.ControlService("restart");
                Dispatcher.Invoke(() =>
                {
                    if (rc == 0) Notify(title, "设置已保存并立即生效。");
                    else Notify("保存异常", "设置已写入，但重启后台服务失败。", ControlAppearance.Danger);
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
        SaveConfigAndRestartSilent("等待时间已更新");
    }

    private void TglAutoStart_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            bool enable = TglAutoStart.IsChecked == true;
            WatchKeyBackend.SetAutoStart(enable);
            Notify("开机自启", enable ? "已开启开机显示托盘图标。" : "已关闭开机显示托盘图标。");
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
        string label = "正常距离";
        if (mode == "Tight") { near = -54; pre = -64; far = -72; label = "贴近电脑"; }
        else if (mode == "Relaxed") { near = -70; pre = -78; far = -86; label = "较远提前"; }

        _loadingUi = true;
        SldNear.Value = near; NumNear.Value = near;
        SldPre.Value = pre; NumPre.Value = pre;
        SldFar.Value = far; NumFar.Value = far;
        UpdatePresetHighlight();
        PendingBar.Visibility = Visibility.Collapsed;
        _loadingUi = false;

        CollectDistanceAndAdvancedToConfig();
        SaveConfigAndRestartSilent($"已切换为「{label}」");
    }

    private void BtnCalibNear_Click(object sender, RoutedEventArgs e)
    {
        if (_lastLive == null || _lastLive.LastSeenAgeMs < 0 || _lastLive.LastSeenAgeMs > 15000 || _lastLive.SmoothedRssi <= -120)
        {
            Notify("未检测到手表", "请戴着手表靠近电脑后再点击校准。", ControlAppearance.Danger);
            return;
        }
        int near = Math.Clamp(_lastLive.SmoothedRssi - 6, -85, -35);
        int pre = Math.Clamp(near - 10, -90, -45);
        _loadingUi = true;
        SldNear.Value = near; NumNear.Value = near;
        SldPre.Value = pre; NumPre.Value = pre;
        UpdatePresetHighlight();
        _loadingUi = false;
        CollectDistanceAndAdvancedToConfig();
        SaveConfigAndRestartSilent("已将当前位置设为解锁距离");
    }

    private void BtnCalibFar_Click(object sender, RoutedEventArgs e)
    {
        if (_lastLive == null || _lastLive.LastSeenAgeMs < 0 || _lastLive.LastSeenAgeMs > 15000 || _lastLive.SmoothedRssi <= -120)
        {
            Notify("未检测到手表", "请保持手表开启广播后再校准。", ControlAppearance.Danger);
            return;
        }
        int far = Math.Clamp(_lastLive.SmoothedRssi - 4, -98, -55);
        _loadingUi = true;
        SldFar.Value = far; NumFar.Value = far;
        UpdatePresetHighlight();
        _loadingUi = false;
        CollectDistanceAndAdvancedToConfig();
        SaveConfigAndRestartSilent("已将当前位置设为锁屏距离");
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
        SaveConfigAndRestartSilent("设置已应用");
    }

    private async void BtnRestartSvc_Click(object sender, RoutedEventArgs e)
    {
        var (rc, _) = await Task.Run(() => WatchKeyBackend.ControlService("restart"));
        Notify(rc == 0 ? "已重启服务" : "重启失败", rc == 0 ? "后台服务已恢复运行。" : "请检查系统权限或日志。", rc == 0 ? ControlAppearance.Success : ControlAppearance.Danger);
        RefreshLiveState();
    }

    private async void BtnToggleSvc_Click(object sender, RoutedEventArgs e)
    {
        var (_, status) = WatchKeyBackend.GetServiceState();
        string action = status == "运行中" ? "stop" : "start";
        var (rc, _) = await Task.Run(() => WatchKeyBackend.ControlService(action));
        Notify(rc == 0 ? "操作成功" : "操作失败", rc == 0 ? (action == "stop" ? "后台服务已暂停。" : "后台服务已启动。") : "请检查系统权限。", rc == 0 ? ControlAppearance.Success : ControlAppearance.Danger);
        RefreshLiveState();
    }

    private async void BtnUnwrapTest_Click(object sender, RoutedEventArgs e)
    {
        Notify("正在测试", "正在连接手表验证解锁能力...");
        string addr = _cfg.WatchBtAddr;
        var (rc, _, _) = await Task.Run(() => WatchKeyBackend.RunVaultCli($"unwrap-test --addr {addr}"));
        if (rc == 0) Notify("测试通过", "手表连接与解锁验证一切正常！");
        else Notify("测试未通过", "请确认手表已佩戴、已解锁并靠近电脑。", ControlAppearance.Danger);
    }

    private async void BtnEnroll_Click(object sender, RoutedEventArgs e)
    {
        Notify("正在配对", "请保持手表佩戴并靠近电脑...");
        string addr = _cfg.WatchBtAddr;
        var (rc, _, _) = await Task.Run(() => WatchKeyBackend.RunVaultCli($"enroll --addr {addr}"));
        if (rc == 0) Notify("配对成功", "已重新同步手表安全密钥。");
        else Notify("配对失败", "请确认手表蓝牙已连接且已解锁。", ControlAppearance.Danger);
        RefreshLiveState();
    }

    private async void BtnOpenSealDialog_Click(object sender, RoutedEventArgs e)
    {
        var userBox = new Wpf.Ui.Controls.TextBox { Text = Environment.UserName, Margin = new Thickness(0, 4, 0, 12) };
        var pwdBox = new Wpf.Ui.Controls.PasswordBox { Margin = new Thickness(0, 4, 0, 6) };
        var panel = new StackPanel { Width = 340 };
        panel.Children.Add(new System.Windows.Controls.TextBlock { Text = "电脑用户名", FontSize = 12, Opacity = 0.7 });
        panel.Children.Add(userBox);
        panel.Children.Add(new System.Windows.Controls.TextBlock { Text = "电脑登录密码（加密保存，仅手表靠近时解锁）", FontSize = 12, Opacity = 0.7 });
        panel.Children.Add(pwdBox);

        var dialog = new ContentDialog
        {
            Title = "修改电脑登录密码",
            Content = panel,
            PrimaryButtonText = "保存",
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
            Notify("输入不完整", "请输入用户名和登录密码。", ControlAppearance.Danger);
            return;
        }

        var (rc, _, _) = await Task.Run(() => WatchKeyBackend.RunVaultCli($"seal --username \"{user}\"", pw));
        pw = string.Empty;
        if (rc == 0) Notify("保存成功", "已更新登录密码，锁屏时即可用手表解锁。");
        else Notify("保存失败", "请先点击「重新配对手表」后再试。", ControlAppearance.Danger);
        RefreshLiveState();
    }

    private void TglCpReg_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            bool enable = TglCpReg.IsChecked == true;
            if (enable) WatchKeyBackend.RegisterCredentialProvider();
            else WatchKeyBackend.UnregisterCredentialProvider();
            Notify("锁屏解锁支持", enable ? "已开启锁屏手表解锁。" : "已关闭锁屏手表解锁（仍可用密码或 PIN 登录）。");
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
