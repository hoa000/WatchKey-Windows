using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices.WindowsRuntime;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using Windows.Devices.Bluetooth;
using Windows.Devices.Bluetooth.Advertisement;
using Windows.Devices.Bluetooth.GenericAttributeProfile;

internal static class Program
{
    private static readonly Guid ServiceUuid =
        new Guid("7d2a0001-8f3b-4c91-a2d0-123456789abc");

    private static readonly Guid ChallengeUuid =
        new Guid("7d2a0004-8f3b-4c91-a2d0-123456789abc");

    private static readonly Guid SignatureUuid =
        new Guid("7d2a0005-8f3b-4c91-a2d0-123456789abc");

    private static readonly byte[] AuthSigningDomain =
        Encoding.UTF8.GetBytes("WatchKey authentication v1\0");

    private static readonly byte[] FingerprintDomain =
        Encoding.UTF8.GetBytes("WatchKey enrollment fingerprint v1\0");

    private static readonly byte[] SpkiP256Prefix = new byte[]
    {
        0x30, 0x59, 0x30, 0x13, 0x06, 0x07, 0x2A, 0x86,
        0x48, 0xCE, 0x3D, 0x02, 0x01, 0x06, 0x08, 0x2A,
        0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07, 0x03,
        0x42, 0x00, 0x04
    };

    public static int Main(string[] args)
    {
        int rounds = 5;
        int scanTimeoutSec = 20;
        bool useCached = false;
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
            else if (args[i] == "--scan-timeout" && i + 1 < args.Length)
            {
                scanTimeoutSec = int.Parse(args[++i]);
            }
            else if (args[i] == "--cached")
            {
                useCached = true;
            }
            else if (args[i] == "--key" && i + 1 < args.Length)
            {
                keyPath = Path.GetFullPath(args[++i]);
            }
        }

        try
        {
            return RunAsync(rounds, scanTimeoutSec, keyPath, useCached)
                .GetAwaiter()
                .GetResult();
        }
        catch (Exception ex)
        {
            Console.Error.WriteLine("[FATAL] " + ex);
            return 1;
        }
    }

    private static async Task<int> RunAsync(
        int rounds,
        int scanTimeoutSec,
        string keyPath,
        bool useCached)
    {
        Console.WriteLine("======================================================");
        Console.WriteLine(" WatchKey Native WinRT Forward GATT Probe (Non-MSIX)");
        Console.WriteLine("======================================================");
        Console.WriteLine("Process PID       : " + Process.GetCurrentProcess().Id);
        Console.WriteLine("Process SessionId : " + Process.GetCurrentProcess().SessionId);
        Console.WriteLine("User              : " + Environment.UserDomainName + "\\" + Environment.UserName);
        Console.WriteLine("Public Key Path   : " + keyPath);

        if (!File.Exists(keyPath))
        {
            Console.Error.WriteLine("[ERROR] Public key file not found: " + keyPath);
            return 2;
        }

        byte[] spkiDer = File.ReadAllBytes(keyPath);
        string fingerprint = CalculateFingerprint(spkiDer);
        Console.WriteLine("Public Key Bytes  : " + spkiDer.Length);
        Console.WriteLine("Key Fingerprint   : " + fingerprint);

        BluetoothAdapter adapter = await BluetoothAdapter.GetDefaultAsync();
        if (adapter == null)
        {
            Console.Error.WriteLine("[ERROR] BluetoothAdapter.GetDefaultAsync() returned null.");
            return 3;
        }

        Console.WriteLine(
            "Bluetooth Adapter : LowEnergy=" + adapter.IsLowEnergySupported +
            ", Central=" + adapter.IsCentralRoleSupported +
            ", Peripheral=" + adapter.IsPeripheralRoleSupported
        );

        int passed = 0;

        using (CngKey cngKey = ImportP256Spki(spkiDer))
        using (ECDsaCng ecdsa = new ECDsaCng(cngKey))
        {
            ecdsa.HashAlgorithm = CngAlgorithm.Sha256;

            for (int round = 1; round <= rounds; round++)
            {
                Console.WriteLine();
                Console.WriteLine("--- Round " + round + " / " + rounds + " ---");
                Stopwatch totalSw = Stopwatch.StartNew();

                ulong address;
                short rssi;
                bool found = await ScanForWatchAsync(scanTimeoutSec, out address, out rssi);
                if (!found)
                {
                    Console.Error.WriteLine(
                        "[FAIL] Round " + round + ": Scan timed out after " + scanTimeoutSec + "s."
                    );
                    continue;
                }

                Console.WriteLine(
                    "Found watch       : addr=" + FormatBleAddress(address) +
                    ", RSSI=" + rssi + " dBm"
                );

                bool ok = await RunSingleRoundAsync(round, address, ecdsa, useCached);
                totalSw.Stop();
                Console.WriteLine(
                    "Round " + round + " result    : " + (ok ? "PASS" : "FAIL") +
                    " (total " + totalSw.ElapsedMilliseconds + " ms)"
                );

                if (ok)
                {
                    passed++;
                }

                if (round < rounds)
                {
                    await Task.Delay(1200);
                }
            }
        }

        Console.WriteLine();
        Console.WriteLine("======================================================");
        Console.WriteLine(" Summary: " + passed + " / " + rounds + " rounds passed");
        Console.WriteLine("======================================================");

        return passed == rounds ? 0 : 1;
    }

    private static Task<bool> ScanForWatchAsync(
        int timeoutSec,
        out ulong foundAddress,
        out short foundRssi)
    {
        foundAddress = 0;
        foundRssi = 0;

        var tcs = new TaskCompletionSource<Tuple<ulong, short>>();
        var watcher = new BluetoothLEAdvertisementWatcher();
        watcher.ScanningMode = BluetoothLEScanningMode.Active;

        Windows.Foundation.TypedEventHandler<
            BluetoothLEAdvertisementWatcher,
            BluetoothLEAdvertisementReceivedEventArgs> handler =
            delegate(
                BluetoothLEAdvertisementWatcher sender,
                BluetoothLEAdvertisementReceivedEventArgs args)
            {
                if (args.Advertisement == null ||
                    args.Advertisement.ServiceUuids == null)
                {
                    return;
                }

                foreach (Guid uuid in args.Advertisement.ServiceUuids)
                {
                    if (uuid == ServiceUuid)
                    {
                        tcs.TrySetResult(
                            Tuple.Create(
                                args.BluetoothAddress,
                                args.RawSignalStrengthInDBm
                            )
                        );
                        break;
                    }
                }
            };

        watcher.Received += handler;
        watcher.Start();

        try
        {
            Task completed = Task.WhenAny(
                tcs.Task,
                Task.Delay(TimeSpan.FromSeconds(timeoutSec))
            ).GetAwaiter().GetResult();

            if (completed == tcs.Task && tcs.Task.IsCompleted)
            {
                Tuple<ulong, short> res = tcs.Task.Result;
                foundAddress = res.Item1;
                foundRssi = res.Item2;
                return Task.FromResult(true);
            }

            return Task.FromResult(false);
        }
        finally
        {
            watcher.Received -= handler;
            watcher.Stop();
        }
    }

    private static async Task<bool> RunSingleRoundAsync(
        int round,
        ulong address,
        ECDsaCng ecdsa,
        bool useCached)
    {
        BluetoothLEDevice device = null;
        GattDeviceService service = null;
        GattSession session = null;
        BluetoothCacheMode discoverMode =
            useCached ? BluetoothCacheMode.Cached : BluetoothCacheMode.Uncached;

        try
        {
            Stopwatch connSw = Stopwatch.StartNew();
            device = await BluetoothLEDevice.FromBluetoothAddressAsync(address);
            if (device == null)
            {
                Console.Error.WriteLine("[FAIL] FromBluetoothAddressAsync returned null.");
                return false;
            }

            session = await GattSession.FromDeviceIdAsync(device.BluetoothDeviceId);
            if (session != null)
            {
                Console.WriteLine(
                    "GattSession       : MaxPduSize=" + session.MaxPduSize +
                    ", Status=" + session.SessionStatus +
                    ", CanMaintain=" + session.CanMaintainConnection
                );
            }

            GattDeviceServicesResult svcResult =
                await device.GetGattServicesForUuidAsync(
                    ServiceUuid,
                    discoverMode
                );

            connSw.Stop();
            Console.WriteLine(
                "Service discovery : Mode=" + discoverMode +
                ", Status=" + svcResult.Status +
                ", ProtocolError=" + FormatNullableByte(svcResult.ProtocolError) +
                ", Count=" + svcResult.Services.Count +
                " (" + connSw.ElapsedMilliseconds + " ms)"
            );

            if (svcResult.Status != GattCommunicationStatus.Success ||
                svcResult.Services.Count == 0)
            {
                return false;
            }

            service = svcResult.Services[0];

            GattCharacteristicsResult chalResult =
                await service.GetCharacteristicsForUuidAsync(
                    ChallengeUuid,
                    discoverMode
                );

            GattCharacteristicsResult sigResult =
                await service.GetCharacteristicsForUuidAsync(
                    SignatureUuid,
                    discoverMode
                );

            if (chalResult.Status != GattCommunicationStatus.Success ||
                chalResult.Characteristics.Count == 0 ||
                sigResult.Status != GattCommunicationStatus.Success ||
                sigResult.Characteristics.Count == 0)
            {
                Console.Error.WriteLine(
                    "[FAIL] Characteristics missing: 0004=" + chalResult.Status +
                    "(" + chalResult.Characteristics.Count + "), 0005=" + sigResult.Status +
                    "(" + sigResult.Characteristics.Count + ")"
                );
                return false;
            }

            GattCharacteristic chalChar = chalResult.Characteristics[0];
            GattCharacteristic sigChar = sigResult.Characteristics[0];

            if (session != null)
            {
                Console.WriteLine(
                    "Post-discover PDU : MaxPduSize=" + session.MaxPduSize
                );
            }

            byte[] nonce = new byte[16];
            using (var rng = RandomNumberGenerator.Create())
            {
                rng.GetBytes(nonce);
            }

            Stopwatch rttSw = Stopwatch.StartNew();
            GattWriteResult writeRes =
                await chalChar.WriteValueWithResultAsync(
                    nonce.AsBuffer(),
                    GattWriteOption.WriteWithResponse
                );

            Console.WriteLine(
                "Write 0004        : Status=" + writeRes.Status +
                ", ProtocolError=" + FormatNullableByte(writeRes.ProtocolError)
            );

            if (writeRes.Status != GattCommunicationStatus.Success)
            {
                return false;
            }

            GattReadResult readRes =
                await sigChar.ReadValueAsync(BluetoothCacheMode.Uncached);
            rttSw.Stop();

            byte[] derSig = readRes.Value != null ? readRes.Value.ToArray() : new byte[0];

            Console.WriteLine(
                "Read 0005         : Status=" + readRes.Status +
                ", ProtocolError=" + FormatNullableByte(readRes.ProtocolError) +
                ", Bytes=" + derSig.Length +
                ", Challenge-Sign-Read RTT=" + rttSw.ElapsedMilliseconds + " ms"
            );

            if (readRes.Status != GattCommunicationStatus.Success || derSig.Length == 0)
            {
                return false;
            }

            byte[] p1363Sig;
            string derErr;
            if (!TryDerToP1363(derSig, out p1363Sig, out derErr))
            {
                Console.Error.WriteLine(
                    "[FAIL] Invalid DER signature (" + derErr + "), first 8 bytes=" +
                    BitConverter.ToString(derSig.Take(Math.Min(8, derSig.Length)).ToArray())
                );
                return false;
            }

            byte[] signingData = new byte[AuthSigningDomain.Length + nonce.Length];
            Buffer.BlockCopy(AuthSigningDomain, 0, signingData, 0, AuthSigningDomain.Length);
            Buffer.BlockCopy(nonce, 0, signingData, AuthSigningDomain.Length, nonce.Length);

            bool valid = ecdsa.VerifyData(signingData, p1363Sig);
            Console.WriteLine("ECDSA Verify      : " + (valid ? "VALID" : "INVALID"));

            if (!valid)
            {
                return false;
            }

            byte[] tamperedData = (byte[])signingData.Clone();
            tamperedData[tamperedData.Length - 1] ^= 0x01;
            bool tamperedValid = ecdsa.VerifyData(tamperedData, p1363Sig);
            if (tamperedValid)
            {
                Console.Error.WriteLine("[FAIL] Tampered nonce unexpectedly verified!");
                return false;
            }

            return true;
        }
        finally
        {
            if (service != null)
            {
                service.Dispose();
            }
            if (session != null)
            {
                session.Dispose();
            }
            if (device != null)
            {
                device.Dispose();
            }
        }
    }

    private static CngKey ImportP256Spki(byte[] spkiDer)
    {
        if (spkiDer.Length != 91)
        {
            throw new InvalidDataException("Expected 91-byte P-256 SPKI DER, got " + spkiDer.Length);
        }

        for (int i = 0; i < SpkiP256Prefix.Length; i++)
        {
            if (spkiDer[i] != SpkiP256Prefix[i])
            {
                throw new InvalidDataException("Unexpected P-256 SPKI DER header at index " + i);
            }
        }

        byte[] blob = new byte[8 + 64];
        // BCRYPT_ECDSA_PUBLIC_P256_MAGIC = 0x31534345 ("ECS1")
        blob[0] = 0x45;
        blob[1] = 0x43;
        blob[2] = 0x53;
        blob[3] = 0x31;
        // cbKey = 32
        blob[4] = 0x20;
        blob[5] = 0x00;
        blob[6] = 0x00;
        blob[7] = 0x00;

        Buffer.BlockCopy(spkiDer, 27, blob, 8, 64);
        return CngKey.Import(blob, CngKeyBlobFormat.EccPublicBlob);
    }

    private static bool TryDerToP1363(
        byte[] der,
        out byte[] p1363,
        out string error)
    {
        p1363 = null;
        error = null;

        if (der == null || der.Length < 8)
        {
            error = "too short";
            return false;
        }

        int pos = 0;
        if (der[pos++] != 0x30)
        {
            error = "missing SEQUENCE tag 0x30";
            return false;
        }

        int seqLen = der[pos++];
        if (pos + seqLen != der.Length)
        {
            error = "sequence length mismatch: seqLen=" + seqLen + ", total=" + der.Length;
            return false;
        }

        byte[] rBytes;
        byte[] sBytes;
        if (!ReadDerInteger(der, ref pos, out rBytes, out error))
        {
            return false;
        }
        if (!ReadDerInteger(der, ref pos, out sBytes, out error))
        {
            return false;
        }
        if (pos != der.Length)
        {
            error = "trailing bytes after S";
            return false;
        }

        p1363 = new byte[64];
        if (!CopyBigIntToFixed32(rBytes, p1363, 0, out error))
        {
            return false;
        }
        if (!CopyBigIntToFixed32(sBytes, p1363, 32, out error))
        {
            return false;
        }

        return true;
    }

    private static bool ReadDerInteger(
        byte[] der,
        ref int pos,
        out byte[] value,
        out string error)
    {
        value = null;
        error = null;

        if (pos + 2 > der.Length || der[pos++] != 0x02)
        {
            error = "missing INTEGER tag 0x02";
            return false;
        }

        int len = der[pos++];
        if (len <= 0 || pos + len > der.Length)
        {
            error = "invalid INTEGER length " + len;
            return false;
        }

        value = new byte[len];
        Buffer.BlockCopy(der, pos, value, 0, len);
        pos += len;
        return true;
    }

    private static bool CopyBigIntToFixed32(
        byte[] src,
        byte[] dst,
        int dstOffset,
        out string error)
    {
        error = null;
        int start = 0;
        while (start < src.Length && src[start] == 0x00)
        {
            start++;
        }

        int sigLen = src.Length - start;
        if (sigLen > 32)
        {
            error = "integer larger than 32 bytes (" + sigLen + ")";
            return false;
        }

        if (sigLen > 0)
        {
            Buffer.BlockCopy(src, start, dst, dstOffset + (32 - sigLen), sigLen);
        }

        return true;
    }

    private static string CalculateFingerprint(byte[] publicKeyDer)
    {
        byte[] combined = new byte[FingerprintDomain.Length + publicKeyDer.Length];
        Buffer.BlockCopy(FingerprintDomain, 0, combined, 0, FingerprintDomain.Length);
        Buffer.BlockCopy(publicKeyDer, 0, combined, FingerprintDomain.Length, publicKeyDer.Length);

        using (SHA256 sha = SHA256.Create())
        {
            byte[] hash = sha.ComputeHash(combined);
            StringBuilder sb = new StringBuilder();
            for (int i = 0; i < 16; i++)
            {
                if (i > 0 && i % 2 == 0)
                {
                    sb.Append('-');
                }
                sb.Append(hash[i].ToString("X2"));
            }
            return sb.ToString();
        }
    }

    private static string FormatBleAddress(ulong address)
    {
        return string.Format(
            "{0:X2}:{1:X2}:{2:X2}:{3:X2}:{4:X2}:{5:X2}",
            (address >> 40) & 0xFF,
            (address >> 32) & 0xFF,
            (address >> 24) & 0xFF,
            (address >> 16) & 0xFF,
            (address >> 8) & 0xFF,
            address & 0xFF
        );
    }

    private static string FormatNullableByte(byte? value)
    {
        return value.HasValue ? ("0x" + value.Value.ToString("X2")) : "none";
    }
}
