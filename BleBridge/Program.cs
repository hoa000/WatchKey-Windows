using System;
using System.Diagnostics;
using System.IO;
using System.Net;
using System.Net.Sockets;
using System.Security.AccessControl;
using System.Security.Cryptography;
using System.Security.Principal;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using System.Runtime.InteropServices.WindowsRuntime;
using Windows.Devices.Bluetooth;
using Windows.Devices.Bluetooth.GenericAttributeProfile;

internal static class Program
{
    private static readonly Guid ServiceUuid =
        new Guid("7d2a0011-8f3b-4c91-a2d0-123456789abc");

    private static readonly Guid ChallengeUuid =
        new Guid("7d2a0014-8f3b-4c91-a2d0-123456789abc");

    private static readonly Guid SignatureUuid =
        new Guid("7d2a0015-8f3b-4c91-a2d0-123456789abc");

    private static readonly Guid VaultRequestUuid =
        new Guid("7d2a0016-8f3b-4c91-a2d0-123456789abc");

    private static readonly Guid VaultResponseUuid =
        new Guid("7d2a0017-8f3b-4c91-a2d0-123456789abc");

    private const int BridgePort = 47831;
    private const int AuthenticationTimeoutSeconds = 60;

    private static string _sessionToken = "";

    // 复用已创建的 GattServiceProvider 与特征，避免每次请求重新 CreateAsync 带来 ~200ms 额外延迟
    private static Guid _cachedReadUuid = Guid.Empty;
    private static Guid _cachedWriteUuid = Guid.Empty;
    private static GattServiceProvider _cachedProvider = null;
    private static GattLocalCharacteristic _cachedReadChar = null;
    private static GattLocalCharacteristic _cachedWriteChar = null;

    private sealed class AuthResult
    {
        public byte[] Signature;
        public long GattRttMs;
    }

    public static void Main()
    {
        bool createdNew;

        using (var mutex = new Mutex(
            true,
            "WatchKey.BleBridge",
            out createdNew))
        {
            if (!createdNew)
            {
                return;
            }

            try
            {
                RunBridgeAsync().GetAwaiter().GetResult();
            }
            catch (Exception error)
            {
                Log("FATAL " + error);
            }
        }
    }

    private static async Task RunBridgeAsync()
    {
        InitializeSessionToken();

        var listener = new TcpListener(
            IPAddress.Loopback,
            BridgePort
        );
        listener.Start();

        Log("Bridge listening on 127.0.0.1:" + BridgePort + " (token auth enabled)");

        while (true)
        {
            using (var client = await listener.AcceptTcpClientAsync())
            {
                client.NoDelay = true;

                using (var stream = client.GetStream())
                using (var reader = new StreamReader(
                    stream,
                    Encoding.ASCII,
                    false,
                    1024,
                    true))
                using (var writer = new StreamWriter(
                    stream,
                    Encoding.ASCII,
                    1024,
                    true))
                {
                    writer.NewLine = "\n";

                    string command = await reader.ReadLineAsync();
                    string response;

                    try
                    {
                        response = await HandleCommandAsync(command);
                    }
                    catch (Exception error)
                    {
                        Log("COMMAND ERROR " + error);
                        response = "ERROR " + error.Message;
                    }

                    try
                    {
                        await writer.WriteLineAsync(response);
                        await writer.FlushAsync();
                    }
                    catch (IOException ioErr)
                    {
                        Log("CLIENT DISCONNECTED BEFORE RESPONSE: " + ioErr.Message);
                    }
                    catch (ObjectDisposedException)
                    {
                    }
                }
            }
        }
    }

    private static async Task<string> HandleCommandAsync(
        string command)
    {
        if (String.IsNullOrWhiteSpace(command))
        {
            return "ERROR empty command";
        }

        string[] parts = command.Split(
            new[] { ' ' },
            StringSplitOptions.RemoveEmptyEntries
        );

        if (parts.Length != 3)
        {
            return "ERROR expected: AUTH|VAULT <token_hex> <payload>";
        }

        bool isAuth = String.Equals(parts[0], "AUTH", StringComparison.OrdinalIgnoreCase);
        bool isVault = String.Equals(parts[0], "VAULT", StringComparison.OrdinalIgnoreCase);

        if (!isAuth && !isVault)
        {
            return "ERROR expected: AUTH|VAULT <token_hex> <payload>";
        }

        if (!ConstantTimeEquals(parts[1], _sessionToken))
        {
            Log(parts[0] + " rejected: unauthorized token");
            return "ERROR unauthorized";
        }

        if (isVault)
        {
            byte[] vaultPayload;
            try
            {
                vaultPayload = Convert.FromBase64String(parts[2]);
            }
            catch (Exception)
            {
                return "ERROR invalid vault payload base64";
            }

            if (vaultPayload.Length < 17 || vaultPayload.Length > 512)
            {
                return "ERROR invalid vault payload size";
            }

            Log("VAULT request accepted (" + vaultPayload.Length + "B)");

            AuthResult vaultResult = await ExchangeGattAsync(
                VaultRequestUuid,
                VaultResponseUuid,
                vaultPayload
            );

            if (vaultResult == null || vaultResult.Signature == null)
            {
                return "ERROR vault timeout";
            }

            return "VAULT_RESP " +
                Convert.ToBase64String(vaultResult.Signature) +
                " " + vaultResult.GattRttMs;
        }

        byte[] nonce;

        try
        {
            nonce = HexToBytes(parts[2]);
        }
        catch (Exception)
        {
            return "ERROR invalid nonce hex";
        }

        if (nonce.Length != 16)
        {
            return "ERROR nonce must be 16 bytes";
        }

        Log("AUTH request accepted (16B nonce)");

        AuthResult result = await ExchangeGattAsync(
            ChallengeUuid,
            SignatureUuid,
            nonce
        );

        if (result == null || result.Signature == null)
        {
            return "ERROR authentication timeout";
        }

        return "SIGNATURE " +
            Convert.ToBase64String(result.Signature) +
            " " + result.GattRttMs;
    }

    private static async Task<AuthResult> ExchangeGattAsync(
        Guid readCharUuid,
        Guid writeCharUuid,
        byte[] requestPayload)
    {
        if (_cachedProvider == null ||
            _cachedReadUuid != readCharUuid ||
            _cachedWriteUuid != writeCharUuid)
        {
            if (_cachedProvider != null)
            {
                try
                {
                    _cachedProvider.StopAdvertising();
                }
                catch
                {
                }
                _cachedProvider = null;
                _cachedReadChar = null;
                _cachedWriteChar = null;
            }

            BluetoothAdapter adapter =
                await BluetoothAdapter.GetDefaultAsync();

            if (adapter == null ||
                !adapter.IsLowEnergySupported ||
                !adapter.IsPeripheralRoleSupported)
            {
                throw new InvalidOperationException(
                    "Bluetooth peripheral role is unavailable"
                );
            }

            GattServiceProviderResult providerResult =
                await GattServiceProvider.CreateAsync(ServiceUuid);

            if (providerResult.Error != BluetoothError.Success)
            {
                throw new InvalidOperationException(
                    "CreateAsync failed: " + providerResult.Error
                );
            }

            GattServiceProvider newProvider = providerResult.ServiceProvider;

            GattLocalCharacteristicParameters challengeParameters =
                new GattLocalCharacteristicParameters
                {
                    CharacteristicProperties =
                        GattCharacteristicProperties.Read,
                    ReadProtectionLevel = GattProtectionLevel.Plain,
                    WriteProtectionLevel = GattProtectionLevel.Plain
                };

            GattLocalCharacteristicResult challengeResult =
                await newProvider.Service.CreateCharacteristicAsync(
                    readCharUuid,
                    challengeParameters
                );

            if (challengeResult.Error != BluetoothError.Success)
            {
                throw new InvalidOperationException(
                    "Request characteristic failed: " +
                    challengeResult.Error
                );
            }

            GattLocalCharacteristicParameters signatureParameters =
                new GattLocalCharacteristicParameters
                {
                    CharacteristicProperties =
                        GattCharacteristicProperties.Write,
                    ReadProtectionLevel = GattProtectionLevel.Plain,
                    WriteProtectionLevel = GattProtectionLevel.Plain
                };

            GattLocalCharacteristicResult signatureResult =
                await newProvider.Service.CreateCharacteristicAsync(
                    writeCharUuid,
                    signatureParameters
                );

            if (signatureResult.Error != BluetoothError.Success)
            {
                throw new InvalidOperationException(
                    "Response characteristic failed: " +
                    signatureResult.Error
                );
            }

            _cachedProvider = newProvider;
            _cachedReadChar = challengeResult.Characteristic;
            _cachedWriteChar = signatureResult.Characteristic;
            _cachedReadUuid = readCharUuid;
            _cachedWriteUuid = writeCharUuid;
            Log("Initialized reusable GattServiceProvider (" + readCharUuid + ")");
        }

        GattServiceProvider provider = _cachedProvider;
        GattLocalCharacteristic challengeCharacteristic = _cachedReadChar;
        GattLocalCharacteristic signatureCharacteristic = _cachedWriteChar;

        var resultSource =
            new TaskCompletionSource<AuthResult>(
                TaskCreationOptions.RunContinuationsAsynchronously
            );

        long challengeReadTicks = 0;

        Windows.Foundation.TypedEventHandler<
            GattLocalCharacteristic,
            GattReadRequestedEventArgs> readHandler =
                async (sender, args) =>
                {
                    var deferral = args.GetDeferral();
                    try
                    {
                        GattReadRequest request =
                            await args.GetRequestAsync();

                        if (request != null)
                        {
                            int offset = (int)request.Offset;
                            if (offset > requestPayload.Length)
                            {
                                request.RespondWithProtocolError(0x07);
                            }
                            else
                            {
                                if (offset == 0)
                                {
                                    Interlocked.Exchange(
                                        ref challengeReadTicks,
                                        Stopwatch.GetTimestamp()
                                    );
                                }
                                int remaining = requestPayload.Length - offset;
                                byte[] slice = new byte[remaining];
                                Buffer.BlockCopy(requestPayload, offset, slice, 0, remaining);
                                request.RespondWithValue(slice.AsBuffer());
                            }
                        }
                    }
                    catch (Exception error)
                    {
                        Log("READ ERROR " + error.Message);
                    }
                    finally
                    {
                        deferral.Complete();
                    }
                };

        Windows.Foundation.TypedEventHandler<
            GattLocalCharacteristic,
            GattWriteRequestedEventArgs> writeHandler =
                async (sender, args) =>
                {
                    var deferral = args.GetDeferral();
                    try
                    {
                        GattWriteRequest request =
                            await args.GetRequestAsync();

                        if (request == null)
                        {
                            return;
                        }

                        if (request.Offset != 0)
                        {
                            request.RespondWithProtocolError(0x07);
                            return;
                        }

                        byte[] signature = request.Value.ToArray();
                        long startTicks = Interlocked.Read(ref challengeReadTicks);
                        long rttMs = -1;
                        if (startTicks > 0)
                        {
                            long delta = Stopwatch.GetTimestamp() - startTicks;
                            rttMs = (long)Math.Round(
                                (double)delta * 1000.0 / Stopwatch.Frequency
                            );
                        }

                        try
                        {
                            request.Respond();
                        }
                        catch (Exception respondErr)
                        {
                            Log("WRITE RESPOND WARN " + respondErr.Message);
                        }

                        resultSource.TrySetResult(
                            new AuthResult
                            {
                                Signature = signature,
                                GattRttMs = rttMs
                            }
                        );
                    }
                    catch (Exception error)
                    {
                        Log("WRITE ERROR " + error);
                        resultSource.TrySetException(error);
                    }
                    finally
                    {
                        deferral.Complete();
                    }
                };

        challengeCharacteristic.ReadRequested += readHandler;
        signatureCharacteristic.WriteRequested += writeHandler;

        var advertisingParameters =
            new GattServiceProviderAdvertisingParameters
            {
                IsConnectable = true,
                IsDiscoverable = true
            };

        Windows.Foundation.TypedEventHandler<
            GattServiceProvider,
            GattServiceProviderAdvertisementStatusChangedEventArgs> advStatusHandler =
                (sender, args) =>
                {
                    Log(
                        "AdvertisementStatusChanged: Status=" + args.Status +
                        ", Error=" + args.Error
                    );
                };

        provider.AdvertisementStatusChanged += advStatusHandler;

        try
        {
            provider.StartAdvertising(advertisingParameters);
            Log(
                "Advertising service " + ServiceUuid +
                " (status=" + provider.AdvertisementStatus + ")"
            );

            Task completed = await Task.WhenAny(
                resultSource.Task,
                Task.Delay(TimeSpan.FromSeconds(
                    AuthenticationTimeoutSeconds))
            );

            if (completed != resultSource.Task)
            {
                return null;
            }

            AuthResult result = await resultSource.Task;

            Log(
                "Received signature " + result.Signature.Length +
                " bytes (gattRttMs=" + result.GattRttMs + ")"
            );
            return result;
        }
        finally
        {
            provider.AdvertisementStatusChanged -= advStatusHandler;
            challengeCharacteristic.ReadRequested -= readHandler;
            signatureCharacteristic.WriteRequested -= writeHandler;
            provider.StopAdvertising();
            Log("Advertising stopped");
        }
    }

    private static void InitializeSessionToken()
    {
        byte[] tokenBytes = new byte[32];
        using (var rng = RandomNumberGenerator.Create())
        {
            rng.GetBytes(tokenBytes);
        }

        _sessionToken = BytesToHex(tokenBytes);

        string directory = Path.Combine(
            Environment.GetFolderPath(
                Environment.SpecialFolder.LocalApplicationData
            ),
            "WatchKey"
        );
        Directory.CreateDirectory(directory);

        string tokenPath = Path.Combine(directory, "bridge.token");
        File.WriteAllText(tokenPath, _sessionToken, Encoding.ASCII);

        try
        {
            var security = new FileSecurity();
            security.SetAccessRuleProtection(true, false);

            SecurityIdentifier currentUser = WindowsIdentity.GetCurrent().User;
            if (currentUser != null)
            {
                security.AddAccessRule(
                    new FileSystemAccessRule(
                        currentUser,
                        FileSystemRights.FullControl,
                        AccessControlType.Allow
                    )
                );
            }

            security.AddAccessRule(
                new FileSystemAccessRule(
                    new SecurityIdentifier(WellKnownSidType.LocalSystemSid, null),
                    FileSystemRights.FullControl,
                    AccessControlType.Allow
                )
            );

            security.AddAccessRule(
                new FileSystemAccessRule(
                    new SecurityIdentifier(WellKnownSidType.BuiltinAdministratorsSid, null),
                    FileSystemRights.FullControl,
                    AccessControlType.Allow
                )
            );

            File.SetAccessControl(tokenPath, security);
        }
        catch (Exception err)
        {
            Log("TOKEN ACL WARN " + err.Message);
        }
    }

    private static bool ConstantTimeEquals(string a, string b)
    {
        if (string.IsNullOrEmpty(a) || string.IsNullOrEmpty(b))
        {
            return false;
        }

        string ua = a.ToUpperInvariant();
        string ub = b.ToUpperInvariant();
        if (ua.Length != ub.Length)
        {
            return false;
        }

        int diff = 0;
        for (int i = 0; i < ua.Length; i++)
        {
            diff |= (ua[i] ^ ub[i]);
        }
        return diff == 0;
    }

    private static byte[] HexToBytes(string value)
    {
        if (value.Length % 2 != 0)
        {
            throw new FormatException("Odd hex length");
        }

        byte[] bytes = new byte[value.Length / 2];

        for (int index = 0; index < bytes.Length; index++)
        {
            bytes[index] = Convert.ToByte(
                value.Substring(index * 2, 2),
                16
            );
        }

        return bytes;
    }

    private static string BytesToHex(byte[] value)
    {
        var builder = new StringBuilder(value.Length * 2);

        foreach (byte item in value)
        {
            builder.Append(item.ToString("X2"));
        }

        return builder.ToString();
    }

    private static void Log(string message)
    {
        try
        {
            string directory = Path.Combine(
                Environment.GetFolderPath(
                    Environment.SpecialFolder.LocalApplicationData
                ),
                "WatchKey"
            );

            Directory.CreateDirectory(directory);

            File.AppendAllText(
                Path.Combine(directory, "BleBridge.log"),
                DateTime.Now.ToString("O") +
                " " + message + Environment.NewLine
            );
        }
        catch
        {
        }
    }
}
