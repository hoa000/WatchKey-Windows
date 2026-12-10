; WatchKey for Windows - Standard Inno Setup Installer Script
#define MyAppName "WatchKey"
#define MyAppVersion "1.0.0"
#define MyAppPublisher "WatchKey"
#define MyAppExeName "WatchKeyManager.exe"

[Setup]
AppId={{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher={#MyAppPublisher}
DefaultDirName={autopf}\{#MyAppName}
DefaultGroupName={#MyAppName}
DisableProgramGroupPage=yes
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir=dist
OutputBaseFilename=WatchKeySetup-v{#MyAppVersion}-win-x64
SetupIconFile=WatchKeyManager\Assets\watchkey-flat.ico
UninstallDisplayIcon={app}\{#MyAppExeName}
UninstallDisplayName=WatchKey for Windows
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern
CloseApplications=yes
RestartApplications=no

[Languages]
Name: "chinesesimplified"; MessagesFile: "compiler:Languages\ChineseSimplified.isl"

[Tasks]
Name: "desktopicon"; Description: "创建桌面快捷方式"; GroupDescription: "附加任务："
Name: "autostart"; Description: "开机自动显示托盘图标"; GroupDescription: "附加任务："

[Dirs]
Name: "{commonappdata}\WatchKey"; Permissions: admins-full system-full

[Files]
Source: "WatchKeyManager\publish\WatchKeyManager.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "NativeService\build-x64\WatchKeyTray.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "NativeService\build-x64\WatchKeyService.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "NativeService\build-x64\WatchKeyVaultCli.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "NativeService\build-x64\WatchKeyCredentialProvider.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "watchkey_public_key.der"; DestDir: "{commonappdata}\WatchKey"; Flags: onlyifdoesntexist skipifsourcedoesntexist

[Icons]
Name: "{group}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"
Name: "{group}\卸载 {#MyAppName}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; Tasks: desktopicon

[Run]
; Harden C:\ProgramData\WatchKey ACL and install/start WatchKeyService silently during installation
Filename: "icacls.exe"; Parameters: """{commonappdata}\WatchKey"" /inheritance:r /grant:r ""SYSTEM:(OI)(CI)F"" ""Administrators:(OI)(CI)F"""; Flags: runhidden waituntilterminated
Filename: "sc.exe"; Parameters: "create WatchKeyService binPath= ""\""{app}\WatchKeyService.exe\"""" start= auto depend= bthserv obj= LocalSystem DisplayName= ""WatchKey Native Bluetooth Auth Service"""; Flags: runhidden waituntilterminated
Filename: "sc.exe"; Parameters: "failure WatchKeyService reset= 86400 actions= restart/3000/restart/5000/restart/10000"; Flags: runhidden waituntilterminated
Filename: "sc.exe"; Parameters: "start WatchKeyService"; Flags: runhidden waituntilterminated
; Register lightweight C++ tray host (WatchKeyTray.exe, ~1.5 MB RAM)
Filename: "powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -Command ""Remove-ItemProperty -Path 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run' -Name 'WatchKeyManager' -ErrorAction SilentlyContinue; $act = New-ScheduledTaskAction -Execute '{app}\WatchKeyTray.exe'; $trg = New-ScheduledTaskTrigger -AtLogOn -User $env:USERNAME; $pri = New-ScheduledTaskPrincipal -UserId $env:USERNAME -LogonType Interactive -RunLevel Highest; $set = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Seconds 0); Register-ScheduledTask -TaskName 'WatchKeyManagerTray' -Action $act -Trigger $trg -Principal $pri -Settings $set -Force | Out-Null"""; Flags: runhidden waituntilterminated; Tasks: autostart
Filename: "{app}\WatchKeyTray.exe"; Flags: nowait runhidden postinstall skipifsilent
; Launch WatchKey control panel on finish
Filename: "{app}\{#MyAppExeName}"; Description: "立即打开 WatchKey"; Flags: nowait postinstall skipifsilent runascurrentuser

[UninstallRun]
; Safely unregister WatchKey Credential Provider (never touches built-in Windows providers) and remove service
Filename: "powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -Command ""Unregister-ScheduledTask -TaskName 'WatchKeyManagerTray' -Confirm:$false -ErrorAction SilentlyContinue; Remove-ItemProperty -Path 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run' -Name 'WatchKeyManager' -ErrorAction SilentlyContinue; Remove-Item 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\{{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}' -Recurse -Force -ErrorAction SilentlyContinue; Remove-Item 'HKLM:\SOFTWARE\Classes\CLSID\{{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}' -Recurse -Force -ErrorAction SilentlyContinue"""; Flags: runhidden waituntilterminated; RunOnceId: "RemoveWatchKeyCP"
Filename: "taskkill.exe"; Parameters: "/F /IM WatchKeyManager.exe"; Flags: runhidden waituntilterminated; RunOnceId: "KillWatchKeyMgr"
Filename: "taskkill.exe"; Parameters: "/F /IM WatchKeyTray.exe"; Flags: runhidden waituntilterminated; RunOnceId: "KillWatchKeyTray"
Filename: "sc.exe"; Parameters: "stop WatchKeyService"; Flags: runhidden waituntilterminated; RunOnceId: "StopWatchKeySvc"
Filename: "sc.exe"; Parameters: "delete WatchKeyService"; Flags: runhidden waituntilterminated; RunOnceId: "DeleteWatchKeySvc"

[Code]
function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  ResultCode: Integer;
begin
  Result := '';
  Exec('taskkill.exe', '/F /IM WatchKeyManager.exe', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
  Exec('sc.exe', 'stop WatchKeyService', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
  Exec('sc.exe', 'delete WatchKeyService', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
  Exec('sc.exe', 'stop WatchKeyMockAuth', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
  Exec('sc.exe', 'delete WatchKeyMockAuth', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
  Sleep(500);
end;
