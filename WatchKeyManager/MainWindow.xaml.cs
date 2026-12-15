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
    private readonly SnackbarService _snackbarService;
    private readonly ContentDialogService _dialogService;

    private WatchKeyDeviceRegistry _reg = new();
    private string _selectedDeviceId = "";
    private WatchKeyConfig _cfg = new();
    private WatchKeyLiveStatus? _lastLive;
    private bool _loadingUi = true;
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

        _pollTimer = new DispatcherTimer
        {
            Interval = TimeSpan.FromMilliseconds(1500)
        };
        _pollTimer.Tick += async (_, _) => await RefreshLiveStateAsync();
        _pollTimer.Start();
        _ = RefreshLiveStateAsync();
        RefreshLogs();
    }

    protected override void OnClosing(CancelEventArgs e)
    {
        // Close completely to release all WPF memory; lightweight WatchKeyTray.exe stays resident (~1.5 MB).
        _pollTimer.Stop();
        base.OnClosing(e);
        System.Windows.Application.Current.Shutdown();
    }

    private void Notify(string title, string message, ControlAppearance appearance = ControlAppearance.Success)
    {
        var icon = appearance == ControlAppearance.Danger
            ? SymbolRegular.ErrorCircle24
            : SymbolRegular.CheckmarkCircle24;
        _snackbarService.Show(title, message, appearance, new SymbolIcon(icon), TimeSpan.FromSeconds(2.5));
    }

    private WatchKeyDeviceEntry? GetSelectedDevice()
    {
        if (_reg.Devices.Count == 0) return null;
        return _reg.Devices.FirstOrDefault(d => d.DeviceId == _selectedDeviceId) ?? _reg.Devices[0];
    }

    private void RefreshDeviceComboLabels()
    {
        if (CmbDevices == null) return;
        bool prevLoading = _loadingUi;
        _loadingUi = true;
        int selIdx = 0;
        CmbDevices.Items.Clear();
        for (int i = 0; i < _reg.Devices.Count; i++)
        {
            var d = _reg.Devices[i];
            if (d.DeviceId == _selectedDeviceId) selIdx = i;
            var liveDev = _lastLive?.Devices?.FirstOrDefault(x => x.DeviceId == d.DeviceId);
            string sig = (liveDev != null && liveDev.LastSeenAgeMs >= 0 && liveDev.LastSeenAgeMs < 15000 && liveDev.SmoothedRssi > -120)
                ? $"{liveDev.SmoothedRssi} dBm"
                : "离线";
            string role = i == 0 ? "主优先" : $"备用 #{i + 1}";
            string kind = d.DeviceType == "phone" ? "手机" : "手表";
            CmbDevices.Items.Add($"[{role}] {d.Name}（{kind} · {d.Address} · {sig}）");
        }
        if (CmbDevices.Items.Count > 0)
        {
            CmbDevices.SelectedIndex = selIdx;
            _selectedDeviceId = _reg.Devices[selIdx].DeviceId;
            LblDeviceSummary.Text = $"共 {_reg.Devices.Count} 台设备 · 选中设备后下方阈值与校准即针对该设备生效";
        }
        else
        {
            LblDeviceSummary.Text = "尚未配对设备，点击右侧「添加设备」完成配对";
        }
        _loadingUi = prevLoading;
    }

    private void LoadConfigToUi()
    {
        _loadingUi = true;
        _reg = WatchKeyBackend.LoadRegistry();
        if (string.IsNullOrEmpty(_selectedDeviceId) && _reg.Devices.Count > 0)
        {
            _selectedDeviceId = _reg.Devices[0].DeviceId;
        }

        var dev = GetSelectedDevice();
        _cfg = new WatchKeyConfig
        {
            WatchBtAddr = dev?.Address ?? "",
            NearRssi = dev?.NearRssi ?? -62,
            PreconnectRssi = (dev?.NearRssi ?? -62) - 10,
            FarRssi = dev?.FarRssi ?? -80,
            NearSamples = dev?.NearSamples ?? 2,
            FarSamples = dev?.FarSamples ?? 4,
            FarTimeoutSec = dev?.FarTimeoutSec ?? 10,
            LockGraceSec = dev?.LockGraceSec ?? 3,
            AutoLockIdleSec = _reg.Global.AutoLockIdleSec,
            PostLockCooldownSec = _reg.Global.PostLockCooldownSec,
            RetryCooldownSec = _reg.Global.RetryCooldownSec,
            GrantTtlSec = _reg.Global.GrantTtlSec,
            MaxRttMs = _reg.Global.MaxRttMsSilent,
            WatchConfirmTimeoutSec = Math.Clamp(_reg.Global.WatchConfirmTimeoutSec, 5, 60),
            AutoLock = _reg.Global.AutoLock,
            AutoSubmit = _reg.Global.AutoSubmit
        };

        TglAutoLock.IsChecked = _cfg.AutoLock;
        TglAutoSubmit.IsChecked = _cfg.AutoSubmit;
        NumHomePostLock.Value = _cfg.PostLockCooldownSec;
        NumHomeConfirmTimeout.Value = _cfg.WatchConfirmTimeoutSec;

        SldNear.Value = _cfg.NearRssi;
        NumNear.Value = _cfg.NearRssi;
        SldFar.Value = _cfg.FarRssi;
        NumFar.Value = _cfg.FarRssi;

        NumAutoLockIdle.Value = _cfg.AutoLockIdleSec;
        NumNearSamples.Value = _cfg.NearSamples;
        NumFarSamples.Value = _cfg.FarSamples;
        NumLockGrace.Value = _cfg.LockGraceSec;
        NumFarTimeout.Value = _cfg.FarTimeoutSec;
        NumRetryCooldown.Value = _cfg.RetryCooldownSec;
        NumGrantTtl.Value = _cfg.GrantTtlSec;
        NumMaxRtt.Value = _cfg.MaxRttMs;

        RefreshDeviceComboLabels();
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
        _cfg.AutoLockIdleSec = (int)(NumAutoLockIdle.Value ?? 15);
        _cfg.NearSamples = (int)(NumNearSamples.Value ?? 2);
        _cfg.FarSamples = (int)(NumFarSamples.Value ?? 4);
        _cfg.LockGraceSec = (int)(NumLockGrace.Value ?? 3);
        _cfg.FarTimeoutSec = (int)(NumFarTimeout.Value ?? 10);
        _cfg.RetryCooldownSec = (int)(NumRetryCooldown.Value ?? 3);
        _cfg.GrantTtlSec = (int)(NumGrantTtl.Value ?? 15);
        _cfg.MaxRttMs = (int)(NumMaxRtt.Value ?? 2000);
        _cfg.PostLockCooldownSec = (int)(NumHomePostLock.Value ?? 5);
        _cfg.WatchConfirmTimeoutSec = Math.Clamp((int)(NumHomeConfirmTimeout.Value ?? 12), 5, 60);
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
                WatchKeyBackend.WriteUserInputTelemetry();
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
                    if (IsVisible)
                    {
                        LblHeroSub.Text = $"已检测到手表 · 信号 {live.SmoothedRssi} dBm（{desc}）";
                        LblCalibLive.Text = $"当前信号：{live.SmoothedRssi} dBm（{desc}）";
                    }
                }
                else
                {
                    if (IsVisible)
                    {
                        LblHeroSub.Text = live.BleStatus == 4 ? "电脑蓝牙未开启" : "未检测到手表，请佩戴手表并靠近电脑";
                        LblCalibLive.Text = "当前信号：-- dBm（未检测到手表）";
                    }
                }
            }
            else
            {
                if (IsVisible)
                {
                    LblHeroSub.Text = "后台解锁服务已暂停，可在「系统与日志」中启动";
                    LblCalibLive.Text = "后台服务未运行";
                }
            }

            if (IsVisible)
            {
                bool emergencyDisabled = WatchKeyBackend.IsEmergencyDisabled() || (live?.EmergencyDisabled == true);
                bool crashTripped = WatchKeyBackend.IsCrashGuardTripped();
                bool cpRegistered = WatchKeyBackend.IsCredentialProviderRegistered();
                if (TglCpReg != null) TglCpReg.IsChecked = cpRegistered;

                if (CardEmergencyBanner != null)
                {
                    if (emergencyDisabled || crashTripped)
                    {
                        CardEmergencyBanner.Visibility = Visibility.Visible;
                        LblEmergencyTitle.Text = emergencyDisabled ? "WatchKey 已处于紧急禁用状态" : "锁屏组件已触发崩溃熔断保护";
                        LblEmergencyDesc.Text = emergencyDisabled
                            ? "已由手表触发紧急解除：锁屏组件已移除、自动锁屏已暂停，保险库与配对密钥仍安全保留。点击右侧按钮可一键恢复使用。"
                            : "检测到锁屏组件连续异常退出，WatchKey 已自动跳过以保障原生密码/PIN 登录不受影响。点击右侧按钮可重置熔断并恢复。";
                    }
                    else
                    {
                        CardEmergencyBanner.Visibility = Visibility.Collapsed;
                    }
                }

                if (emergencyDisabled)
                {
                    LblSvcBadge.Text = "紧急禁用";
                    BadgeSvc.Background = new SolidColorBrush(Color.FromRgb(255, 244, 229));
                    LblSvcBadge.Foreground = new SolidColorBrush(Color.FromRgb(180, 83, 9));
                    SideStatusLine.Text = "紧急禁用";
                }
                else if (crashTripped)
                {
                    LblSvcBadge.Text = "已熔断";
                    BadgeSvc.Background = new SolidColorBrush(Color.FromRgb(255, 244, 229));
                    LblSvcBadge.Foreground = new SolidColorBrush(Color.FromRgb(180, 83, 9));
                    SideStatusLine.Text = "已熔断";
                }
                else
                {
                    LblSvcBadge.Text = running ? "运行正常" : (exists ? "已暂停" : "未安装");
                    BadgeSvc.Background = new SolidColorBrush(running ? Color.FromRgb(230, 244, 234) : Color.FromRgb(253, 236, 234));
                    LblSvcBadge.Foreground = new SolidColorBrush(running ? Color.FromRgb(19, 115, 51) : Color.FromRgb(197, 34, 31));
                    SideStatusLine.Text = running ? "运行正常" : "已暂停";
                }
                BtnToggleSvc.Content = running ? "暂停服务" : "启动服务";
                UpdateSignalBars(live?.SmoothedRssi ?? -127, watchSeen);
                LblSecVaultState.Text = hasVault ? "已加密保存（仅本机与配对设备可解开）" : "尚未设置，点击右侧按钮保存电脑密码";
                UpdateOnboardingCard(hasVault);
                if (PageDistance.Visibility == Visibility.Visible && CmbDevices != null && !CmbDevices.IsDropDownOpen)
                {
                    RefreshDeviceComboLabels();
                }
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

    private void UpdateOnboardingCard(bool hasVault)
    {
        if (CardOnboarding == null) return;
        bool hasDevice = _reg.Devices.Count > 0;
        bool hasCp = WatchKeyBackend.IsCredentialProviderRegistered();

        if (hasDevice && hasVault && hasCp)
        {
            CardOnboarding.Visibility = Visibility.Collapsed;
            return;
        }

        CardOnboarding.Visibility = Visibility.Visible;
        LblStepPair.Text = hasDevice ? "✅ 1. 已配对解锁设备" : "1. 配对你的手表设备";
        BtnStepPair.Content = hasDevice ? "管理设备" : "去配对";
        BtnStepPair.Appearance = hasDevice ? ControlAppearance.Secondary : ControlAppearance.Primary;

        LblStepVault.Text = hasVault ? "✅ 2. 已加密保存电脑登录密码" : "2. 加密保存电脑登录密码";
        BtnStepVault.Content = hasVault ? "已保存" : "保存密码";
        BtnStepVault.Appearance = (!hasVault && hasDevice) ? ControlAppearance.Primary : ControlAppearance.Secondary;

        LblStepCp.Text = hasCp ? "✅ 3. 已开启 Windows 锁屏解锁支持" : "3. 开启 Windows 锁屏解锁支持";
        BtnStepCp.Content = hasCp ? "已开启" : "一键开启";
        BtnStepCp.IsEnabled = !hasCp;
        BtnStepCp.Appearance = (!hasCp && hasDevice && hasVault) ? ControlAppearance.Primary : ControlAppearance.Secondary;
    }

    private void SwitchToTab(string tag)
    {
        NavHome.Appearance = tag == "Home" ? ControlAppearance.Secondary : ControlAppearance.Transparent;
        NavDistance.Appearance = tag == "Distance" ? ControlAppearance.Secondary : ControlAppearance.Transparent;
        NavSecurity.Appearance = tag == "Security" ? ControlAppearance.Secondary : ControlAppearance.Transparent;

        PageHome.Visibility = tag == "Home" ? Visibility.Visible : Visibility.Collapsed;
        PageDistance.Visibility = tag == "Distance" ? Visibility.Visible : Visibility.Collapsed;
        PageSecurity.Visibility = tag == "Security" ? Visibility.Visible : Visibility.Collapsed;

        if (tag == "Security") RefreshLogs();
    }

    private void BtnStepPair_Click(object sender, RoutedEventArgs e)
    {
        SwitchToTab("Distance");
        if (_reg.Devices.Count == 0)
        {
            BtnAddDevice_Click(sender, e);
        }
    }

    private void BtnStepCp_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            WatchKeyBackend.RegisterCredentialProvider();
            TglCpReg.IsChecked = true;
            Notify("已开启锁屏支持", "锁屏时手表靠近即可自动解锁。");
            RefreshLiveState();
        }
        catch (Exception ex)
        {
            Notify("开启失败", ex.Message, ControlAppearance.Danger);
        }
    }

    private void Nav_Click(object sender, RoutedEventArgs e)
    {
        if (sender is not Wpf.Ui.Controls.Button btn) return;
        SwitchToTab(btn.Tag?.ToString() ?? "Home");
    }

    private void SaveConfigAndRestartSilent(string title)
    {
        try
        {
            _reg.Global.AutoLock = _cfg.AutoLock;
            _reg.Global.AutoLockIdleSec = _cfg.AutoLockIdleSec;
            _reg.Global.AutoSubmit = _cfg.AutoSubmit;
            _reg.Global.PostLockCooldownSec = _cfg.PostLockCooldownSec;
            _reg.Global.RetryCooldownSec = _cfg.RetryCooldownSec;
            _reg.Global.GrantTtlSec = _cfg.GrantTtlSec;
            _reg.Global.MaxRttMsSilent = _cfg.MaxRttMs;
            _reg.Global.WatchConfirmTimeoutSec = Math.Clamp(_cfg.WatchConfirmTimeoutSec, 5, 60);
            _reg.Global.MaxRttMsConfirmed = Math.Max(15000, _reg.Global.WatchConfirmTimeoutSec * 1000 + 3000);

            var dev = GetSelectedDevice();
            if (dev != null)
            {
                dev.Address = _cfg.WatchBtAddr.Trim();
                dev.NearRssi = _cfg.NearRssi;
                dev.FarRssi = _cfg.FarRssi;
                dev.NearSamples = _cfg.NearSamples;
                dev.FarSamples = _cfg.FarSamples;
                dev.FarTimeoutSec = _cfg.FarTimeoutSec;
                dev.LockGraceSec = _cfg.LockGraceSec;
            }

            WatchKeyBackend.SaveRegistry(_reg);
            WatchKeyBackend.SaveConfig(_cfg);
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

    private void CmbDevices_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_loadingUi || CmbDevices.SelectedIndex < 0 || CmbDevices.SelectedIndex >= _reg.Devices.Count) return;
        _selectedDeviceId = _reg.Devices[CmbDevices.SelectedIndex].DeviceId;
        LoadConfigToUi();
    }

    private void BtnPromoteDevice_Click(object sender, RoutedEventArgs e)
    {
        var dev = GetSelectedDevice();
        if (dev == null || _reg.Devices.Count < 2)
        {
            Notify("无需调整", "当前只有 1 台设备或未选择设备。");
            return;
        }
        int minPrio = _reg.Devices.Min(d => d.Priority);
        dev.Priority = Math.Max(1, minPrio - 10);
        _reg.Devices.Sort((a, b) => a.Priority.CompareTo(b.Priority));
        for (int i = 0; i < _reg.Devices.Count; i++) _reg.Devices[i].Priority = (i + 1) * 10;
        RefreshDeviceComboLabels();
        SaveConfigAndRestartSilent($"已将「{dev.Name}」设为主优先设备");
    }

    private async void BtnAddDevice_Click(object sender, RoutedEventArgs e)
    {
        var pairedBt = await Task.Run(() => WatchKeyBackend.GetPairedBluetoothDevices());

        var btCombo = new System.Windows.Controls.ComboBox { Margin = new Thickness(0, 4, 0, 10) };
        var nameBox = new Wpf.Ui.Controls.TextBox { Text = "WatchKey 手表", Margin = new Thickness(0, 4, 0, 10) };
        var addrBox = new Wpf.Ui.Controls.TextBox { PlaceholderText = "例如 AA:BB:CC:DD:EE:FF", Margin = new Thickness(0, 4, 0, 10) };
        var idPubBox = new Wpf.Ui.Controls.TextBox
        {
            PlaceholderText = "留空则自动通过蓝牙从手表同步（推荐）",
            Margin = new Thickness(0, 4, 0, 4)
        };

        if (pairedBt.Count > 0)
        {
            foreach (var item in pairedBt)
            {
                btCombo.Items.Add($"{item.Name}（{item.Address}）");
            }
            btCombo.Items.Add("手动输入蓝牙地址...");
            btCombo.SelectionChanged += (_, _) =>
            {
                int idx = btCombo.SelectedIndex;
                if (idx >= 0 && idx < pairedBt.Count)
                {
                    nameBox.Text = pairedBt[idx].Name;
                    addrBox.Text = pairedBt[idx].Address;
                }
            };
            btCombo.SelectedIndex = 0;
        }
        else
        {
            btCombo.Items.Add("未检测到已配对蓝牙设备，请先在 Windows 蓝牙配对或手动输入");
            btCombo.SelectedIndex = 0;
            btCombo.IsEnabled = false;
        }

        var advExpander = new Expander
        {
            Header = "高级：自定义设备身份公钥路径 (.der)",
            IsExpanded = false,
            Margin = new Thickness(0, 2, 0, 0),
            Content = idPubBox
        };

        var panel = new StackPanel { Width = 380 };
        panel.Children.Add(new System.Windows.Controls.TextBlock { Text = "1. 选择已与电脑蓝牙配对的手表", FontSize = 12, Opacity = 0.75 });
        panel.Children.Add(btCombo);
        panel.Children.Add(new System.Windows.Controls.TextBlock { Text = "2. 设备显示名称", FontSize = 12, Opacity = 0.75 });
        panel.Children.Add(nameBox);
        panel.Children.Add(new System.Windows.Controls.TextBlock { Text = "3. 蓝牙 MAC 地址（选好设备后自动填入）", FontSize = 12, Opacity = 0.75 });
        panel.Children.Add(addrBox);
        panel.Children.Add(advExpander);

        var dialog = new ContentDialog
        {
            Title = "添加新的手表设备",
            Content = panel,
            PrimaryButtonText = "配对并添加",
            CloseButtonText = "取消",
            DefaultButton = ContentDialogButton.Primary
        };
        if (await _dialogService.ShowAsync(dialog, CancellationToken.None) != ContentDialogResult.Primary) return;

        string name = nameBox.Text.Trim();
        string addr = addrBox.Text.Trim();
        string idPub = idPubBox.Text.Trim();
        if (string.IsNullOrWhiteSpace(name) || !WatchKeyBackend.IsValidBtAddr(addr) ||
            (!string.IsNullOrWhiteSpace(idPub) && !File.Exists(idPub)))
        {
            Notify("参数无效", "请检查设备名称、蓝牙 MAC 地址；若填写了公钥路径请确认文件存在。", ControlAppearance.Danger);
            return;
        }

        string existingDevId = _reg.Devices.FirstOrDefault()?.DeviceId ?? "";
        Notify("正在配对新设备", "请保持新设备佩戴、解锁并靠近电脑...");
        var enrollArgs = new List<string> { "enroll", "--addr", addr, "--name", name, "--type", "watch" };
        if (!string.IsNullOrWhiteSpace(idPub))
        {
            enrollArgs.Add("--id-pub");
            enrollArgs.Add(idPub);
        }
        var (rc, _, stderr) = await Task.Run(() => WatchKeyBackend.RunVaultCli(enrollArgs.ToArray()));
        if (rc != 0)
        {
            Notify("配对失败", string.IsNullOrWhiteSpace(stderr) ? "请确认设备已蓝牙连接且处于广播状态。" : stderr, ControlAppearance.Danger);
            return;
        }

        LoadConfigToUi();
        var added = _reg.Devices.FirstOrDefault(d => d.Address.Equals(addr, StringComparison.OrdinalIgnoreCase));
        if (added != null && !string.IsNullOrEmpty(existingDevId) && existingDevId != added.DeviceId)
        {
            var (slotRc, _, _) = await Task.Run(() => WatchKeyBackend.RunVaultCli(
                new[] { "add-device-slot", "--from-device", existingDevId, "--to-device", added.DeviceId }));
            if (slotRc == 0)
            {
                WatchKeyBackend.NotifyServiceConfigReload();
                Notify("添加成功", $"「{name}」已配对并自动完成免密码保险库授权！");
                return;
            }
        }

        WatchKeyBackend.NotifyServiceConfigReload();
        Notify("配对成功", $"「{name}」已加入列表，请点击下方「修改 / 保存密码」同步保险库。");
    }

    private async void BtnRevokeDevice_Click(object sender, RoutedEventArgs e)
    {
        var dev = GetSelectedDevice();
        if (dev == null) return;

        var dialog = new ContentDialog
        {
            Title = $"删除设备「{dev.Name}」？",
            Content = new System.Windows.Controls.TextBlock
            {
                Text = "删除后该设备将立即失去解锁权限（其保险库加密槽将被移除）。\n\n如果该设备已丢失或被盗，建议删除后再点击下方「修改 / 保存密码」重新保存一次密码，以轮换底层加密密钥。",
                TextWrapping = TextWrapping.Wrap,
                MaxWidth = 380
            },
            PrimaryButtonText = "确认删除",
            CloseButtonText = "取消"
        };
        if (await _dialogService.ShowAsync(dialog, CancellationToken.None) != ContentDialogResult.Primary) return;

        var (rc, _, stderr) = await Task.Run(() => WatchKeyBackend.RunVaultCli(
            new[] { "revoke-device", "--device-id", dev.DeviceId }));
        if (rc == 0)
        {
            _selectedDeviceId = "";
            LoadConfigToUi();
            WatchKeyBackend.NotifyServiceConfigReload();
            Notify("已删除设备", $"「{dev.Name}」已从配对列表和保险库中移除。");
        }
        else
        {
            Notify("删除失败", string.IsNullOrWhiteSpace(stderr) ? "请检查日志。" : stderr, ControlAppearance.Danger);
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

    private void HomeConfirmTimeout_ValueChanged(object sender, RoutedEventArgs args)
    {
        if (_loadingUi || sender is not NumberBox nb || nb.Value == null) return;
        _cfg.WatchConfirmTimeoutSec = Math.Clamp((int)Math.Round(nb.Value.Value), 5, 60);
        SaveConfigAndRestartSilent("手表确认超时已更新");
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
        var dev = GetSelectedDevice();
        string[] args;
        if (dev != null && !string.IsNullOrWhiteSpace(dev.DeviceId) && dev.DeviceId != "legacy000001")
        {
            args = new[] { "unwrap-test", "--device-id", dev.DeviceId };
        }
        else
        {
            string addr = _cfg.WatchBtAddr.Trim();
            if (!WatchKeyBackend.IsValidBtAddr(addr))
            {
                Notify("蓝牙地址无效", "请先在「设备与配对」中添加或选择手表设备。", ControlAppearance.Danger);
                return;
            }
            args = new[] { "unwrap-test", "--addr", addr };
        }

        Notify("正在测试", $"正在连接{(dev?.Name ?? "手表")}验证解锁能力...");
        var (rc, stdout, stderr) = await Task.Run(() => WatchKeyBackend.RunVaultCli(args));
        if (rc == 0)
        {
            Notify("测试通过", "设备连接与解锁验证一切正常！");
            return;
        }

        string rawErr = !string.IsNullOrWhiteSpace(stderr) ? stderr.Trim() : stdout.Trim();
        string friendlyReason = DiagnoseTestUnwrapFailure(rawErr);
        string body = string.IsNullOrWhiteSpace(rawErr)
            ? friendlyReason
            : $"{friendlyReason}\n\n底层详情：{rawErr}";

        var failDialog = new ContentDialog
        {
            Title = "测试解锁未通过",
            Content = new System.Windows.Controls.TextBlock
            {
                Text = body,
                TextWrapping = TextWrapping.Wrap,
                MaxWidth = 380
            },
            CloseButtonText = "知道了"
        };
        await _dialogService.ShowAsync(failDialog, CancellationToken.None);
    }

    private static string DiagnoseTestUnwrapFailure(string rawErr)
    {
        string lower = (rawErr ?? "").ToLowerInvariant();
        if (lower.Contains("no matching device slot") || lower.Contains("vault") && (lower.Contains("open") || lower.Contains("not found") || lower.Contains("cannot find")))
        {
            return "当前设备尚未用最新密钥保存登录密码（或保险库文件不存在）。\n\n建议：请先在「设备与配对」中点击「保存密码」重新加密保存，然后再点「测试解锁」。";
        }
        if (lower.Contains("signature verification failed") || lower.Contains("identity"))
        {
            return "设备身份密钥不匹配（通常发生在重新安装手表应用或更换签名后）。\n\n建议：请先点击「重新配对」同步最新公钥，再点击「保存密码」。";
        }
        if (lower.Contains("off-body") || lower.Contains("locked") || lower.Contains("denied") || lower.Contains("status=1"))
        {
            return "手表拒绝了解包请求。\n\n可能原因：\n• 手表当前未佩戴（离腕）或处于锁屏状态；\n• 开启了「解锁确认」但未在手表通知上点击「同意」；\n• 手表未绑定当前电脑公钥（可点「重新配对」修复）。";
        }
        if (lower.Contains("rtt exceeded") || lower.Contains("timeout"))
        {
            return "手表响应超时。\n\n可能原因：蓝牙信号较弱，或开启了「解锁确认」后超过 12 秒未点击同意。请将手表靠近电脑后重试。";
        }
        if (lower.Contains("winrt error") || lower.Contains("rfcomm") || lower.Contains("socket") || lower.Contains("truncated") || lower.Contains("connect"))
        {
            return "蓝牙连接暂时繁忙或被中断。\n\n可能原因：\n• 后台服务正在与手表保持预建联，测试进程短暂撞车；\n• 手表刚结束上一次连接尚未释放通道，或未开启 WatchKey 广播。\n\n建议：等待 2–3 秒后再点一次「测试解锁」，并确认手表端已开启广播。";
        }
        return "未能完成解锁验证。\n\n请排查以下常见原因：\n• 刚重新配对或重装手表应用后，需先点「保存密码」；\n• 后台预建联可能短暂占用蓝牙通道，请隔 2–3 秒再试；\n• 确认手表已佩戴、未锁屏、已开启 WatchKey 广播且靠近电脑。";
    }

    private async void BtnEnroll_Click(object sender, RoutedEventArgs e)
    {
        var dev = GetSelectedDevice();
        string[] args;
        if (dev != null && !string.IsNullOrWhiteSpace(dev.DeviceId) && dev.DeviceId != "legacy000001")
        {
            args = new[] { "enroll", "--device-id", dev.DeviceId };
        }
        else
        {
            string addr = _cfg.WatchBtAddr.Trim();
            if (!WatchKeyBackend.IsValidBtAddr(addr))
            {
                Notify("蓝牙地址无效", "请先在「设备与配对」中添加手表设备。", ControlAppearance.Danger);
                return;
            }
            args = new[] { "enroll", "--addr", addr };
        }

        Notify("正在配对", "请保持手表佩戴并靠近电脑...");
        var (rc, _, stderr) = await Task.Run(() => WatchKeyBackend.RunVaultCli(args));
        if (rc == 0)
        {
            LoadConfigToUi();
            WatchKeyBackend.NotifyServiceConfigReload();
            Notify("配对成功", "已重新同步设备安全密钥。");
        }
        else Notify("配对失败", string.IsNullOrWhiteSpace(stderr) ? "请确认手表蓝牙已连接且已解锁。" : stderr, ControlAppearance.Danger);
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

    private void BtnEmergencyRecover_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            WatchKeyBackend.RecoverFromEmergencyDisable();
            Notify("已恢复启用", "已清除禁用与熔断状态，并重新注册 Windows 锁屏解锁组件。");
            RefreshLiveState();
        }
        catch (Exception ex)
        {
            Notify("恢复失败", ex.Message, ControlAppearance.Danger);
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
