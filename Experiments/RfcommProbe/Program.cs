using System;
using System.Diagnostics;
using System.IO;
using System.Security.Cryptography;
using System.Text;
using System.Threading.Tasks;
using Windows.Devices.Bluetooth;
using Windows.Devices.Bluetooth.Rfcomm;
using Windows.Networking.Sockets;
using Windows.Storage.Streams;

internal static class Program
{
    private static readonly Guid RfcommUuid =
        new Guid("7d2a0021-8f3b-4c91-a2d0-123456789abc");

    private static readonly byte[] AuthSigningDomain =
        Encoding.UTF8.GetBytes("WatchKey authentication v1\0");

    private static readonly byte[] SpkiP256Prefix = new byte[]
    {
        0x30, 0x59, 0x30, 0x13, 0x06, 0x07, 0x2A, 0x86,
        0x48, 0xCE, 0x3D, 0x02, 0x01, 0x06, 0x08, 0x2A,
        0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07, 0x03,
        0x42, 0x00, 0x04
    };

    public static int Main(string[] args)
    {
        ulong btAddr = 0x0424052AE6ACUL;
        int rounds = 5;
        int rawOp = -1;
        string payloadB64 = null;
        bool daemonMode = false;
        string keyPath = Path.GetFullPath(
            Path.Combine(
                AppDomain.CurrentDomain.BaseDirectory,
                @"..\..\watchkey_public_key.der"
            )
        );

        for (int i = 0; i < args.Length; i++)
        {
            if (args[i] == "--rounds" && i + 1 < args.Length)
            {
                rounds = int.Parse(args[++i]);
            }
            else if (args[i] == "--addr" && i + 1 < args.Length)
            {
                string hex = args[++i].Replace(":", "").Replace("-", "");
                btAddr = Convert.ToUInt64(hex, 16);
            }
            else if (args[i] == "--raw-op" && i + 1 < args.Length)
            {
                rawOp = int.Parse(args[++i]);
            }
            else if (args[i] == "--payload-b64" && i + 1 < args.Length)
            {
                payloadB64 = args[++i];
            }
            else if (args[i] == "--daemon")
            {
                daemonMode = true;
            }
        }

        try
        {
            if (daemonMode)
            {
                return RunDaemonAsync(btAddr).GetAwaiter().GetResult();
            }
            if (rawOp >= 0 && payloadB64 != null)
            {
                return RunRawExchangeAsync(btAddr, (byte)rawOp, Convert.FromBase64String(payloadB64))
                    .GetAwaiter().GetResult();
            }
            return RunAsync(btAddr, rounds, keyPath).GetAwaiter().GetResult();
        }
        catch (Exception ex)
        {
            Console.Error.WriteLine("[FATAL] " + ex.Message);
            return 1;
        }
    }

    private static async Task<int> RunRawExchangeAsync(ulong btAddr, byte op, byte[] payload)
    {
        Stopwatch totalSw = Stopwatch.StartNew();
        BluetoothDevice device = null;
        RfcommDeviceService rfcommService = null;
        StreamSocket socket = null;

        try
        {
            device = await BluetoothDevice.FromBluetoothAddressAsync(btAddr);
            if (device == null)
            {
                Console.Error.WriteLine("BluetoothDevice not found");
                return 2;
            }

            RfcommDeviceServicesResult servicesResult =
                await device.GetRfcommServicesForIdAsync(
                    RfcommServiceId.FromUuid(RfcommUuid),
                    BluetoothCacheMode.Cached
                );

            if (servicesResult.Error != BluetoothError.Success || servicesResult.Services.Count == 0)
            {
                servicesResult = await device.GetRfcommServicesForIdAsync(
                    RfcommServiceId.FromUuid(RfcommUuid),
                    BluetoothCacheMode.Uncached
                );
            }

            if (servicesResult.Error != BluetoothError.Success || servicesResult.Services.Count == 0)
            {
                Console.Error.WriteLine("RFCOMM service not found: " + servicesResult.Error);
                return 3;
            }

            rfcommService = servicesResult.Services[0];

            Stopwatch connSw = Stopwatch.StartNew();
            socket = new StreamSocket();
            await socket.ConnectAsync(
                rfcommService.ConnectionHostName,
                rfcommService.ConnectionServiceName,
                SocketProtectionLevel.BluetoothEncryptionAllowNullAuthentication
            );
            connSw.Stop();

            Stopwatch rttSw = Stopwatch.StartNew();
            using (var writer = new DataWriter(socket.OutputStream))
            using (var reader = new DataReader(socket.InputStream))
            {
                writer.ByteOrder = ByteOrder.BigEndian;
                reader.ByteOrder = ByteOrder.BigEndian;

                writer.WriteUInt16((ushort)(1 + payload.Length));
                writer.WriteByte(op);
                if (payload.Length > 0) writer.WriteBytes(payload);
                await writer.StoreAsync();

                if (await reader.LoadAsync(2) < 2)
                {
                    Console.Error.WriteLine("Truncated RFCOMM response header");
                    return 4;
                }
                ushort respLen = reader.ReadUInt16();
                if (await reader.LoadAsync(respLen) < respLen)
                {
                    Console.Error.WriteLine("Truncated RFCOMM response body");
                    return 4;
                }

                byte status = reader.ReadByte();
                byte[] respData = new byte[respLen - 1];
                if (respData.Length > 0) reader.ReadBytes(respData);
                rttSw.Stop();
                totalSw.Stop();

                Console.WriteLine(
                    "{\"ok\":" + (status == 0 ? "true" : "false") +
                    ",\"status\":" + status +
                    ",\"connect_ms\":" + connSw.ElapsedMilliseconds +
                    ",\"rtt_ms\":" + rttSw.ElapsedMilliseconds +
                    ",\"total_ms\":" + totalSw.ElapsedMilliseconds +
                    ",\"data_b64\":\"" + Convert.ToBase64String(respData) + "\"}"
                );
                return status == 0 ? 0 : 5;
            }
        }
        finally
        {
            if (socket != null) socket.Dispose();
            if (rfcommService != null) rfcommService.Dispose();
            if (device != null) device.Dispose();
        }
    }

    private static async Task<int> RunDaemonAsync(ulong btAddr)
    {
        BluetoothDevice device = null;
        RfcommDeviceService rfcommService = null;
        StreamSocket preSocket = null;
        Stopwatch preAge = null;

        Action disposePreSocket = () =>
        {
            if (preSocket != null)
            {
                try { preSocket.Dispose(); } catch { }
                preSocket = null;
            }
            preAge = null;
        };

        Action disposeService = () =>
        {
            disposePreSocket();
            if (rfcommService != null)
            {
                try { rfcommService.Dispose(); } catch { }
                rfcommService = null;
            }
            if (device != null)
            {
                try { device.Dispose(); } catch { }
                device = null;
            }
        };

        Func<bool, Task<bool>> ensureServiceAsync = async (bool forceUncached) =>
        {
            if (!forceUncached && device != null && rfcommService != null)
            {
                return true;
            }
            disposeService();

            device = await BluetoothDevice.FromBluetoothAddressAsync(btAddr);
            if (device == null)
            {
                return false;
            }

            RfcommDeviceServicesResult res = await device.GetRfcommServicesForIdAsync(
                RfcommServiceId.FromUuid(RfcommUuid),
                forceUncached ? BluetoothCacheMode.Uncached : BluetoothCacheMode.Cached
            );
            if (!forceUncached && (res.Error != BluetoothError.Success || res.Services.Count == 0))
            {
                res = await device.GetRfcommServicesForIdAsync(
                    RfcommServiceId.FromUuid(RfcommUuid),
                    BluetoothCacheMode.Uncached
                );
            }
            if (res.Error != BluetoothError.Success || res.Services.Count == 0)
            {
                disposeService();
                return false;
            }
            rfcommService = res.Services[0];
            return true;
        };

        // Warm up BluetoothDevice + cached SDP once at daemon startup.
        try { await ensureServiceAsync(false); } catch { }
        Console.WriteLine("{\"ready\":true,\"warmed\":" + (rfcommService != null ? "true" : "false") + "}");
        Console.Out.Flush();

        try
        {
            string line;
            while ((line = Console.ReadLine()) != null)
            {
                line = line.Trim();
                if (line.Length == 0) continue;

                string[] parts = line.Split(new[] { ' ' }, StringSplitOptions.RemoveEmptyEntries);
                string cmd = parts[0].ToUpperInvariant();

                if (cmd == "QUIT")
                {
                    Console.WriteLine("{\"ok\":true,\"cmd\":\"quit\"}");
                    Console.Out.Flush();
                    break;
                }
                else if (cmd == "CLOSE")
                {
                    disposePreSocket();
                    Console.WriteLine("{\"ok\":true,\"cmd\":\"close\"}");
                    Console.Out.Flush();
                }
                else if (cmd == "PRECONNECT")
                {
                    try
                    {
                        if (preSocket != null && preAge != null && preAge.ElapsedMilliseconds < 10000)
                        {
                            Console.WriteLine("{\"ok\":true,\"cmd\":\"preconnect\",\"reused\":true,\"connect_ms\":0}");
                            Console.Out.Flush();
                            continue;
                        }
                        disposePreSocket();
                        if (!await ensureServiceAsync(false))
                        {
                            Console.WriteLine("{\"ok\":false,\"cmd\":\"preconnect\",\"error\":\"service not found\"}");
                            Console.Out.Flush();
                            continue;
                        }
                        Stopwatch connSw = Stopwatch.StartNew();
                        StreamSocket s = new StreamSocket();
                        try
                        {
                            await s.ConnectAsync(
                                rfcommService.ConnectionHostName,
                                rfcommService.ConnectionServiceName,
                                SocketProtectionLevel.BluetoothEncryptionAllowNullAuthentication
                            );
                            connSw.Stop();
                            preSocket = s;
                            preAge = Stopwatch.StartNew();
                            Console.WriteLine("{\"ok\":true,\"cmd\":\"preconnect\",\"reused\":false,\"connect_ms\":" + connSw.ElapsedMilliseconds + "}");
                        }
                        catch (Exception ex)
                        {
                            try { s.Dispose(); } catch { }
                            disposeService();
                            Console.WriteLine("{\"ok\":false,\"cmd\":\"preconnect\",\"error\":\"" + EscapeJson(ex.Message) + "\"}");
                        }
                    }
                    catch (Exception ex)
                    {
                        Console.WriteLine("{\"ok\":false,\"cmd\":\"preconnect\",\"error\":\"" + EscapeJson(ex.Message) + "\"}");
                    }
                    Console.Out.Flush();
                }
                else if (cmd == "EXCHANGE" && parts.Length >= 3)
                {
                    Stopwatch totalSw = Stopwatch.StartNew();
                    byte op = byte.Parse(parts[1]);
                    byte[] payload = Convert.FromBase64String(parts[2]);

                    bool done = false;
                    string lastError = "unknown";

                    for (int attempt = 0; attempt < 2 && !done; attempt++)
                    {
                        StreamSocket socket = null;
                        long connectMs = 0;
                        bool usedPre = false;
                        try
                        {
                            if (attempt == 0 && preSocket != null && preAge != null && preAge.ElapsedMilliseconds < 12000)
                            {
                                socket = preSocket;
                                preSocket = null;
                                preAge = null;
                                usedPre = true;
                            }
                            else
                            {
                                disposePreSocket();
                                if (!await ensureServiceAsync(attempt > 0))
                                {
                                    lastError = "RFCOMM service not found";
                                    continue;
                                }
                                Stopwatch connSw = Stopwatch.StartNew();
                                socket = new StreamSocket();
                                await socket.ConnectAsync(
                                    rfcommService.ConnectionHostName,
                                    rfcommService.ConnectionServiceName,
                                    SocketProtectionLevel.BluetoothEncryptionAllowNullAuthentication
                                );
                                connSw.Stop();
                                connectMs = connSw.ElapsedMilliseconds;
                            }

                            Stopwatch rttSw = Stopwatch.StartNew();
                            using (var writer = new DataWriter(socket.OutputStream))
                            using (var reader = new DataReader(socket.InputStream))
                            {
                                writer.ByteOrder = ByteOrder.BigEndian;
                                reader.ByteOrder = ByteOrder.BigEndian;

                                writer.WriteUInt16((ushort)(1 + payload.Length));
                                writer.WriteByte(op);
                                if (payload.Length > 0) writer.WriteBytes(payload);
                                await writer.StoreAsync();

                                if (await reader.LoadAsync(2) < 2)
                                {
                                    throw new IOException("Truncated RFCOMM response header");
                                }
                                ushort respLen = reader.ReadUInt16();
                                if (await reader.LoadAsync(respLen) < respLen)
                                {
                                    throw new IOException("Truncated RFCOMM response body");
                                }

                                byte status = reader.ReadByte();
                                byte[] respData = new byte[respLen - 1];
                                if (respData.Length > 0) reader.ReadBytes(respData);
                                rttSw.Stop();
                                totalSw.Stop();

                                Console.WriteLine(
                                    "{\"ok\":" + (status == 0 ? "true" : "false") +
                                    ",\"status\":" + status +
                                    ",\"preconnected\":" + (usedPre ? "true" : "false") +
                                    ",\"connect_ms\":" + connectMs +
                                    ",\"rtt_ms\":" + rttSw.ElapsedMilliseconds +
                                    ",\"total_ms\":" + totalSw.ElapsedMilliseconds +
                                    ",\"data_b64\":\"" + Convert.ToBase64String(respData) + "\"}"
                                );
                                Console.Out.Flush();
                                done = true;
                            }
                        }
                        catch (Exception ex)
                        {
                            lastError = ex.Message;
                            if (!usedPre)
                            {
                                disposeService();
                            }
                        }
                        finally
                        {
                            if (socket != null)
                            {
                                try { socket.Dispose(); } catch { }
                            }
                        }
                    }

                    if (!done)
                    {
                        Console.WriteLine("{\"ok\":false,\"status\":-1,\"error\":\"" + EscapeJson(lastError) + "\"}");
                        Console.Out.Flush();
                    }
                }
                else
                {
                    Console.WriteLine("{\"ok\":false,\"error\":\"unknown command\"}");
                    Console.Out.Flush();
                }
            }
        }
        finally
        {
            disposeService();
        }
        return 0;
    }

    private static string EscapeJson(string s)
    {
        if (string.IsNullOrEmpty(s)) return "";
        return s.Replace("\\", "\\\\").Replace("\"", "\\\"").Replace("\r", " ").Replace("\n", " ");
    }

    private static async Task<int> RunAsync(ulong btAddr, int rounds, string keyPath)
    {
        Console.WriteLine("======================================================");
        Console.WriteLine(" WatchKey Classic BT RFCOMM Probe (Non-MSIX, Offline)");
        Console.WriteLine("======================================================");
        Console.WriteLine("Target BT Addr : " + btAddr.ToString("X12"));
        Console.WriteLine("RFCOMM UUID    : " + RfcommUuid);

        byte[] spkiDer = File.ReadAllBytes(keyPath);
        int passed = 0;

        using (CngKey cngKey = ImportP256Spki(spkiDer))
        using (ECDsaCng ecdsa = new ECDsaCng(cngKey))
        {
            ecdsa.HashAlgorithm = CngAlgorithm.Sha256;

            for (int r = 1; r <= rounds; r++)
            {
                Console.WriteLine();
                Console.WriteLine("--- Round " + r + " / " + rounds + " ---");
                Stopwatch totalSw = Stopwatch.StartNew();

                BluetoothDevice device = null;
                RfcommDeviceService rfcommService = null;
                StreamSocket socket = null;

                try
                {
                    Stopwatch sdpSw = Stopwatch.StartNew();
                    device = await BluetoothDevice.FromBluetoothAddressAsync(btAddr);
                    if (device == null)
                    {
                        Console.Error.WriteLine("[FAIL] BluetoothDevice.FromBluetoothAddressAsync returned null");
                        continue;
                    }

                    RfcommDeviceServicesResult servicesResult =
                        await device.GetRfcommServicesForIdAsync(
                            RfcommServiceId.FromUuid(RfcommUuid),
                            r == 1 ? BluetoothCacheMode.Uncached : BluetoothCacheMode.Cached
                        );
                    sdpSw.Stop();

                    Console.WriteLine(
                        "SDP lookup     : Error=" + servicesResult.Error +
                        ", Count=" + servicesResult.Services.Count +
                        " (" + sdpSw.ElapsedMilliseconds + " ms)"
                    );

                    if (servicesResult.Error != BluetoothError.Success ||
                        servicesResult.Services.Count == 0)
                    {
                        continue;
                    }

                    rfcommService = servicesResult.Services[0];

                    Stopwatch connSw = Stopwatch.StartNew();
                    socket = new StreamSocket();
                    await socket.ConnectAsync(
                        rfcommService.ConnectionHostName,
                        rfcommService.ConnectionServiceName,
                        SocketProtectionLevel.BluetoothEncryptionAllowNullAuthentication
                    );
                    connSw.Stop();

                    byte[] nonce = new byte[16];
                    using (var rng = RandomNumberGenerator.Create())
                    {
                        rng.GetBytes(nonce);
                    }

                    Stopwatch rttSw = Stopwatch.StartNew();
                    using (var writer = new DataWriter(socket.OutputStream))
                    using (var reader = new DataReader(socket.InputStream))
                    {
                        writer.ByteOrder = ByteOrder.BigEndian;
                        reader.ByteOrder = ByteOrder.BigEndian;

                        writer.WriteUInt16((ushort)(1 + nonce.Length));
                        writer.WriteByte(0x00); // AUTH
                        writer.WriteBytes(nonce);
                        await writer.StoreAsync();

                        uint hdrLoaded = await reader.LoadAsync(2);
                        if (hdrLoaded < 2)
                        {
                            Console.Error.WriteLine("[FAIL] Truncated response header");
                            continue;
                        }
                        ushort respLen = reader.ReadUInt16();
                        uint bodyLoaded = await reader.LoadAsync(respLen);
                        if (bodyLoaded < respLen)
                        {
                            Console.Error.WriteLine("[FAIL] Truncated response body");
                            continue;
                        }

                        byte status = reader.ReadByte();
                        byte[] derSig = new byte[respLen - 1];
                        if (derSig.Length > 0)
                        {
                            reader.ReadBytes(derSig);
                        }
                        rttSw.Stop();

                        Console.WriteLine(
                            "RFCOMM Auth    : Connect=" + connSw.ElapsedMilliseconds + " ms, " +
                            "RTT=" + rttSw.ElapsedMilliseconds + " ms, " +
                            "Status=0x" + status.ToString("X2") + ", SigBytes=" + derSig.Length
                        );

                        if (status != 0x00)
                        {
                            Console.Error.WriteLine("[FAIL] Watch rejected request (status=" + status + ")");
                            continue;
                        }

                        byte[] p1363;
                        string err;
                        if (!TryDerToP1363(derSig, out p1363, out err))
                        {
                            Console.Error.WriteLine("[FAIL] DER parse error: " + err);
                            continue;
                        }

                        byte[] signInput = new byte[AuthSigningDomain.Length + nonce.Length];
                        System.Buffer.BlockCopy(AuthSigningDomain, 0, signInput, 0, AuthSigningDomain.Length);
                        System.Buffer.BlockCopy(nonce, 0, signInput, AuthSigningDomain.Length, nonce.Length);

                        bool valid = ecdsa.VerifyData(signInput, p1363);
                        totalSw.Stop();
                        Console.WriteLine(
                            "ECDSA Verify   : " + (valid ? "VALID" : "INVALID") +
                            " (total " + totalSw.ElapsedMilliseconds + " ms)"
                        );

                        if (valid) passed++;
                    }
                }
                catch (Exception ex)
                {
                    Console.Error.WriteLine("[FAIL] Round " + r + " exception: " + ex.Message);
                }
                finally
                {
                    if (socket != null) socket.Dispose();
                    if (rfcommService != null) rfcommService.Dispose();
                    if (device != null) device.Dispose();
                }

                if (r < rounds) await Task.Delay(500);
            }
        }

        Console.WriteLine();
        Console.WriteLine("======================================================");
        Console.WriteLine(" Summary: " + passed + " / " + rounds + " rounds passed");
        Console.WriteLine("======================================================");
        return passed == rounds ? 0 : 1;
    }

    private static CngKey ImportP256Spki(byte[] spkiDer)
    {
        byte[] blob = new byte[8 + 64];
        blob[0] = 0x45; blob[1] = 0x43; blob[2] = 0x53; blob[3] = 0x31;
        blob[4] = 0x20;
        System.Buffer.BlockCopy(spkiDer, 27, blob, 8, 64);
        return CngKey.Import(blob, CngKeyBlobFormat.EccPublicBlob);
    }

    private static bool TryDerToP1363(byte[] der, out byte[] p1363, out string error)
    {
        p1363 = null;
        error = null;
        if (der == null || der.Length < 8 || der[0] != 0x30) { error = "bad seq"; return false; }
        int pos = 2;
        byte[] r, s;
        if (!ReadInt(der, ref pos, out r) || !ReadInt(der, ref pos, out s)) { error = "bad int"; return false; }
        p1363 = new byte[64];
        Copy32(r, p1363, 0);
        Copy32(s, p1363, 32);
        return true;
    }

    private static bool ReadInt(byte[] der, ref int pos, out byte[] val)
    {
        val = null;
        if (pos + 2 > der.Length || der[pos++] != 0x02) return false;
        int len = der[pos++];
        if (pos + len > der.Length) return false;
        val = new byte[len];
        System.Buffer.BlockCopy(der, pos, val, 0, len);
        pos += len;
        return true;
    }

    private static void Copy32(byte[] src, byte[] dst, int off)
    {
        int start = 0;
        while (start < src.Length && src[start] == 0x00) start++;
        int len = src.Length - start;
        if (len > 0 && len <= 32) System.Buffer.BlockCopy(src, start, dst, off + (32 - len), len);
    }
}
