# WatchKey for Windows

通过智能手表（OPPO Watch X3 / X2、Wear OS / Android 手表）实现蓝牙靠近无感解锁与离开自动锁屏的 Windows 11 本地安全套件。

本项目基于公开 Windows API 独立实现，融合 **BLE 广播测距 + 经典蓝牙 RFCOMM 按需直连 + 双密钥信封加密保险库 + Session 0 `LocalSystem` 服务 + Windows Credential Provider V2**，在不屏蔽系统原生密码/PIN 登录入口的前提下提供近距无感解锁能力。

> **免责声明（使用前必读）**
> 本项目涉及 Windows 系统级登录组件（`Credential Provider`）与 `LocalSystem` 后台服务。尽管已内置原生密码/PIN 入口保留、安全模式自动旁路、崩溃熔断及手表端紧急解除等多重兜底保护，但受限于不同 Windows 版本、系统更新、第三方安全软件及蓝牙驱动环境差异，仍无法保证在所有机器上 100% 无异常。
> **强烈建议先在 Windows 虚拟机（VMware / Hyper-V / VirtualBox）中完整自测安装、解锁、锁屏及紧急恢复流程通过后，再在主力电脑上实装。** 安装与使用本软件所产生的任何风险（包括但不限于系统登录异常、误锁或数据损失）均由使用者自行承担，作者不承担任何直接或间接责任。

---

## 快速安装与使用指南

### 前置条件
- **电脑端**：Windows 11（64 位 x64），具备蓝牙 4.0+ 适配器（支持 BLE + 经典蓝牙）。
- **手表端**：
  - 国行 OPPO Watch X3 / X2（ColorOS Watch，Android 11，32 位 `armeabi-v7a`），或
  - 其他支持 BLE 广播与经典蓝牙 RFCOMM 的 Wear OS / Android 手表。
- **重要建议**：首次接触本项目请先在 **Windows 虚拟机** 中跑通一遍完整流程，熟悉紧急恢复方式后再安装到主力电脑。

---

### 第一步：下载并安装双端软件

前往 [GitHub Releases](https://github.com/hoa000/WatchKey-Windows/releases) 下载对应版本的安装包：

#### 1. 安装 Windows 端
1. 下载 `WatchKeySetup-v1.2.0-win-x64.exe` 并双击运行（需要管理员权限）。
2. 按安装向导完成安装，安装程序会自动部署：
   - 后台服务 `WatchKeyService`（`LocalSystem`，随系统启动）
   - 轻量级托盘图标 `WatchKeyTray.exe`（右下角任务栏显示状态）
   - 桌面控制面板 `WatchKeyManager.exe`
   - 锁屏组件 `WatchKeyCredentialProvider.dll`（默认待控制面板一键开启）

#### 2. 安装手表端
根据手表型号选择对应 APK 侧载安装（推荐使用 ADB 命令行）：
- **OPPO Watch X3 / X2**：下载 `WatchKey-OPPO-Watch-v1.2.0.apk`
  ```bash
  adb install -r WatchKey-OPPO-Watch-v1.2.0.apk
  ```
- **通用 Wear OS / Android 手表**：下载 `WatchKey-WearOS-Android-v1.2.0.apk`
  ```bash
  adb install -r WatchKey-WearOS-Android-v1.2.0.apk
  ```

> **升级重要提醒**：已配对的手表升级新版本时，**务必使用 `adb install -r` 覆盖安装，切勿卸载或清除应用数据**，否则会销毁手表 Android Keystore 中的设备私钥，导致需要重新配对。

#### 3. 首次启动手表端
1. 在手表上打开 **WatchKey** App。
2. 点击主界面的 **「开启」**，按系统提示授予 **蓝牙权限**、**位置权限**（Android 11 BLE 广播所需）和 **通知权限**。
3. 开启成功后，手表界面显示绿色圆点 **「已就绪」**（OPPO Watch 表盘顶部会显示常驻状态指示器）。

---

### 第二步：在 Windows 系统蓝牙中配对连接手表

WatchKey 使用 **BLE 广播测距 + 经典蓝牙 RFCOMM 直连**，因此在进入控制面板配对前，**必须先在 Windows 系统蓝牙里完成一次经典蓝牙配对**：

1. 打开 Windows **设置 → 蓝牙和其他设备 → 添加设备 → 蓝牙**。
2. 找到你的手表（如 `OPPO Watch X3 xxxx`），完成系统配对并确认配对码一致。
3. 配对完成后，不需要让手表一直显示“已连接”，只要停留在 Windows「已配对设备」列表中即可（WatchKey 会在靠近解锁时自动按需建立 RFCOMM 连接）。

---

### 第三步：在 WatchKeyManager 完成 3 步初始化

从桌面快捷方式或右下角托盘图标打开 **WatchKey 控制面板（WatchKeyManager）**，主页顶部会显示 3 步引导卡片：

1. **步骤 1：配对你的手表设备**
   - 点击 **「去配对」** → 进入「设备与配对」页 → 点击 **「添加设备」**（或「重新配对」）。
   - 选择已配对的蓝牙手表（确保手表端 WatchKey 处于「已就绪」状态），等待同步手表身份公钥与保险库公钥完成。
2. **步骤 2：加密保存电脑登录密码**
   - 点击 **「保存密码」**，输入你的 Windows 登录用户名与**真实登录密码**（注意：**不是** 4/6 位 Windows Hello PIN，而是帐户登录密码）。
   - 不确定用户名时，可在命令行输入 `whoami` 查看（本地账户如 `hao`；微软账户可填 `whoami` 显示的账户名或绑定邮箱）。
   - 密码会使用随机 256-bit `DEK` 经 AES-256-GCM 加密，并由手表硬件公钥包裹后落盘到 `C:\ProgramData\WatchKey\vault.bin`，本机无法单独明文还原。
3. **步骤 3：开启 Windows 锁屏解锁支持**
   - 点击 **「一键开启」**（或在「系统与日志」页打开 **「锁屏解锁支持」** 开关）。
   - 该操作仅增量注册 WatchKey Credential Provider，**不会屏蔽**原有的密码、PIN、指纹或人脸登录入口。
4. **步骤 4：点击「测试解锁」验证链路**
   - 回到主页，确认顶部已检测到手表信号（绿色状态与信号格）。
   - 点击主页右侧 **「测试解锁」**，验证 BLE + RFCOMM 验签与保险库解包是否全部通过。
   - 测试通过后，按 `Win + L` 锁屏，戴着手表靠近电脑即可体验无感解锁！

---

### 第四步：日常使用与推荐配置

- **靠近自动解锁**（主页开关）：开启后，靠近锁屏电脑会自动提交解锁进入桌面；关闭时，会在锁屏界面出现「WatchKey 手表解锁」磁贴，需手动点一下确认。
- **离开自动锁屏**（主页开关）：戴着手表离开电脑达到阈值后自动锁屏。已内置 **键鼠空闲门禁**（默认 15 秒内有操作不锁屏）与 **离腕充电识别**（摘表放在充电器上不误锁）。
- **锁屏后暂不解锁（秒）**：防止你刚按 `Win + L` 手动锁屏，因为人还在电脑前立刻又被手表解锁回去（建议 5~10 秒）。
- **手表端「解锁确认」开关**（手表主界面下划）：开启后，每次电脑请求解锁都会在手表弹出带「同意 / 拒绝」的通知确认，适合对安全性要求更高的场景。
- **距离阈值微调**：如果觉得解锁距离太远或太近，可在控制面板 **「设备与配对」** 中观察实时 RSSI 信号值（数值越接近 0 信号越强，如 `-45 dBm` 比 `-75 dBm` 更近），相应调高或调低靠近/离开阈值。

---

## 常见问题（FAQ）

- **Q：锁屏时手表没电、忘带或蓝牙坏了，电脑会进不去吗？**
  - **不会**。WatchKey 始终保留 Windows 原生密码与 PIN 登录，直接在锁屏界面切换「登录选项」用原来的密码/PIN 登录即可。
- **Q：提示解锁成功但进不去桌面，或提示密码错误？**
  - 请确认在「保存密码」时填写的是 **Windows 真实账户密码**，而不是 Windows Hello PIN。修改过 Windows 登录密码后，也需要在 WatchKeyManager 中重新保存一次密码。
- **Q：手表显示离腕或锁屏时为什么不解锁？**
  - 出于防盗安全设计，手表通过 **在腕传感器（LLOB）** 和 **手表锁屏状态** 门禁校验：只有**戴在手腕上且手表未锁定**时才会响应电脑解锁请求。
- **Q：电脑端改了自动锁屏抽风，或怀疑锁屏组件异常怎么办？**
  - 在手表端 WatchKey 主界面**向下滑动**，点击红色 **「紧急解除 PC」** 按钮并确认。电脑会立刻暂停自动锁屏并移除锁屏组件；用密码进入桌面后，打开 **WatchKeyManager 主页顶部点击「一键恢复启用」** 即可秒恢复，无需重装或重配对。

---

## 核心特性

- **双信道蓝牙架构（零 Wi-Fi / 零 MSIX）**
  - **BLE 不可连接广播测距**（UUID `7d2a0001-8f3b-4c91-a2d0-123456789abc`）：手表发送 30 字节单包广播（含 `0x7D2A` Manufacturer Data 与形态/触发/充电/紧急解除标志位），为 PC 提供实时 RSSI 测距。
  - **经典蓝牙 RFCOMM 按需直连**（UUID `7d2a0021-8f3b-4c91-a2d0-123456789abc`）：靠近趋势预建连，零扫描争抢，低延迟完成挑战应答与密钥解包。
- **双密钥隔离与 `WKV4` 信封加密保险库**
  - 手表端 Android Keystore 持有 `watchkey_device_identity_v1`（ECDSA P-256 身份签名）与 `watchkey_vault_wrap_v1`（RSA-2048 OAEP-SHA256 / MGF1-SHA1 解包 `DEK`），私钥永不离开硬件/Keystore。
  - PC 端使用随机 256-bit `DEK` 以 AES-256-GCM 加密凭据（绑定注册表 `MachineGuid` 与 `UserSID` AAD），`DEK` 经手表公钥包裹后外层再套 `CryptProtectData(CRYPTPROTECT_LOCAL_MACHINE)` 落盘至 `C:\ProgramData\WatchKey\vault.bin`。
  - 解锁时通过一次性内存 **ECDH P-256 + HKDF-SHA256** 重封装 `DEK`，双向 ECDSA 验签并校验 RTT 上限，凭据经 `SYSTEM`-only 命名管道 `\\.\pipe\WatchKeyCpAuth`（SDDL `D:(A;;GA;;;SY)`）与命名事件 `Global\WatchKeyGrantReady` 单次移交 `LogonUI.exe` 内的 `WatchKeyCredentialProvider.dll` 提交 LSA，消费后立即 `SecureZeroMemory` 清零。
- **在腕/锁屏门禁与防误锁机制**
  - 手表端校验 **在腕传感器（`LLOB` type 34）** 与 **未锁屏状态（`KeyguardManager`）**，支持可选交互式确认通知，并区分「在腕 / 离腕充电 / 离腕未充电」广播省电策略。
  - PC 端自动锁屏结合 `WTSINFO::LastInputTime` 键鼠空闲门禁（`auto_lock_idle_sec`，默认 15 秒），避免摘表充电或调试时误锁正在使用的电脑。
- **多设备管理（`WKV4`）**
  - 支持 `devices.json` 多设备注册表、主备优先级调度、通过已有在线设备免重输密码扩容（`add-device-slot`）及单设备吊销（`revoke-device`），并向后兼容 `WKV3` 保险库。

---

## 运行目录与紧急恢复

### 数据与日志目录
所有运行时配置、保险库与日志均存放在 `C:\ProgramData\WatchKey\`（仅 `SYSTEM` 与 `Administrators` 可访问）：
- `config.ini` / `devices.json` / `status.json` / `vault.bin`
- `watchkey-service.log` / `watchkey-cp.log`

### Credential Provider 防砖与紧急恢复
WatchKey 始终保留 Windows 原生密码与 PIN 登录入口，并在 `WatchKeyCredentialProvider.dll` 内置了三道防砖保护：
- **安全模式自动旁路**：检测到系统处于安全模式（`SafeBoot\Option`）时直接跳过加载。
- **崩溃熔断（Crash Guard）**：核心路径连续 2 次异常未正常返回时自动熔断跳过，不再介入 `LogonUI`。
- **手表远程紧急解除**：在手表 App 下划点击「紧急解除 PC」并二次确认后，手表通过 ECDSA 签名信道通知 `WatchKeyService` 立即写入 `emergency-disabled.flag`、暂停自动锁屏并移除 Credential Provider 注册表项（保留保险库与配对密钥）；用密码进入桌面后，在 **WatchKeyManager 主页顶部点击「一键恢复启用」** 即可秒恢复，无需重装或重配对。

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
│   ├── Update-WatchKeyHost.ps1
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

## 从源码构建（开发者指南）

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
# OPPO Watch X3 版本（Release 签名需在 WatchApp/local.properties 配置 keystore）
.\gradlew.bat :app-watch-oppo:assembleRelease --console=plain
# 通用 Android / Wear OS 版本
.\gradlew.bat :app-watch-wearos-android:assembleDebug --console=plain
```

---

## 更多文档

详细的协议演进、安全边界分析与各阶段验收记录请参阅 [WATCHKEY_PLAN_AND_DESIGN.md](WATCHKEY_PLAN_AND_DESIGN.md)。

---

## 开源协议

本项目基于 [MIT License](LICENSE) 开源。
