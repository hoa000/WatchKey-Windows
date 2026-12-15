using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;
using System.Text.RegularExpressions;
using Microsoft.Win32;

namespace WatchKeyManager;

public sealed class WatchKeyConfig
{
    public string WatchBtAddr { get; set; } = "";
    public int NearRssi { get; set; } = -62;
    public int PreconnectRssi { get; set; } = -72;
    public int FarRssi { get; set; } = -80;
    public int NearSamples { get; set; } = 2;
    public int FarSamples { get; set; } = 4;
    public int FarTimeoutSec { get; set; } = 10;
    public int LockGraceSec { get; set; } = 3;
    public int AutoLockIdleSec { get; set; } = 15;
    public int PostLockCooldownSec { get; set; } = 5;
    public int RetryCooldownSec { get; set; } = 3;
    public int GrantTtlSec { get; set; } = 15;
    public int MaxRttMs { get; set; } = 2000;
    public int WatchConfirmTimeoutSec { get; set; } = 12;
    public bool AutoLock { get; set; } = false;
    public bool AutoSubmit { get; set; } = true;
    public string IdPubPath { get; set; } = @"C:\ProgramData\WatchKey\watchkey_public_key.der";
    public string VaultPath { get; set; } = @"C:\ProgramData\WatchKey\vault.bin";
}

public sealed class WatchKeyDeviceLiveStatus
{
    [JsonPropertyName("device_id")] public string DeviceId { get; set; } = "";
    [JsonPropertyName("name")] public string Name { get; set; } = "";
    [JsonPropertyName("device_type")] public string DeviceType { get; set; } = "watch";
    [JsonPropertyName("enabled")] public bool Enabled { get; set; } = true;
    [JsonPropertyName("priority")] public int Priority { get; set; } = 10;
    [JsonPropertyName("raw_rssi")] public int RawRssi { get; set; } = -127;
    [JsonPropertyName("smoothed_rssi")] public int SmoothedRssi { get; set; } = -127;
    [JsonPropertyName("last_seen_age_ms")] public long LastSeenAgeMs { get; set; } = -1;
    [JsonPropertyName("charging")] public bool Charging { get; set; }
    [JsonPropertyName("last_unwrap_rtt_ms")] public long LastUnwrapRttMs { get; set; } = -1;
    [JsonPropertyName("last_event")] public string LastEvent { get; set; } = "";
}

public sealed class WatchKeyLiveStatus
{
    [JsonPropertyName("updated_at")] public string UpdatedAt { get; set; } = "";
    [JsonPropertyName("pid")] public int Pid { get; set; }
    [JsonPropertyName("session_id")] public uint SessionId { get; set; }
    [JsonPropertyName("session_locked")] public bool SessionLocked { get; set; }
    [JsonPropertyName("emergency_disabled")] public bool EmergencyDisabled { get; set; }
    [JsonPropertyName("ble_status")] public int BleStatus { get; set; } = -1;
    [JsonPropertyName("raw_rssi")] public int RawRssi { get; set; } = -127;
    [JsonPropertyName("smoothed_rssi")] public int SmoothedRssi { get; set; } = -127;
    [JsonPropertyName("last_seen_age_ms")] public long LastSeenAgeMs { get; set; } = -1;
    [JsonPropertyName("has_active_grant")] public bool HasActiveGrant { get; set; }
    [JsonPropertyName("last_unwrap_rtt_ms")] public long LastUnwrapRttMs { get; set; } = -1;
    [JsonPropertyName("last_event")] public string LastEvent { get; set; } = "";
    [JsonPropertyName("devices")] public List<WatchKeyDeviceLiveStatus> Devices { get; set; } = new();
}

public sealed class WatchKeyGlobalSettings
{
    [JsonPropertyName("auto_lock")] public bool AutoLock { get; set; }
    [JsonPropertyName("auto_lock_idle_sec")] public int AutoLockIdleSec { get; set; } = 15;
    [JsonPropertyName("auto_submit")] public bool AutoSubmit { get; set; } = true;
    [JsonPropertyName("post_lock_cooldown_sec")] public int PostLockCooldownSec { get; set; } = 5;
    [JsonPropertyName("retry_cooldown_sec")] public int RetryCooldownSec { get; set; } = 3;
    [JsonPropertyName("grant_ttl_sec")] public int GrantTtlSec { get; set; } = 15;
    [JsonPropertyName("max_rtt_ms_silent")] public int MaxRttMsSilent { get; set; } = 2000;
    [JsonPropertyName("max_rtt_ms_confirmed")] public int MaxRttMsConfirmed { get; set; } = 15000;
    [JsonPropertyName("max_rtt_ms_biometric")] public int MaxRttMsBiometric { get; set; } = 20000;
    [JsonPropertyName("watch_confirm_timeout_sec")] public int WatchConfirmTimeoutSec { get; set; } = 12;
}

public sealed class WatchKeyDeviceEntry
{
    [JsonPropertyName("device_id")] public string DeviceId { get; set; } = "";
    [JsonPropertyName("name")] public string Name { get; set; } = "WatchKey Watch";
    [JsonPropertyName("device_type")] public string DeviceType { get; set; } = "watch";
    [JsonPropertyName("transport")] public string Transport { get; set; } = "rfcomm";
    [JsonPropertyName("address")] public string Address { get; set; } = "";
    [JsonPropertyName("identity_fingerprint")] public string IdentityFingerprint { get; set; } = "";
    [JsonPropertyName("id_pub_file")] public string IdPubFile { get; set; } = "";
    [JsonPropertyName("vault_pub_file")] public string VaultPubFile { get; set; } = "";
    [JsonPropertyName("enabled")] public bool Enabled { get; set; } = true;
    [JsonPropertyName("priority")] public int Priority { get; set; } = 10;
    [JsonPropertyName("unlock_policy")] public string UnlockPolicy { get; set; } = "silent_or_confirm";
    [JsonPropertyName("near_rssi")] public int NearRssi { get; set; } = -62;
    [JsonPropertyName("far_rssi")] public int FarRssi { get; set; } = -80;
    [JsonPropertyName("near_samples")] public int NearSamples { get; set; } = 2;
    [JsonPropertyName("far_samples")] public int FarSamples { get; set; } = 4;
    [JsonPropertyName("far_timeout_sec")] public int FarTimeoutSec { get; set; } = 10;
    [JsonPropertyName("lock_grace_sec")] public int LockGraceSec { get; set; } = 3;
    [JsonPropertyName("participates_auto_lock")] public bool ParticipatesAutoLock { get; set; } = true;
}

public sealed class WatchKeyDeviceRegistry
{
    [JsonPropertyName("schema_version")] public int SchemaVersion { get; set; } = 1;
    [JsonPropertyName("global")] public WatchKeyGlobalSettings Global { get; set; } = new();
    [JsonPropertyName("devices")] public List<WatchKeyDeviceEntry> Devices { get; set; } = new();
}

public static class WatchKeyBackend
{
    public const string ServiceName = "WatchKeyService";
    public const string AutoStartTaskName = "WatchKeyManagerTray";
    public const string InstallDir = @"C:\Program Files\WatchKey";
    public const string DataDir = @"C:\ProgramData\WatchKey";
    public const string DevicesJsonPath = @"C:\ProgramData\WatchKey\devices.json";
    public const string ConfigPath = @"C:\ProgramData\WatchKey\config.ini";
    public const string StatusPath = @"C:\ProgramData\WatchKey\status.json";
    public const string UserInputPath = @"C:\ProgramData\WatchKey\user-input.json";
    public const string VaultPath = @"C:\ProgramData\WatchKey\vault.bin";
    public const string IdPubPath = @"C:\ProgramData\WatchKey\watchkey_public_key.der";
    public const string VaultPubPath = @"C:\ProgramData\WatchKey\watchkey_vault_pubkey.der";
    public const string ServiceLogPath = @"C:\ProgramData\WatchKey\watchkey-service.log";
    public const string CpLogPath = @"C:\ProgramData\WatchKey\watchkey-cp.log";
    public const string EmergencyFlagPath = @"C:\ProgramData\WatchKey\emergency-disabled.flag";
    public const string CpCrashGuardPath = @"C:\ProgramData\WatchKey\cp-crash-guard.dat";
    public const string ProviderClsid = "{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}";

    private static readonly Regex BtAddrRegex = new(@"^([0-9A-Fa-f]{2}[:-]){5}[0-9A-Fa-f]{2}$|^[0-9A-Fa-f]{12}$", RegexOptions.Compiled);
    private static readonly Regex UsernameRegex = new(@"^[^\r\n\t""<>|*?\\/]{1,120}$", RegexOptions.Compiled);

    private static readonly object TrayIconLock = new();
    private static readonly Dictionary<(bool Light, bool Connected), Icon> TrayIconCache = new();

    #region Native Win32 Interop (SCM / GDI / DWM)

    private const uint SC_MANAGER_CONNECT = 0x0001;
    private const uint SERVICE_QUERY_STATUS = 0x0004;
    private const uint SERVICE_START = 0x0010;
    private const uint SERVICE_STOP = 0x0020;
    private const uint SERVICE_PAUSE_CONTINUE = 0x0040;
    private const uint SERVICE_CONTROL_STOP = 0x00000001;
    private const uint SERVICE_CONTROL_PARAMCHANGE = 0x00000006;

    private const uint SERVICE_STOPPED = 0x00000001;
    private const uint SERVICE_START_PENDING = 0x00000002;
    private const uint SERVICE_STOP_PENDING = 0x00000003;
    private const uint SERVICE_RUNNING = 0x00000004;

    [StructLayout(LayoutKind.Sequential)]
    private struct SERVICE_STATUS
    {
        public uint dwServiceType;
        public uint dwCurrentState;
        public uint dwControlsAccepted;
        public uint dwWin32ExitCode;
        public uint dwServiceSpecificExitCode;
        public uint dwCheckPoint;
        public uint dwWaitHint;
    }

    [DllImport("advapi32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern IntPtr OpenSCManagerW(string? lpMachineName, string? lpDatabaseName, uint dwDesiredAccess);

    [DllImport("advapi32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern IntPtr OpenServiceW(IntPtr hSCManager, string lpServiceName, uint dwDesiredAccess);

    [DllImport("advapi32.dll", SetLastError = true)]
    private static extern bool QueryServiceStatus(IntPtr hService, out SERVICE_STATUS lpServiceStatus);

    [DllImport("advapi32.dll", SetLastError = true)]
    private static extern bool StartServiceW(IntPtr hService, uint dwNumServiceArgs, IntPtr lpServiceArgVectors);

    [DllImport("advapi32.dll", SetLastError = true)]
    private static extern bool ControlService(IntPtr hService, uint dwControl, out SERVICE_STATUS lpServiceStatus);

    [DllImport("advapi32.dll", SetLastError = true)]
    private static extern bool CloseServiceHandle(IntPtr hSCObject);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern bool DestroyIcon(IntPtr hIcon);

    [DllImport("dwmapi.dll")]
    private static extern int DwmSetWindowAttribute(IntPtr hwnd, int attr, ref int attrValue, int attrSize);

    [StructLayout(LayoutKind.Sequential)]
    private struct LASTINPUTINFO
    {
        public uint cbSize;
        public uint dwTime;
    }

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool GetLastInputInfo(ref LASTINPUTINFO plii);

    public static void WriteUserInputTelemetry()
    {
        try
        {
            var lii = new LASTINPUTINFO { cbSize = (uint)Marshal.SizeOf<LASTINPUTINFO>() };
            if (!GetLastInputInfo(ref lii)) return;
            uint idleMs = unchecked((uint)Environment.TickCount - lii.dwTime);
            long tickMs = Environment.TickCount64;
            int sessionId = Process.GetCurrentProcess().SessionId;

            Directory.CreateDirectory(DataDir);
            string json = $"{{\"session_id\":{sessionId},\"idle_ms\":{idleMs},\"tick_ms\":{tickMs}}}\n";
            string tmp = UserInputPath + ".tmp";
            File.WriteAllText(tmp, json, new UTF8Encoding(false));
            File.Move(tmp, UserInputPath, overwrite: true);
        }
        catch { }
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct BLUETOOTH_DEVICE_SEARCH_PARAMS
    {
        public uint dwSize;
        [MarshalAs(UnmanagedType.Bool)] public bool fReturnAuthenticated;
        [MarshalAs(UnmanagedType.Bool)] public bool fReturnRemembered;
        [MarshalAs(UnmanagedType.Bool)] public bool fReturnUnknown;
        [MarshalAs(UnmanagedType.Bool)] public bool fReturnConnected;
        [MarshalAs(UnmanagedType.Bool)] public bool fIssueInquiry;
        public byte cTimeoutMultiplier;
        public IntPtr hRadio;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct SYSTEMTIME
    {
        public ushort wYear, wMonth, wDayOfWeek, wDay, wHour, wMinute, wSecond, wMilliseconds;
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private struct BLUETOOTH_DEVICE_INFO
    {
        public uint dwSize;
        public ulong Address;
        public uint ulClassofDevice;
        [MarshalAs(UnmanagedType.Bool)] public bool fConnected;
        [MarshalAs(UnmanagedType.Bool)] public bool fRemembered;
        [MarshalAs(UnmanagedType.Bool)] public bool fAuthenticated;
        public SYSTEMTIME stLastSeen;
        public SYSTEMTIME stLastUsed;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 248)]
        public string szName;
    }

    [DllImport("bthprops.cpl", SetLastError = true)]
    private static extern IntPtr BluetoothFindFirstDevice(
        ref BLUETOOTH_DEVICE_SEARCH_PARAMS pbtsp,
        ref BLUETOOTH_DEVICE_INFO pbtdi);

    [DllImport("bthprops.cpl", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool BluetoothFindNextDevice(
        IntPtr hFind,
        ref BLUETOOTH_DEVICE_INFO pbtdi);

    [DllImport("bthprops.cpl", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool BluetoothFindDeviceClose(IntPtr hFind);

    public static List<(string Name, string Address)> GetPairedBluetoothDevices()
    {
        var list = new List<(string Name, string Address)>();
        try
        {
            var search = new BLUETOOTH_DEVICE_SEARCH_PARAMS
            {
                dwSize = (uint)Marshal.SizeOf<BLUETOOTH_DEVICE_SEARCH_PARAMS>(),
                fReturnAuthenticated = true,
                fReturnRemembered = true,
                fReturnUnknown = false,
                fReturnConnected = true,
                fIssueInquiry = false,
                cTimeoutMultiplier = 0,
                hRadio = IntPtr.Zero
            };
            var info = new BLUETOOTH_DEVICE_INFO
            {
                dwSize = (uint)Marshal.SizeOf<BLUETOOTH_DEVICE_INFO>(),
                szName = string.Empty
            };

            IntPtr hFind = BluetoothFindFirstDevice(ref search, ref info);
            if (hFind == IntPtr.Zero) return list;
            try
            {
                var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                do
                {
                    if (!info.fAuthenticated) continue;
                    string mac = FormatBtAddress(info.Address);
                    if (seen.Add(mac))
                    {
                        string name = string.IsNullOrWhiteSpace(info.szName) ? "未知蓝牙设备" : info.szName.Trim();
                        list.Add((name, mac));
                    }
                    info.dwSize = (uint)Marshal.SizeOf<BLUETOOTH_DEVICE_INFO>();
                } while (BluetoothFindNextDevice(hFind, ref info));
            }
            finally
            {
                BluetoothFindDeviceClose(hFind);
            }
        }
        catch { }
        return list;
    }

    private static string FormatBtAddress(ulong addr)
    {
        return string.Format(
            "{0:X2}:{1:X2}:{2:X2}:{3:X2}:{4:X2}:{5:X2}",
            (addr >> 40) & 0xFF,
            (addr >> 32) & 0xFF,
            (addr >> 24) & 0xFF,
            (addr >> 16) & 0xFF,
            (addr >> 8) & 0xFF,
            addr & 0xFF);
    }

    #endregion

    public static bool IsValidBtAddr(string? addr) =>
        !string.IsNullOrWhiteSpace(addr) && BtAddrRegex.IsMatch(addr.Trim());

    public static bool IsValidUsername(string? user) =>
        !string.IsNullOrWhiteSpace(user) && UsernameRegex.IsMatch(user.Trim());

    public static void ApplyWin11Styling(IntPtr hwnd, bool darkMode)
    {
        try
        {
            int dark = darkMode ? 1 : 0;
            DwmSetWindowAttribute(hwnd, 20, ref dark, sizeof(int));
            int corner = 2;
            DwmSetWindowAttribute(hwnd, 33, ref corner, sizeof(int));
            int backdrop = 2;
            DwmSetWindowAttribute(hwnd, 38, ref backdrop, sizeof(int));
        }
        catch { }
    }

    public static bool IsSystemDarkTheme()
    {
        try
        {
            using var key = Registry.CurrentUser.OpenSubKey(@"Software\Microsoft\Windows\CurrentVersion\Themes\Personalize");
            if (key?.GetValue("AppsUseLightTheme") is int v)
            {
                return v == 0;
            }
        }
        catch { }
        return true;
    }

    public static string ResolveToolPath(string fileName)
    {
        string installed = Path.Combine(InstallDir, fileName);
        if (File.Exists(installed)) return installed;

        string nextToExe = Path.Combine(AppContext.BaseDirectory, fileName);
        if (File.Exists(nextToExe)) return nextToExe;

        return installed;
    }

    public static WatchKeyConfig LoadConfig()
    {
        var cfg = new WatchKeyConfig();
        if (!File.Exists(ConfigPath)) return cfg;

        // StreamReader with detectEncodingFromByteOrderMarks handles both UTF-16LE (BOM) and legacy ASCII/UTF-8.
        foreach (var rawLine in File.ReadAllLines(ConfigPath))
        {
            var line = rawLine.Trim();
            if (string.IsNullOrEmpty(line) || line.StartsWith(';') || line.StartsWith('#') || line.StartsWith('['))
                continue;
            int eq = line.IndexOf('=');
            if (eq <= 0) continue;
            string k = line[..eq].Trim().ToLowerInvariant();
            string v = line[(eq + 1)..].Trim();

            switch (k)
            {
                case "watch_bt_addr": cfg.WatchBtAddr = v; break;
                case "near_rssi": if (int.TryParse(v, out int nr)) cfg.NearRssi = nr; break;
                case "preconnect_rssi": if (int.TryParse(v, out int pr)) cfg.PreconnectRssi = pr; break;
                case "far_rssi": if (int.TryParse(v, out int fr)) cfg.FarRssi = fr; break;
                case "near_samples": if (int.TryParse(v, out int ns)) cfg.NearSamples = ns; break;
                case "far_samples": if (int.TryParse(v, out int fs)) cfg.FarSamples = fs; break;
                case "far_timeout_sec": if (int.TryParse(v, out int ft)) cfg.FarTimeoutSec = ft; break;
                case "lock_grace_sec": if (int.TryParse(v, out int lg)) cfg.LockGraceSec = lg; break;
                case "auto_lock_idle_sec": if (int.TryParse(v, out int ali)) cfg.AutoLockIdleSec = ali; break;
                case "post_lock_cooldown_sec": if (int.TryParse(v, out int plc)) cfg.PostLockCooldownSec = plc; break;
                case "retry_cooldown_sec": if (int.TryParse(v, out int rc)) cfg.RetryCooldownSec = rc; break;
                case "grant_ttl_sec": if (int.TryParse(v, out int gt)) cfg.GrantTtlSec = gt; break;
                case "max_rtt_ms": if (int.TryParse(v, out int mr)) cfg.MaxRttMs = mr; break;
                case "auto_lock": cfg.AutoLock = v == "1" || v.Equals("true", StringComparison.OrdinalIgnoreCase); break;
                case "auto_submit": cfg.AutoSubmit = v == "1" || v.Equals("true", StringComparison.OrdinalIgnoreCase); break;
                case "id_pub_path": cfg.IdPubPath = v; break;
                case "vault_path": cfg.VaultPath = v; break;
            }
        }
        return cfg;
    }

    public static void SaveConfig(WatchKeyConfig cfg)
    {
        Directory.CreateDirectory(DataDir);
        var sb = new StringBuilder();
        sb.AppendLine("[WatchKey]");
        sb.AppendLine($"watch_bt_addr={cfg.WatchBtAddr.Trim()}");
        sb.AppendLine($"near_rssi={cfg.NearRssi}");
        sb.AppendLine($"preconnect_rssi={cfg.NearRssi - 10}");
        sb.AppendLine($"far_rssi={cfg.FarRssi}");
        sb.AppendLine($"near_samples={cfg.NearSamples}");
        sb.AppendLine($"far_samples={cfg.FarSamples}");
        sb.AppendLine($"far_timeout_sec={cfg.FarTimeoutSec}");
        sb.AppendLine($"lock_grace_sec={cfg.LockGraceSec}");
        sb.AppendLine($"auto_lock_idle_sec={cfg.AutoLockIdleSec}");
        sb.AppendLine($"post_lock_cooldown_sec={cfg.PostLockCooldownSec}");
        sb.AppendLine($"retry_cooldown_sec={cfg.RetryCooldownSec}");
        sb.AppendLine($"grant_ttl_sec={cfg.GrantTtlSec}");
        sb.AppendLine($"max_rtt_ms={cfg.MaxRttMs}");
        sb.AppendLine($"auto_lock={(cfg.AutoLock ? 1 : 0)}");
        sb.AppendLine($"auto_submit={(cfg.AutoSubmit ? 1 : 0)}");
        sb.AppendLine($"id_pub_path={cfg.IdPubPath}");
        sb.AppendLine($"vault_path={cfg.VaultPath}");
        // Win32 GetPrivateProfileStringW requires UTF-16LE with BOM for non-ASCII path safety.
        File.WriteAllText(ConfigPath, sb.ToString(), Encoding.Unicode);
    }

    private static readonly JsonSerializerOptions RegistryJsonOptions = new()
    {
        WriteIndented = true
    };

    public static WatchKeyDeviceRegistry LoadRegistry()
    {
        try
        {
            if (File.Exists(DevicesJsonPath))
            {
                string json = File.ReadAllText(DevicesJsonPath, Encoding.UTF8);
                var parsed = JsonSerializer.Deserialize<WatchKeyDeviceRegistry>(json);
                if (parsed != null)
                {
                    parsed.Devices.Sort((a, b) => a.Priority.CompareTo(b.Priority));
                    return parsed;
                }
            }
        }
        catch { }

        // Fallback from legacy config.ini
        var cfg = LoadConfig();
        var reg = new WatchKeyDeviceRegistry
        {
            Global = new WatchKeyGlobalSettings
            {
                AutoLock = cfg.AutoLock,
                AutoLockIdleSec = cfg.AutoLockIdleSec,
                AutoSubmit = cfg.AutoSubmit,
                PostLockCooldownSec = cfg.PostLockCooldownSec,
                RetryCooldownSec = cfg.RetryCooldownSec,
                GrantTtlSec = cfg.GrantTtlSec,
                MaxRttMsSilent = cfg.MaxRttMs
            }
        };
        if (!string.IsNullOrWhiteSpace(cfg.WatchBtAddr))
        {
            reg.Devices.Add(new WatchKeyDeviceEntry
            {
                DeviceId = "legacy000001",
                Name = "OPPO Watch",
                DeviceType = "watch",
                Address = cfg.WatchBtAddr,
                IdPubFile = cfg.IdPubPath,
                VaultPubFile = VaultPubPath,
                NearRssi = cfg.NearRssi,
                FarRssi = cfg.FarRssi,
                NearSamples = cfg.NearSamples,
                FarSamples = cfg.FarSamples,
                FarTimeoutSec = cfg.FarTimeoutSec,
                LockGraceSec = cfg.LockGraceSec,
                ParticipatesAutoLock = true
            });
        }
        return reg;
    }

    public static void SaveRegistry(WatchKeyDeviceRegistry reg)
    {
        Directory.CreateDirectory(DataDir);
        reg.Devices.Sort((a, b) => a.Priority.CompareTo(b.Priority));
        string json = JsonSerializer.Serialize(reg, RegistryJsonOptions);
        string tmp = DevicesJsonPath + ".tmp";
        File.WriteAllText(tmp, json, new UTF8Encoding(encoderShouldEmitUTF8Identifier: false));
        File.Move(tmp, DevicesJsonPath, overwrite: true);
    }

    public static WatchKeyLiveStatus? ReadLiveStatus()
    {
        try
        {
            if (!File.Exists(StatusPath)) return null;
            string json = File.ReadAllText(StatusPath, Encoding.UTF8);
            return JsonSerializer.Deserialize<WatchKeyLiveStatus>(json);
        }
        catch
        {
            return null;
        }
    }

    public static (bool Exists, string Status) GetServiceState()
    {
        IntPtr scm = OpenSCManagerW(null, null, SC_MANAGER_CONNECT);
        if (scm == IntPtr.Zero) return (false, "未安装");
        try
        {
            IntPtr svc = OpenServiceW(scm, ServiceName, SERVICE_QUERY_STATUS);
            if (svc == IntPtr.Zero) return (false, "未安装");
            try
            {
                if (!QueryServiceStatus(svc, out var st)) return (true, "未知");
                return st.dwCurrentState switch
                {
                    SERVICE_RUNNING => (true, "运行中"),
                    SERVICE_STOPPED => (true, "已停止"),
                    SERVICE_START_PENDING => (true, "启动中"),
                    SERVICE_STOP_PENDING => (true, "停止中"),
                    _ => (true, "未知")
                };
            }
            finally
            {
                CloseServiceHandle(svc);
            }
        }
        finally
        {
            CloseServiceHandle(scm);
        }
    }

    public static bool NotifyServiceConfigReload()
    {
        IntPtr scm = OpenSCManagerW(null, null, SC_MANAGER_CONNECT);
        if (scm == IntPtr.Zero) return false;
        try
        {
            IntPtr svc = OpenServiceW(scm, ServiceName, SERVICE_QUERY_STATUS | SERVICE_PAUSE_CONTINUE);
            if (svc == IntPtr.Zero) return false;
            try
            {
                if (!QueryServiceStatus(svc, out var st) || st.dwCurrentState != SERVICE_RUNNING)
                    return false;
                return ControlService(svc, SERVICE_CONTROL_PARAMCHANGE, out _);
            }
            finally
            {
                CloseServiceHandle(svc);
            }
        }
        finally
        {
            CloseServiceHandle(scm);
        }
    }

    private static bool WaitForServiceState(IntPtr svc, uint desiredState, int timeoutMs)
    {
        var sw = Stopwatch.StartNew();
        while (sw.ElapsedMilliseconds < timeoutMs)
        {
            if (QueryServiceStatus(svc, out var st) && st.dwCurrentState == desiredState)
                return true;
            Thread.Sleep(150);
        }
        return QueryServiceStatus(svc, out var finalSt) && finalSt.dwCurrentState == desiredState;
    }

    public static (int ExitCode, string Output) ControlService(string action)
    {
        IntPtr scm = OpenSCManagerW(null, null, SC_MANAGER_CONNECT);
        if (scm == IntPtr.Zero)
            return (Marshal.GetLastWin32Error(), "无法连接服务管理器");
        try
        {
            IntPtr svc = OpenServiceW(scm, ServiceName, SERVICE_QUERY_STATUS | SERVICE_START | SERVICE_STOP);
            if (svc == IntPtr.Zero)
                return (Marshal.GetLastWin32Error(), "未找到 WatchKeyService 服务");
            try
            {
                if (action == "stop" || action == "restart")
                {
                    if (QueryServiceStatus(svc, out var st) && st.dwCurrentState != SERVICE_STOPPED)
                    {
                        ControlService(svc, SERVICE_CONTROL_STOP, out _);
                        if (!WaitForServiceState(svc, SERVICE_STOPPED, 6000))
                            return (-1, "停止服务超时");
                    }
                    if (action == "stop")
                        return (0, "已停止");
                }

                if (action == "start" || action == "restart")
                {
                    if (QueryServiceStatus(svc, out var st) && st.dwCurrentState == SERVICE_RUNNING)
                        return (0, "运行中");
                    if (!StartServiceW(svc, 0, IntPtr.Zero))
                    {
                        int err = Marshal.GetLastWin32Error();
                        if (err != 1056) // ERROR_SERVICE_ALREADY_RUNNING
                            return (err, $"启动服务失败 (err={err})");
                    }
                    return WaitForServiceState(svc, SERVICE_RUNNING, 6000)
                        ? (0, "已启动")
                        : (-1, "启动服务超时");
                }

                return (-1, $"不支持的操作: {action}");
            }
            finally
            {
                CloseServiceHandle(svc);
            }
        }
        finally
        {
            CloseServiceHandle(scm);
        }
    }

    public static bool IsCredentialProviderRegistered()
    {
        try
        {
            using var cpKey = Registry.LocalMachine.OpenSubKey($@"SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\{ProviderClsid}");
            using var inprocKey = Registry.LocalMachine.OpenSubKey($@"SOFTWARE\Classes\CLSID\{ProviderClsid}\InprocServer32");
            return cpKey != null && inprocKey != null;
        }
        catch
        {
            return false;
        }
    }

    public static void RegisterCredentialProvider()
    {
        string dllPath = ResolveToolPath("WatchKeyCredentialProvider.dll");
        if (!File.Exists(dllPath))
            throw new FileNotFoundException($"未找到 WatchKeyCredentialProvider.dll: {dllPath}");

        using (var clsidKey = Registry.LocalMachine.CreateSubKey($@"SOFTWARE\Classes\CLSID\{ProviderClsid}"))
        {
            clsidKey.SetValue("", "WatchKey Bluetooth Credential Provider");
        }
        using (var inprocKey = Registry.LocalMachine.CreateSubKey($@"SOFTWARE\Classes\CLSID\{ProviderClsid}\InprocServer32"))
        {
            inprocKey.SetValue("", dllPath);
            inprocKey.SetValue("ThreadingModel", "Apartment");
        }
        using (var cpKey = Registry.LocalMachine.CreateSubKey($@"SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\{ProviderClsid}"))
        {
            cpKey.SetValue("", "WatchKey Bluetooth Credential Provider");
        }
    }

    public static void UnregisterCredentialProvider()
    {
        try { Registry.LocalMachine.DeleteSubKeyTree($@"SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\{ProviderClsid}", false); } catch { }
        try { Registry.LocalMachine.DeleteSubKeyTree($@"SOFTWARE\Classes\CLSID\{ProviderClsid}", false); } catch { }
    }

    public static bool IsEmergencyDisabled()
    {
        try { return File.Exists(EmergencyFlagPath); } catch { return false; }
    }

    public static bool IsCrashGuardTripped()
    {
        try
        {
            if (!File.Exists(CpCrashGuardPath)) return false;
            byte[] bytes = File.ReadAllBytes(CpCrashGuardPath);
            if (bytes.Length < 8) return false;
            uint magic = BitConverter.ToUInt32(bytes, 0);
            uint pendingCount = BitConverter.ToUInt32(bytes, 4);
            return magic == 0x574B4347u && pendingCount >= 2u;
        }
        catch
        {
            return false;
        }
    }

    public static void RecoverFromEmergencyDisable()
    {
        try { if (File.Exists(EmergencyFlagPath)) File.Delete(EmergencyFlagPath); } catch { }
        try { if (File.Exists(CpCrashGuardPath)) File.Delete(CpCrashGuardPath); } catch { }
        RegisterCredentialProvider();
        var (exists, status) = GetServiceState();
        bool running = string.Equals(status, "Running", StringComparison.OrdinalIgnoreCase);
        if (exists && !running)
        {
            ControlService("start");
        }
        else if (running)
        {
            NotifyServiceConfigReload();
        }
    }

    public static bool IsAutoStartEnabled()
    {
        try
        {
            var (rc, _, _) = RunProcess("schtasks.exe", new[] { "/Query", "/TN", AutoStartTaskName }, timeoutMs: 5000);
            return rc == 0;
        }
        catch { return false; }
    }

    public static void SetAutoStart(bool enable)
    {
        // Always clean up legacy HKCU Run entry (blocked silently by Windows UAC for requireAdministrator apps)
        try
        {
            using var key = Registry.CurrentUser.OpenSubKey(@"Software\Microsoft\Windows\CurrentVersion\Run", writable: true);
            key?.DeleteValue("WatchKeyManager", false);
        }
        catch { }

        if (!enable)
        {
            RunProcess("schtasks.exe", new[] { "/Delete", "/F", "/TN", AutoStartTaskName }, timeoutMs: 5000);
            return;
        }

        string trayExe = ResolveToolPath("WatchKeyTray.exe");
        string escapedExe = System.Security.SecurityElement.Escape(trayExe) ?? trayExe;
        string userId = System.Security.SecurityElement.Escape($@"{Environment.UserDomainName}\{Environment.UserName}") ?? Environment.UserName;

        string xml = $"""
<?xml version="1.0" encoding="UTF-16"?>
<Task version="1.2" xmlns="http://schemas.microsoft.com/windows/2004/02/mit/task">
  <Triggers>
    <LogonTrigger>
      <Enabled>true</Enabled>
      <UserId>{userId}</UserId>
    </LogonTrigger>
  </Triggers>
  <Principals>
    <Principal id="Author">
      <UserId>{userId}</UserId>
      <LogonType>InteractiveToken</LogonType>
      <RunLevel>HighestAvailable</RunLevel>
    </Principal>
  </Principals>
  <Settings>
    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>
    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>
    <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>
    <AllowHardTerminate>true</AllowHardTerminate>
    <StartWhenAvailable>true</StartWhenAvailable>
    <ExecutionTimeLimit>PT0S</ExecutionTimeLimit>
    <Enabled>true</Enabled>
  </Settings>
  <Actions Context="Author">
    <Exec>
      <Command>{escapedExe}</Command>
    </Exec>
  </Actions>
</Task>
""";

        string tmpXml = Path.Combine(Path.GetTempPath(), $"watchkey_autostart_{Environment.ProcessId}.xml");
        try
        {
            File.WriteAllText(tmpXml, xml, Encoding.Unicode);
            var (rc, _, stderr) = RunProcess("schtasks.exe", new[] { "/Create", "/F", "/TN", AutoStartTaskName, "/XML", tmpXml }, timeoutMs: 8000);
            if (rc != 0)
            {
                throw new InvalidOperationException(string.IsNullOrWhiteSpace(stderr) ? $"创建开机自启计划任务失败 (rc={rc})" : stderr);
            }
        }
        finally
        {
            try { if (File.Exists(tmpXml)) File.Delete(tmpXml); } catch { }
        }
    }

    public static (int ExitCode, string StdOut, string StdErr) RunVaultCli(
        IEnumerable<string> arguments, char[]? stdinSecret = null)
    {
        string cli = ResolveToolPath("WatchKeyVaultCli.exe");
        if (!File.Exists(cli))
            return (-1, "", $"未找到 WatchKeyVaultCli.exe: {cli}");
        return RunProcess(cli, arguments, stdinSecret, 25000);
    }

    public static string ReadLogTail(string path, int maxLines = 120)
    {
        try
        {
            if (!File.Exists(path)) return "(日志文件尚不存在)";
            const int tailBytes = 16 * 1024;
            using var fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite);
            bool truncated = fs.Length > tailBytes;
            if (truncated)
            {
                fs.Seek(-tailBytes, SeekOrigin.End);
            }
            using var sr = new StreamReader(fs, Encoding.UTF8, detectEncodingFromByteOrderMarks: true);
            if (truncated)
            {
                // Discard first partial line after seeking into middle of file.
                sr.ReadLine();
            }
            var lines = new List<string>();
            while (!sr.EndOfStream)
            {
                var l = sr.ReadLine();
                if (l != null) lines.Add(l);
            }
            if (lines.Count > maxLines)
                lines = lines.GetRange(lines.Count - maxLines, maxLines);
            return string.Join(Environment.NewLine, lines);
        }
        catch (Exception ex)
        {
            return $"(读取日志失败: {ex.Message})";
        }
    }

    public static (int ExitCode, string StdOut, string StdErr) RunProcess(
        string fileName, IEnumerable<string> arguments, char[]? stdinSecret = null, int timeoutMs = 15000)
    {
        using var p = new Process();
        var psi = new ProcessStartInfo
        {
            FileName = fileName,
            UseShellExecute = false,
            CreateNoWindow = true,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            RedirectStandardInput = stdinSecret != null,
        };
        foreach (var arg in arguments)
        {
            psi.ArgumentList.Add(arg);
        }
        p.StartInfo = psi;
        p.Start();

        if (stdinSecret != null)
        {
            try
            {
                p.StandardInput.Write(stdinSecret);
                p.StandardInput.WriteLine();
                p.StandardInput.Flush();
                p.StandardInput.Close();
            }
            finally
            {
                Array.Clear(stdinSecret, 0, stdinSecret.Length);
            }
        }

        var stdoutTask = p.StandardOutput.ReadToEndAsync();
        var stderrTask = p.StandardError.ReadToEndAsync();
        if (!p.WaitForExit(timeoutMs))
        {
            try { p.Kill(true); } catch { }
            return (-2, "", "执行超时");
        }
        string stdout = stdoutTask.GetAwaiter().GetResult();
        string stderr = stderrTask.GetAwaiter().GetResult();
        return (p.ExitCode, stdout.Trim(), stderr.Trim());
    }

    public static bool IsSystemTaskbarLight()
    {
        try
        {
            using var key = Registry.CurrentUser.OpenSubKey(@"Software\Microsoft\Windows\CurrentVersion\Themes\Personalize");
            if (key?.GetValue("SystemUsesLightTheme") is int v)
            {
                return v == 1;
            }
        }
        catch { }
        return true;
    }

    public static Icon GetCachedWatchTrayIcon(bool connected)
    {
        bool lightTaskbar = IsSystemTaskbarLight();
        var key = (lightTaskbar, connected);
        lock (TrayIconLock)
        {
            if (TrayIconCache.TryGetValue(key, out var cached))
            {
                return cached;
            }
            var icon = BuildWatchTrayIcon(lightTaskbar, connected);
            TrayIconCache[key] = icon;
            return icon;
        }
    }

    public static void DisposeCachedTrayIcons()
    {
        lock (TrayIconLock)
        {
            foreach (var icon in TrayIconCache.Values)
            {
                try { icon.Dispose(); } catch { }
            }
            TrayIconCache.Clear();
        }
    }

    private static Icon BuildWatchTrayIcon(bool lightTaskbar, bool connected)
    {
        var strokeColor = lightTaskbar
            ? (connected ? Color.FromArgb(255, 20, 20, 24) : Color.FromArgb(150, 20, 20, 24))
            : (connected ? Color.FromArgb(255, 255, 255, 255) : Color.FromArgb(155, 255, 255, 255));

        using var bmp = new Bitmap(32, 32, System.Drawing.Imaging.PixelFormat.Format32bppArgb);
        using (var g = Graphics.FromImage(bmp))
        {
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.PixelOffsetMode = PixelOffsetMode.HighQuality;
            g.Clear(Color.Transparent);

            using var pen = new Pen(strokeColor, 2.6f)
            {
                StartCap = LineCap.Round,
                EndCap = LineCap.Round,
                LineJoin = LineJoin.Round
            };
            using var thinPen = new Pen(strokeColor, 2.2f)
            {
                StartCap = LineCap.Round,
                EndCap = LineCap.Round,
                LineJoin = LineJoin.Round
            };

            g.DrawLine(pen, 11.5f, 2.0f, 20.5f, 2.0f);
            g.DrawLine(pen, 11.5f, 2.5f, 11.5f, 6.2f);
            g.DrawLine(pen, 20.5f, 2.5f, 20.5f, 6.2f);

            g.DrawLine(pen, 11.5f, 30.0f, 20.5f, 30.0f);
            g.DrawLine(pen, 11.5f, 25.8f, 11.5f, 29.5f);
            g.DrawLine(pen, 20.5f, 25.8f, 20.5f, 29.5f);

            g.DrawEllipse(pen, 6.0f, 6.0f, 20.0f, 20.0f);

            g.DrawArc(thinPen, 13.0f, 10.6f, 6.0f, 5.2f, 180, 155);
            g.DrawRectangle(thinPen, 12.0f, 15.5f, 8.0f, 5.8f);

            g.DrawArc(thinPen, 1.2f, 7.5f, 12.0f, 17.0f, 142, 76);
            g.DrawArc(thinPen, 18.8f, 7.5f, 12.0f, 17.0f, -38, 76);
        }

        IntPtr hIcon = bmp.GetHicon();
        try
        {
            using var temp = Icon.FromHandle(hIcon);
            return (Icon)temp.Clone();
        }
        finally
        {
            DestroyIcon(hIcon);
        }
    }
}
