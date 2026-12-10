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
    private bool _refreshInFlight;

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
            Icon = WatchKeyBackend.GetCachedWatchTrayIcon(false),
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
            WatchKeyBackend.DisposeCachedTrayIcons();
            System.Windows.Application.Current.Shutdown();
        });
        _trayIcon.ContextMenuStrip = menu;
        _trayIcon.DoubleClick += (_, _) => ShowMainWindow();

        _pollTimer = new DispatcherTimer
        {
            Interval = TimeSpan.FromMilliseconds(startMinimized ? 4000 : 1500)
        };
        _pollTimer.Tick += async (_, _) => await RefreshLiveStateAsync();
        _pollTimer.Start();
        _ = RefreshLiveStateAsync();

        if (startMinimized)
        {
            Hide();
        }
        else
        {
            RefreshLogs();
        }
    }

    private void ShowMainWindow()
    {
        Show();
        WindowState = WindowState.Normal;
        Activate();
        _pollTimer.Interval = TimeSpan.FromMilliseconds(1500);
        _ = RefreshLiveStateAsync();
    }

    protected override void OnClosing(CancelEventArgs e)
    {
        if (!_reallyExit)
        {
            e.Cancel = true;
            Hide();
            _pollTimer.Interval = TimeSpan.FromMilliseconds(4000);
            return;
        }
        _pollTimer.Stop();
        _trayIcon.Visible = false;
        _trayIcon.Dispose();
        WatchKeyBackend.DisposeCachedTrayIcons();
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
        SldFar.Value = _cfg.FarRssi;
        NumFar.Value = _cfg.FarRssi;

        TxtBtAddr.Text = _cfg.WatchBtAddr;
        NumAutoLockIdle.Value = _cfg.AutoLockIdleSec;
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
        _cfg.PreconnectRssi = _cfg.NearRssi - 10;
        _cfg.FarRssi = (int)Math.Round(SldFar.Value);
        _cfg.WatchBtAddr = TxtBtAddr.Text.Trim();
        _cfg.AutoLockIdleSec = (int)(NumAutoLockIdle.Value ?? 15);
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

    private async Task RefreshLiveStateAsync()
    {
        if (_refreshInFlight) return;
        _refreshInFlight = true;
        try
        {
            var (exists, status, live, hasVault) = await Task.Run(() =>
            {
                var svc = WatchKeyBackend.GetServiceState();
                var st = WatchKeyBackend.ReadLiveStatus();
                bool vault = File.Exists(WatchKeyBackend.VaultPath);
                return (svc.Exists, svc.Status, st, vault);
            });

            bool running = status == "运行中";
            _lastLive = live;

            bool watchSeen = false;
            if (live != null && running)
            {
                if (live.LastSeenAgeMs >= 0 && live.LastSeenAgeMs < 15000 && live.SmoothedRssi > -120)
                {
                    watchSeen = true;
                    string desc = DescribeDistance(live.SmoothedRssi);
                    _trayIcon.Text = $"WatchKey · 手表{desc} ({live.SmoothedRssi} dBm)";
                    if (IsVisible)
                    {
                        LblHeroSub.Text = $"已检测到手表 · 信号 {live.SmoothedRssi} dBm（{desc}）";
                        LblCalibLive.Text = $"当前信号：{live.SmoothedRssi} dBm（{desc}）";
                    }
                }
                else
                {
                    _trayIcon.Text = "WatchKey · 未检测到手表";
                    if (IsVisible)
                    {
                        LblHeroSub.Text = live.BleStatus == 4 ? "电脑蓝牙未开启" : "未检测到手表，请佩戴手表并靠近电脑";
                        LblCalibLive.Text = "当前信号：-- dBm（未检测到手表）";
                    }
                }
            }
            else
            {
                _trayIcon.Text = "WatchKey · 已暂停";
                if (IsVisible)
                {
                    LblHeroSub.Text = "后台解锁服务已暂停，可在「账户与系统 → 故障排查」中启动";
                    LblCalibLive.Text = "后台服务未运行";
                }
            }

            if (watchSeen != _lastTrayConnected)
            {
                _lastTrayConnected = watchSeen;
                _trayIcon.Icon = WatchKeyBackend.GetCachedWatchTrayIcon(watchSeen);
            }

            if (IsVisible)
            {
                LblSvcBadge.Text = running ? "运行正常" : (exists ? "已暂停" : "未安装");
                BadgeSvc.Background = new SolidColorBrush(running ? Color.FromRgb(230, 244, 234) : Color.FromRgb(253, 236, 234));
                LblSvcBadge.Foreground = new SolidColorBrush(running ? Color.FromRgb(19, 115, 51) : Color.FromRgb(197, 34, 31));
                SideStatusLine.Text = running ? "运行正常" : "已暂停";
                BtnToggleSvc.Content = running ? "暂停服务" : "启动服务";
                UpdateSignalBars(live?.SmoothedRssi ?? -127, watchSeen);
                LblSecVaultState.Text = hasVault ? "已加密保存（仅本机与配对手表可解开）" : "尚未设置，点击右侧按钮保存电脑密码";
            }
        }
        finally
        {
            _refreshInFlight = false;
        }
    }

    private void RefreshLiveState() => _ = RefreshLiveStateAsync();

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
                bool reloaded = WatchKeyBackend.NotifyServiceConfigReload();
                if (!reloaded)
                {
                    var (rc, _) = WatchKeyBackend.ControlService("restart");
                    reloaded = rc == 0;
                }
                Dispatcher.Invoke(() =>
                {
                    if (reloaded) Notify(title, "设置已保存并热加载生效。");
                    else Notify("保存异常", "设置已写入，但通知后台服务失败。", ControlAppearance.Danger);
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
        int near = -62, far = -80;
        string label = "正常距离";
        if (mode == "Tight") { near = -54; far = -72; label = "贴近电脑"; }
        else if (mode == "Relaxed") { near = -70; far = -86; label = "较远提前"; }

        _loadingUi = true;
        SldNear.Value = near; NumNear.Value = near;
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
        _loadingUi = true;
        SldNear.Value = near; NumNear.Value = near;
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
        if (_loadingUi || NumNear == null || NumFar == null) return;
        _loadingUi = true;
        int v = (int)Math.Round(e.NewValue);
        if (sender == SldNear) NumNear.Value = v;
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

    private async void FieldHelp_Click(object sender, RoutedEventArgs e)
    {
        if (sender is not FrameworkElement el || el.Tag is not string key) return;
        var (title, desc) = key switch
        {
            "NearRssi" => (
                "解锁信号强度 (dBm)",
                "蓝牙信号越靠近 0 代表越近（例如 -48 比 -72 更近）。\n\n当锁屏状态下手表信号高于这个值时，就会自动触发解锁（系统会自动在比它低 10 dBm 时提前预建连提速）。\n• 调大（如 -52）：必须贴近电脑屏幕前才解锁；\n• 调小（如 -68）：走到桌边就会提前解锁。\n推荐值：-62 dBm（或站在理想位置点上方「设为解锁距离」）。"
            ),
            "FarRssi" => (
                "锁屏信号强度 (dBm)",
                "当开启「离开自动锁屏」后，如果手表信号持续低于这个值，系统就判定你已走远并准备锁屏。\n• 调大（如 -72）：稍微离开座位几步就锁屏；\n• 调小（如 -86）：走得更远才锁屏，防止座位上转身误锁。\n推荐值：-80 dBm。"
            ),
            "BtAddr" => (
                "手表蓝牙地址",
                "已与本机蓝牙配对的手表经典蓝牙 MAC 地址（格式如 AA:BB:CC:DD:EE:FF），用于解锁时直连手表密钥库。\n\n更换手表后修改此地址，再前往「账户与系统」点一次「重新配对手表」即可。"
            ),
            "AutoLockIdle" => (
                "键鼠空闲防误锁（秒）",
                "防止误锁正在使用的电脑。\n\n只要你最近在这段秒数内动过鼠标或敲过键盘，哪怕摘下手表放桌边充电、接 ADB 调试、或手表没电断连，电脑也绝对不会自动锁屏；只有你真正离开（无操作超过该秒数）后才锁屏。\n• 填 0 表示关闭防误锁。\n推荐值：15 秒。"
            ),
            "NearSamples" => (
                "靠近防抖次数",
                "锁屏后连续检测到几次「满足解锁强度」的信号才发起解锁。\n• 设 1~2：解锁极快，几乎无延迟；\n• 设 3~4：更稳，防止路过桌边瞬间信号抖动误解。\n推荐值：2 次。"
            ),
            "FarSamples" => (
                "离开防抖次数",
                "连续检测到几次「低于锁屏强度」的信号才认定你已走远。\n\n调大可防止在座位上身体遮挡手表信号导致误锁。\n推荐值：4 次。"
            ),
            "LockGrace" => (
                "离开锁屏缓冲（秒）",
                "确认你走远后，再多等这几秒看看你有没有立刻走回来；缓冲期结束仍远离才真正执行锁屏。\n推荐值：3 秒。"
            ),
            "FarTimeout" => (
                "信号消失锁屏（秒）",
                "完全收不到手表广播超过这个秒数后（比如走进隔壁房间，或手表离腕暂停了广播），配合「键鼠空闲防误锁」自动锁屏。\n推荐值：10 秒。"
            ),
            "RetryCooldown" => (
                "失败重试间隔（秒）",
                "如果手表当时处于离腕、锁屏状态或蓝牙临时繁忙导致解锁失败，后台隔几秒后会自动再试一次。\n推荐值：3 秒。"
            ),
            "GrantTtl" => (
                "单次授权有效（秒）",
                "手表验证通过后，本次一次性解锁授权在电脑内存中的最长存活时间，超时未消费会自动清零销毁。\n推荐值：15 秒。"
            ),
            "MaxRtt" => (
                "无感响应上限（毫秒）",
                "无感自动解锁模式下允许的最大蓝牙单次往返耗时（用于防范跨网远程中继攻击，正常直连仅需 400~600 毫秒）。\n\n注：如果你在手表端开启了「解锁确认弹窗」，系统会自动放宽至 15 秒等待你抬腕点按，不受此上限影响。\n推荐值：2000 毫秒。"
            ),
            _ => ("参数说明", "暂无说明。")
        };

        var dialog = new ContentDialog
        {
            Title = title,
            Content = new System.Windows.Controls.TextBlock
            {
                Text = desc,
                TextWrapping = TextWrapping.Wrap,
                FontSize = 13,
                LineHeight = 20,
                MaxWidth = 380
            },
            CloseButtonText = "知道了"
        };
        await _dialogService.ShowAsync(dialog, CancellationToken.None);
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
        string addr = _cfg.WatchBtAddr.Trim();
        if (!WatchKeyBackend.IsValidBtAddr(addr))
        {
            Notify("蓝牙地址无效", "请先在「距离与高级设置」中填写正确的手表蓝牙 MAC 地址。", ControlAppearance.Danger);
            return;
        }
        Notify("正在测试", "正在连接手表验证解锁能力...");
        var (rc, _, _) = await Task.Run(() => WatchKeyBackend.RunVaultCli(new[] { "unwrap-test", "--addr", addr }));
        if (rc == 0) Notify("测试通过", "手表连接与解锁验证一切正常！");
        else Notify("测试未通过", "请确认手表已佩戴、已解锁并靠近电脑。", ControlAppearance.Danger);
    }

    private async void BtnEnroll_Click(object sender, RoutedEventArgs e)
    {
        string addr = _cfg.WatchBtAddr.Trim();
        if (!WatchKeyBackend.IsValidBtAddr(addr))
        {
            Notify("蓝牙地址无效", "请先在「距离与高级设置」中填写正确的手表蓝牙 MAC 地址。", ControlAppearance.Danger);
            return;
        }
        Notify("正在配对", "请保持手表佩戴并靠近电脑...");
        var (rc, _, _) = await Task.Run(() => WatchKeyBackend.RunVaultCli(new[] { "enroll", "--addr", addr }));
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
        char[] pwChars = pwdBox.Password.ToCharArray();
        pwdBox.Password = string.Empty;

        if (!WatchKeyBackend.IsValidUsername(user) || pwChars.Length == 0)
        {
            Array.Clear(pwChars, 0, pwChars.Length);
            Notify("输入不完整", "请输入有效的用户名和登录密码。", ControlAppearance.Danger);
            return;
        }

        var (rc, _, _) = await Task.Run(() => WatchKeyBackend.RunVaultCli(new[] { "seal", "--username", user }, pwChars));
        Array.Clear(pwChars, 0, pwChars.Length);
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
