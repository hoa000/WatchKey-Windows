# WatchKey BLE Bridge

Windows BLE Peripheral companion for the reverse challenge-response flow.

## Build and install

```powershell
powershell -ExecutionPolicy Bypass -File .\BleBridge\BootstrapTools.ps1
.\BleBridge\Build.ps1
```

Run the following once from an elevated PowerShell to trust the development
signing certificate and install the MSIX:

```powershell
.\BleBridge\Install.ps1
```

The install script creates `CN=WatchKeyDev`, adds it to
`LocalMachine\TrustedPeople` and `LocalMachine\Root`, then installs
`WatchKey.BleBridge.msix`.

## Run an authentication

```powershell
.\.venv\Scripts\python.exe .\watchkey_auth_test.py --iterations 3
```

The Python client starts the packaged bridge when needed, sends a 16-byte
nonce, receives the watch signature, and verifies it with
`watchkey_public_key.der`.

## Run the persistent agent

Test for 30 seconds:

```powershell
chcp 65001
$env:PYTHONUTF8 = "1"
.\.venv\Scripts\python.exe .\watchkey_agent.py --duration 30
```

Run continuously:

```powershell
.\.venv\Scripts\python.exe .\watchkey_agent.py
```

Install or remove the current-user logon task:

```powershell
.\Install-Agent.ps1
.\Uninstall-Agent.ps1
```

Agent state is written atomically to:

```text
%LOCALAPPDATA%\WatchKey\agent-status.json
```

Logs are written to:

```text
%LOCALAPPDATA%\WatchKey\agent.log
```

The current agent only authenticates and reports `FAR`,
`NEAR_UNAUTHENTICATED`, or `AUTHENTICATED`. Auto-lock is enabled by
default: if the current Agent process authenticated successfully, then
the watch disappears for the configured timeout and grace period, the
Agent calls `LockWorkStation`.

Useful overrides:

```powershell
# Disable auto-lock.
.\.venv\Scripts\python.exe .\watchkey_agent.py --disable-auto-lock

# Test lock decisions without locking Windows.
.\.venv\Scripts\python.exe .\watchkey_agent.py --lock-dry-run

# Shorter thresholds for controlled testing.
.\.venv\Scripts\python.exe .\watchkey_agent.py `
    --far-timeout-seconds 5 `
    --lock-grace-seconds 3 `
    --lock-dry-run
```

The Agent does not unlock Windows.
