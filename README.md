# WatchKey for Windows

通过智能手表（OPPO Watch X3 / Android / Wear OS）实现蓝牙靠近无感解锁与离开自动锁屏的 Windows 11 本地安全套件。

本项目基于公开 Windows API 独立实现，融合 **BLE 广播测距 + 经典蓝牙 RFCOMM 按需直连 + 双密钥信封加密保险库 + Session 0 `LocalSystem` 服务 + Windows Credential Provider V2**，在不屏蔽系统原生密码/PIN 登录入口的前提下提供近距无感解锁能力。

> **免责声明（使用前必读）**
> 本项目涉及 Windows 系统级登录组件（`Credential Provider`）与 `LocalSystem` 后台服务。尽管已内置原生密码/PIN 入口保留、安全模式自动旁路、崩溃熔断及手表端紧急解除等多重兜底保护，但受限于不同 Windows 版本、系统更新、第三方安全软件及蓝牙驱动环境差异，仍无法保证在所有机器上 100% 无异常。
> **强烈建议先在 Windows 虚拟机（VMware / Hyper-V / VirtualBox）中完整自测安装、解锁、锁屏及紧急恢复流程通过后，再在主力电脑上实装。** 安装与使用本软件所产生的任何风险（包括但不限于系统登录异常、误锁或数据损失）均由使用者自行承担，作者不承担任何直接或间接责任。

---

## 核心特性

- **双信道蓝牙架构（零 Wi-Fi / 零 MSIX）**
  - **BLE 不可连接广播测距**（UUID `7d2a0001-8f3b-4c91-a2d0-123456789abc`）：手表发送 30 字节单包广播（含 `0x7D2A` Manufacturer Data 与形态/触发/充电标志位），为 PC 提供实时 RSSI 测距。
  - **经典蓝牙 RFCOMM 按需直连**（UUID `7d2a0021-8f3b-4c91-a2d0-123456789abc`）：靠近趋势预建连，零扫描争抢，低延迟完成挑战应答与密钥解包。
- **双密钥隔离与 `WKV4` 信封加密保险库**
  - 手表端 Android Keystore 持有 `watchkey_device_identity_v1`（ECDSA P-256 身份签名）与 `watchkey_vault_wrap_v1`（RSA-2048 OAEP-SHA256 / MGF1-SHA1 解包 `DEK`），私钥永不离开硬件/Keystore。
  - PC 端使用随机 256-bit `DEK` 以 AES-256-GCM 加密凭据（绑定注册表 `MachineGuid` 与 `UserSID` AAD），`DEK` 经手表公钥包裹后外层再套 `CryptProtectData(CRYPTPROTECT_LOCAL_MACHINE)` 落盘至 `C:\ProgramData\WatchKey\vault.bin`。
  - 解锁时通过一次性内存 **ECDH P-256 + HKDF-SHA256** 重封装 `DEK`，双向 ECDSA 验签并校验 RTT 上限，凭据经 `SYSTEM`-only 命名管道 `\\.\pipe\WatchKeyCpAuth`（SDDL `D:(A;;GA;;;SY)`）与命名事件 `Global\WatchKeyGrantReady` 单次移交 `LogonUI.exe` 内的 `WatchKeyCredentialProvider.dll` 提交 LSA，消费后立即 `SecureZeroMemory` 清零。
- **在腕/锁屏门禁与防误锁机制**
  - 手表端校验 **在腕传感器（`LLOB` type 34）** 与 **未锁屏状态（`KeyguardManager`）**，支持可选交互式确认弹窗，并区分「在腕 / 离腕充电 / 离腕未充电」广播省电策略。
  - PC 端自动锁屏结合 `WTSINFO::LastInputTime` 键鼠空闲门禁（`auto_lock_idle_sec`，默认 15 秒），避免摘表充电或调试时误锁正在使用的电脑。
- **多设备管理（`WKV4`）**
  - 支持 `devices.json` 多设备注册表、主备优先级调度、通过已有在线设备免重输密码扩容（`add-device-slot`）及单设备吊销（`revoke-device`），并向后兼容 `WKV3` 保险库。

---

## 仓库结构

```text
WatchKey-Windows/
├── NativeService/               # Windows 原生 C++20 套件与构建/安装脚本
│   ├── WatchKeyService.cpp      # Session 0 LocalSystem 常驻服务（BLE 测距、RFCOMM、锁屏/空闲门禁、管道授权）
│   ├── WatchKeyCredentialProvider.cpp # LogonUI Credential Provider V2（CLSID {9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}）
│   ├── WatchKeyVaultCli.cpp     # 纯 CNG 保险库命令行工具（enroll / seal / add-device-slot / revoke-device / unwrap-test）
│   ├── WatchKeyTray.cpp         # 轻量级 C++ 系统托盘程序
│   ├── WatchKeyCrypto.h         # CNG 密码学封装与 WKV3/WKV4 信封编解码
│   ├── WatchKeyVaultOps.h       # 保险库封装与传输解耦逻辑
│   ├── WatchKeyTransport.h      # 传输层抽象接口 ITransport
│   ├── WatchKeyRfcommClient.h   # 经典蓝牙 RFCOMM 客户端实现
│   ├── WatchKeyDeviceRegistry.h # 多设备注册表（devices.json）与 config.ini 迁移
│   ├── WatchKeyCryptoTests.cpp  # C++ 密码学与信封编解码单元测试
│   ├── Build-Native.ps1         # MSVC x64 编译与单元测试脚本
│   ├── Install-WatchKeySuite.ps1
│   └── Uninstall-WatchKeySuite.ps1
├── WatchKeyManager/             # .NET 8 WPF 桌面控制面板（WPF-UI / Fluent UI）
├── WatchApp/                    # Android / 手表端 Gradle 多模块工程
│   ├── watchkey-core/           # 跨机型共享核心（BLE 广播、PresenceGate、RFCOMM 服务端、Keystore 管理）
│   ├── app-watch-oppo/          # OPPO Watch X3（Android 11 / armeabi-v7a）专用模块
│   └── app-watch-wearos-android/# 通用 Android / Wear OS 手表模块
├── CredentialProvider/          # 早期零依赖原型与紧急恢复脚本
│   └── Scripts/Emergency-Remove-WatchKeyProvider.ps1
├── Build-ReleaseInstaller.ps1   # 全量编译并调用 Inno Setup 生成安装包
├── WatchKeySetup.iss            # Inno Setup 安装包脚本
└── WATCHKEY_PLAN_AND_DESIGN.md  # 项目全景规划、架构设计与演进文档
```

---

## 环境要求与构建指南

### 前置依赖
- **Windows 原生套件**：Windows 11 SDK + MSVC x64 Build Tools（C++20）
- **控制面板 GUI**：.NET 8 SDK
- **安装包打包（可选）**：Inno Setup 6 或 7（`ISCC.exe`）
- **手表端**：JDK / Android SDK（通过 `WatchApp\gradlew.bat` 构建）

### 1. 构建 Windows 原生 C++ 套件与运行单测

```powershell
.\NativeService\Build-Native.ps1
```

该脚本会以 `/W4 /WX /guard:cf /sdl /Qspectre /CETCOMPAT` 编译 `WatchKeyVaultCli.exe`、`WatchKeyService.exe`、`WatchKeyTray.exe`、`WatchKeyCredentialProvider.dll` 及 `WatchKeyCryptoTests.exe` 到 `NativeService\build-x64\`，并自动执行密码学单元测试。

### 2. 发布 WatchKeyManager 控制面板

```powershell
dotnet publish WatchKeyManager\WatchKeyManager.csproj -c Release -o WatchKeyManager\publish
```

### 3. 一键打包标准安装程序

```powershell
.\Build-ReleaseInstaller.ps1
```

编译产物输出至 `dist\WatchKeySetup-v1.2.0-win-x64.exe`。

### 4. 构建手表端 APK

```powershell
cd WatchApp
# OPPO Watch X3 版本
.\gradlew.bat :app-watch-oppo:assembleDebug --console=plain
# 通用 Android / Wear OS 版本
.\gradlew.bat :app-watch-wearos-android:assembleDebug --console=plain
```

> **重要提示**：已配对的手表端设备请使用 `adb install -r <apk>` 覆盖安装，**切勿**执行 `adb uninstall` 或清除应用数据，否则会销毁 Android Keystore 中的设备身份私钥。

---

## 运行目录与紧急恢复

### 数据与日志目录
所有运行时配置、保险库与日志均存放在 `C:\ProgramData\WatchKey\`（仅 `SYSTEM` 与 `Administrators` 可访问）：
- `config.ini` / `devices.json` / `status.json` / `vault.bin`
- `watchkey-service.log` / `watchkey-cp.log`

### Credential Provider 防砖与紧急恢复
WatchKey 始终保留 Windows 原生密码与 PIN 登录入口，并在 `WatchKeyCredentialProvider.dll` 内置了三道防砖保护：
- **安全模式自动旁路**：检测到系统处于安全模式（`SM_CLEANBOOT != 0`）时直接跳过加载。
- **崩溃熔断（Crash Guard）**：核心路径连续 2 次异常未正常返回时自动熔断跳过，不再介入 `LogonUI`。
- **手表远程紧急解除**：在手表 App 底部点击「紧急解除 PC」并二次确认后，手表通过 ECDSA 签名信道通知 `WatchKeyService` 立即写入 `emergency-disabled.flag`、暂停自动锁屏并移除 Credential Provider 注册表项（保留保险库与配对密钥）；用密码进入桌面后，在 **WatchKeyManager 主页顶部点击「一键恢复启用」** 即可秒恢复，无需重装或重配对。

如怀疑 Credential Provider 影响登录界面，也可通过以下任意方式零依赖移除（CLSID：`{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}`）：

1. **管理员 PowerShell 一键卸载（正常模式或安全模式）**：
   ```powershell
   .\NativeService\Uninstall-WatchKeySuite.ps1
   # 或零依赖紧急清理脚本：
   .\CredentialProvider\Scripts\Emergency-Remove-WatchKeyProvider.ps1
   ```
2. **安全模式命令行删除注册表项**：
   ```cmd
   reg delete "HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}" /f
   reg delete "HKLM\SOFTWARE\Classes\CLSID\{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}" /f
   ```
3. **WinRE 恢复环境命令行离线移除**（注意：WinRE 中直接操作 `HKLM\SOFTWARE` 改的是内存盘而非 C 盘系统，需改名 DLL 或挂载离线注册表）：
   ```cmd
   :: 方法 A（最简单）：重命名 DLL，Windows 加载不到会自动跳过并显示原生密码框
   ren "C:\Program Files\WatchKey\WatchKeyCredentialProvider.dll" WatchKeyCredentialProvider.dll.bak

   :: 方法 B：挂载 C 盘离线注册表后删除对应项（如系统盘在 WinRE 中不是 C: 请先用 diskpart / dir 确认盘符）
   reg load HKLM\OFFLINE C:\Windows\System32\config\SOFTWARE
   reg delete "HKLM\OFFLINE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}" /f
   reg delete "HKLM\OFFLINE\Classes\CLSID\{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}" /f
   reg unload HKLM\OFFLINE
   ```

---

## 更多文档

详细的协议演进、安全边界分析与各阶段验收记录请参阅 [WATCHKEY_PLAN_AND_DESIGN.md](WATCHKEY_PLAN_AND_DESIGN.md)。

---

## 开源协议

本项目基于 [MIT License](LICENSE) 开源。
