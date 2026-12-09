using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;
using Microsoft.Win32;

namespace WatchKeyManager;

public sealed class WatchKeyConfig
{
    public string WatchBtAddr { get; set; } = "04:24:05:2A:E6:AC";
    public int NearRssi { get; set; } = -62;
    public int PreconnectRssi { get; set; } = -72;
    public int FarRssi { get; set; } = -80;
    public int NearSamples { get; set; } = 2;
    public int FarSamples { get; set; } = 4;
    public int FarTimeoutSec { get; set; } = 10;
    public int LockGraceSec { get; set; } = 3;
    public int PostLockCooldownSec { get; set; } = 5;
    public int RetryCooldownSec { get; set; } = 3;
    public int GrantTtlSec { get; set; } = 15;
    public int MaxRttMs { get; set; } = 2000;
    public bool AutoLock { get; set; } = false;
    public bool AutoSubmit { get; set; } = true;
    public string IdPubPath { get; set; } = @"C:\ProgramData\WatchKey\watchkey_public_key.der";
    public string VaultPath { get; set; } = @"C:\ProgramData\WatchKey\vault.bin";
}

public sealed class WatchKeyLiveStatus
{
    [JsonPropertyName("updated_at")] public string UpdatedAt { get; set; } = "";
    [JsonPropertyName("pid")] public int Pid { get; set; }
    [JsonPropertyName("session_id")] public uint SessionId { get; set; }
    [JsonPropertyName("session_locked")] public bool SessionLocked { get; set; }
    [JsonPropertyName("ble_status")] public int BleStatus { get; set; } = -1;
    [JsonPropertyName("raw_rssi")] public int RawRssi { get; set; } = -127;
    [JsonPropertyName("smoothed_rssi")] public int SmoothedRssi { get; set; } = -127;
    [JsonPropertyName("last_seen_age_ms")] public long LastSeenAgeMs { get; set; } = -1;
    [JsonPropertyName("has_active_grant")] public bool HasActiveGrant { get; set; }
    [JsonPropertyName("last_unwrap_rtt_ms")] public long LastUnwrapRttMs { get; set; } = -1;
    [JsonPropertyName("last_event")] public string LastEvent { get; set; } = "";
}

public static class WatchKeyBackend
{
    public const string ServiceName = "WatchKeyService";
    public const string InstallDir = @"C:\Program Files\WatchKey";
    public const string DataDir = @"C:\ProgramData\WatchKey";
    public const string ConfigPath = @"C:\ProgramData\WatchKey\config.ini";
    public const string StatusPath = @"C:\ProgramData\WatchKey\status.json";
    public const string VaultPath = @"C:\ProgramData\WatchKey\vault.bin";
    public const string IdPubPath = @"C:\ProgramData\WatchKey\watchkey_public_key.der";
    public const string VaultPubPath = @"C:\ProgramData\WatchKey\watchkey_vault_pubkey.der";
    public const string ServiceLogPath = @"C:\ProgramData\WatchKey\watchkey-service.log";
    public const string CpLogPath = @"C:\ProgramData\WatchKey\watchkey-cp.log";
    public const string ProviderClsid = "{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}";

    [DllImport("dwmapi.dll")]
    private static extern int DwmSetWindowAttribute(IntPtr hwnd, int attr, ref int attrValue, int attrSize);

    public static void ApplyWin11Styling(IntPtr hwnd, bool darkMode)
    {
        try
        {
            int dark = darkMode ? 1 : 0;
            DwmSetWindowAttribute(hwnd, 20, ref dark, sizeof(int)); // DWMWA_USE_IMMERSIVE_DARK_MODE
            int corner = 2; // DWMWCP_ROUND
            DwmSetWindowAttribute(hwnd, 33, ref corner, sizeof(int)); // DWMWA_WINDOW_CORNER_PREFERENCE
            int backdrop = 2; // DWMSBT_MAINWINDOW (Mica)
            DwmSetWindowAttribute(hwnd, 38, ref backdrop, sizeof(int)); // DWMWA_SYSTEMBACKDROP_TYPE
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
        sb.AppendLine($"preconnect_rssi={cfg.PreconnectRssi}");
        sb.AppendLine($"far_rssi={cfg.FarRssi}");
        sb.AppendLine($"near_samples={cfg.NearSamples}");
        sb.AppendLine($"far_samples={cfg.FarSamples}");
        sb.AppendLine($"far_timeout_sec={cfg.FarTimeoutSec}");
        sb.AppendLine($"lock_grace_sec={cfg.LockGraceSec}");
        sb.AppendLine($"post_lock_cooldown_sec={cfg.PostLockCooldownSec}");
        sb.AppendLine($"retry_cooldown_sec={cfg.RetryCooldownSec}");
        sb.AppendLine($"grant_ttl_sec={cfg.GrantTtlSec}");
        sb.AppendLine($"max_rtt_ms={cfg.MaxRttMs}");
        sb.AppendLine($"auto_lock={(cfg.AutoLock ? 1 : 0)}");
        sb.AppendLine($"auto_submit={(cfg.AutoSubmit ? 1 : 0)}");
        sb.AppendLine($"id_pub_path={cfg.IdPubPath}");
        sb.AppendLine($"vault_path={cfg.VaultPath}");
        File.WriteAllText(ConfigPath, sb.ToString(), Encoding.ASCII);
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
        var (rc, stdout, _) = RunProcess("sc.exe", $"query {ServiceName}");
        if (rc != 0) return (false, "未安装");
        if (stdout.Contains("RUNNING", StringComparison.OrdinalIgnoreCase)) return (true, "运行中");
        if (stdout.Contains("STOPPED", StringComparison.OrdinalIgnoreCase)) return (true, "已停止");
        if (stdout.Contains("START_PENDING", StringComparison.OrdinalIgnoreCase)) return (true, "启动中");
        if (stdout.Contains("STOP_PENDING", StringComparison.OrdinalIgnoreCase)) return (true, "停止中");
        return (true, "未知");
    }

    public static (int ExitCode, string Output) ControlService(string action)
    {
        if (action == "restart")
        {
            RunProcess("sc.exe", $"stop {ServiceName}");
            Thread.Sleep(700);
            var (rc, o, e) = RunProcess("sc.exe", $"start {ServiceName}");
            return (rc, string.IsNullOrWhiteSpace(e) ? o : $"{o}\n{e}");
        }
        var res = RunProcess("sc.exe", $"{action} {ServiceName}");
        return (res.ExitCode, string.IsNullOrWhiteSpace(res.StdErr) ? res.StdOut : $"{res.StdOut}\n{res.StdErr}");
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

    public static bool IsAutoStartEnabled()
    {
        try
        {
            using var key = Registry.CurrentUser.OpenSubKey(@"Software\Microsoft\Windows\CurrentVersion\Run");
            return key?.GetValue("WatchKeyManager") is string s && !string.IsNullOrWhiteSpace(s);
        }
        catch { return false; }
    }

    public static void SetAutoStart(bool enable)
    {
        using var key = Registry.CurrentUser.CreateSubKey(@"Software\Microsoft\Windows\CurrentVersion\Run");
        if (enable)
        {
            string exe = Environment.ProcessPath ?? Path.Combine(InstallDir, "WatchKeyManager.exe");
            key.SetValue("WatchKeyManager", $"\"{exe}\" --minimized");
        }
        else
        {
            key.DeleteValue("WatchKeyManager", false);
        }
    }

    public static (int ExitCode, string StdOut, string StdErr) RunVaultCli(string arguments, string? stdinLine = null)
    {
        string cli = ResolveToolPath("WatchKeyVaultCli.exe");
        if (!File.Exists(cli))
            return (-1, "", $"未找到 WatchKeyVaultCli.exe: {cli}");
        return RunProcess(cli, arguments, stdinLine, 25000);
    }

    public static string ReadLogTail(string path, int maxLines = 120)
    {
        try
        {
            if (!File.Exists(path)) return "(日志文件尚不存在)";
            using var fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite);
            using var sr = new StreamReader(fs, Encoding.UTF8);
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
        string fileName, string arguments, string? stdinLine = null, int timeoutMs = 15000)
    {
        using var p = new Process();
        p.StartInfo = new ProcessStartInfo
        {
            FileName = fileName,
            Arguments = arguments,
            UseShellExecute = false,
            CreateNoWindow = true,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            RedirectStandardInput = stdinLine != null,
        };
        p.Start();
        if (stdinLine != null)
        {
            p.StandardInput.WriteLine(stdinLine);
            p.StandardInput.Flush();
            p.StandardInput.Close();
        }
        string stdout = p.StandardOutput.ReadToEnd();
        string stderr = p.StandardError.ReadToEnd();
        if (!p.WaitForExit(timeoutMs))
        {
            try { p.Kill(true); } catch { }
            return (-2, stdout, "执行超时");
        }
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

    public static Icon CreateWatchTrayIcon(bool connected)
    {
        bool lightTaskbar = IsSystemTaskbarLight();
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

            // Full-bleed bold single-line watch icon (crisp at 16x16 / 20x20 taskbar)
            // Top & bottom strap caps
            g.DrawLine(pen, 11.5f, 2.0f, 20.5f, 2.0f);
            g.DrawLine(pen, 11.5f, 2.5f, 11.5f, 6.2f);
            g.DrawLine(pen, 20.5f, 2.5f, 20.5f, 6.2f);

            g.DrawLine(pen, 11.5f, 30.0f, 20.5f, 30.0f);
            g.DrawLine(pen, 11.5f, 25.8f, 11.5f, 29.5f);
            g.DrawLine(pen, 20.5f, 25.8f, 20.5f, 29.5f);

            // Large round watch dial (20x20 centered)
            g.DrawEllipse(pen, 6.0f, 6.0f, 20.0f, 20.0f);

            // Clean unlocked padlock silhouette in center
            g.DrawArc(thinPen, 13.0f, 10.6f, 6.0f, 5.2f, 180, 155);
            g.DrawRectangle(thinPen, 12.0f, 15.5f, 8.0f, 5.8f);

            // Bold left & right wireless arcs near edges
            g.DrawArc(thinPen, 1.2f, 7.5f, 12.0f, 17.0f, 142, 76);
            g.DrawArc(thinPen, 18.8f, 7.5f, 12.0f, 17.0f, -38, 76);
        }
        IntPtr hIcon = bmp.GetHicon();
        return Icon.FromHandle(hIcon);
    }
}
