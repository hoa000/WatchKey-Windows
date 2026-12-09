# WatchKey Agent 项目交接文档

交接日期：2026-12-08

本文面向下一位接手的 AI Agent，说明项目目标、当前完成度、真实架构、关键文件、
构建与测试方法、已验证边界、已知风险和后续计划。开始修改前请先完整阅读本文。

## 1. 当前阶段

已经完成：

- 手表端 ECDSA P-256 / Android Keystore 身份密钥。
- 首次公钥注册和人工指纹核验。
- Windows 反向 BLE Challenge-Response 身份认证。
- Windows MSIX BLE 桥接程序。
- Windows 常驻认证 Agent。
- BLE RSSI 靠近/离开状态机。
- 周期重认证。
- 手表离开后的 Windows 自动锁屏。
- 正向 vs 反向 GATT 历史核查与原生 WinRT 非 MSIX 探针真机验证（最终定案：**路线 B，保留反向 GATT**）。
- 手表端 `WatchKeyService.kt` 正向 GATT 读取修复（`0005` 无签名时返回空数组而非 `GATT_FAILURE`，并修复 `offset` 分片切片）。
- 实机核查确认 OPPO Watch X3（`OWW261`）原生支持 `Sensor.TYPE_LOW_LATENCY_OFFBODY_DETECT`（`LLOB`, type 34, `perm: n/a`, wake-up + on-change）。
- 阶段 3 隔离 MVP 源码与脚本：`CredentialProvider/WatchKeyZeroProvider/`（零凭据空 C++ Provider 源码 + `SYSTEM`-only 严格 ACL 命名管道协议定义）、注册/卸载/紧急恢复脚本及 VM 前置检查清单。
- **阶段 1（零凭据空 Provider）Win11 VM 验收通过**：在隔离虚拟机 `win11hao`（Windows 11 build 26300.9974）内使用 VS 2022 Build Tools（x64）以 `/W4 /WX /guard:cf` 零警告编译出 `WatchKeyZeroProvider.dll`，完成注册、锁屏/解锁、重启登录（普通测试账户 + 恢复管理员账户）、应用程序日志检查（`LogonUI.exe` 零崩溃）及干净卸载。
- **阶段 2（`SYSTEM`-only 命名管道 Mock 授权 + V2 Provider 手动提交）Win11 VM 验收通过**：在 `win11hao` 内完成 `WatchKeyMockAuthService.exe`（LocalSystem 服务，严格校验 `SYSTEM` + `LogonUI.exe`）+ `WatchKeyGrantTool.exe` + `WatchKeyStage2Provider.dll`（`ICredentialProvider` + `ICredentialProviderSetUserArray` + `ICredentialProviderCredential2`）全链路验收：无授权完全静默、30/60s 手动授权后在「登录选项」出现 WatchKey 磁贴、手动点击通过 `KerbInteractiveLogon` / `KerbWorkstationUnlockLogon` 成功解锁回到桌面、二次锁屏磁贴消失（单次消费防重放 + `SecureZeroMemory` 清零）。
- **阶段 3（手表图标 + 后台异步唤醒 + 每锁屏周期单次自动提交）Win11 VM 验收通过**：在 `win11hao` 内对管理员账户（`hoa`）与普通测试账户（`oha`）均实测通过：① 64×64 手表磁贴图标；② 锁屏状态下通过 `GrantWatcher -> ICredentialProviderEvents::CredentialsChanged` 在 **46 ms** 内自动唤醒并一次性免手解锁回到桌面；③ 二次锁屏 `GetCredentialCount -> 0`（单次消费防重放与防死循环验证通过）。
- **手表端在腕门禁 + 省电扫描改造已覆盖安装并实测占空比降耗 90%**：`WatchKeyService.kt` 与 `WatchKeyReverseAuthenticator.kt` 已接入 OPPO Watch X3 原生 `Sensor.TYPE_LOW_LATENCY_OFFBODY_DETECT`（`LLOB`, type 34）+ `KeyguardManager.isDeviceLocked` 离腕/锁屏拒签停扫；真机 `logcat` 实测反向扫描参数已从旧版 `scan_interval=6553, scan_window=6553`（100% 占空比）成功降至突发期 `6553/1638`（25%）与常驻低功耗期 `8192/819`（**10% 占空比，扫描射频功耗降低约 90%**）；覆盖安装后密钥指纹保持 `A4E1-F0AD-93FE-810A-E25F-2D8D-828F-EE45` 不变。
- 下一阶段安全架构设计文档：`NEXT_STAGE_SECURITY_DESIGN.md`（Session 0 服务与 MSIX Bridge 隔离、手表参与解包 `DEK` 的信封加密保险库、在腕门禁 + 省电扫描 + 抗中继策略）。

尚未完成：

- 排查手表端新版低功耗扫描连上 Windows Bridge 后 257ms 断开（`Windows 反向认证未完成`）的具体状态码（需在佩戴在腕且解锁状态下复测一次 `logcat`）。
- 阶段 4：Session 0 `LocalSystem` 服务与 MSIX Bridge 令牌隔离改造，以及信封加密密码保险库（手表参与解包 `DEK`）并接入真实 WatchKey 认证链路。
- 手表端在腕门禁（`LLOB` + Keyguard）与低功耗事件触发扫描落地。
- 信封加密密码保险库（手表参与解包 `DEK`）实现。
- Windows 全自动解锁与实时中继攻击防护验证。

当前 Agent 运行状态（2026-12-08 实测）：

```text
TaskName: WatchKey Agent
State: Running
Agent state: AUTHENTICATED (RSSI: -19 dBm)
Watch ADB: 84c93188 (OWW261 / OPPO Watch X3, Android 11)
```

## 2. 项目目标

最终体验目标：

1. 用户靠近电脑。
2. Windows 检测到已注册手表。
3. 手表通过新鲜 nonce 的 ECDSA Challenge-Response。
4. 只有身份认证、距离和 Windows 锁屏状态都满足时，才满足解锁条件。
5. 用户离开后自动锁定。
6. 最终通过 Windows 支持的 Credential Provider 等正规机制解锁。

安全约束：

- BLE MAC 和 RSSI 不能作为身份凭证。
- RSSI 只能辅助距离判断。
- 手表私钥不得导出。
- 不修改 Keystore 密钥别名。
- 不重新注册现有公钥。
- 不模拟键盘输入 Windows 密码。
- 不绕过 Windows 登录策略。
- 不把 Challenge-Response 描述成能完全防御实时中继。

## 3. 工作目录

Android 项目：

```text
C:\Users\hao\AndroidStudioProjects\WatchKey
```

Windows/Python 项目：

```text
D:\pycharm\WatchKey-Windows
```

关键文档：

- `WATCH_UNLOCK_PROJECT_RESEARCH.md`
  - 同类 Windows 手表/手机解锁项目调研。
- `WINDOWS_UNLOCK_FEASIBILITY.md`
  - 微软官方解锁机制可行性结论。
- `WINDOWS_CP_MVP_PLAN.md`
  - Credential Provider 隔离 MVP 计划。
- `NEXT_STAGE_SECURITY_DESIGN.md`
  - 路线 B 隔离架构、手表参与解包 `DEK` 密码保险库、在腕门禁与省电/抗中继设计。
- `CredentialProvider/VM_PRECHECK_CHECKLIST.md`
  - VMware Windows 11/10 隔离测试机人工前置检查清单。
- `BleBridge/README.md`
  - Bridge 构建、安装和运行说明。

## 4. 当前架构

```text
Android WatchKey
  ├─ Android Keystore ECDSA P-256 私钥
  ├─ 公钥/指纹
  ├─ Windows 反向认证 BLE Central
  └─ 原有手表 GATT Server/广播（保留兼容）
             │
             │ BLE 反向 GATT
             ▼
Windows WatchKey.BleBridge MSIX（C#）
  ├─ 发布 0011 GATT 服务
  ├─ 0014 Challenge READ
  ├─ 0015 Signature WRITE
  └─ 127.0.0.1:47831
             │
             ▼
Python Agent / Auth Client
  ├─ 生成 16 字节 nonce
  ├─ 调用 Bridge
  ├─ 接收 DER ECDSA 签名
  ├─ 使用注册公钥验签
  └─ 维护 FAR / NEAR_UNAUTHENTICATED / AUTHENTICATED
             │
             ▼
Windows 自动锁屏
  └─ LockWorkStation
```

当前没有 Credential Provider，也没有自动解锁路径。

## 5. BLE 与认证协议

### 5.1 原有手表 GATT Server

原有可连接广播、握手和公钥特征继续保留：

| 功能 | UUID | 属性 |
|---|---|---|
| WatchKey 服务 | `7d2a0001-8f3b-4c91-a2d0-123456789abc` | Primary |
| 握手 | `7d2a0002-8f3b-4c91-a2d0-123456789abc` | READ / WRITE |
| 公钥 | `7d2a0003-8f3b-4c91-a2d0-123456789abc` | READ |
| 正向挑战 | `7d2a0004-8f3b-4c91-a2d0-123456789abc` | WRITE |
| 正向签名 | `7d2a0005-8f3b-4c91-a2d0-123456789abc` | READ |

正向 GATT 保留用于兼容和诊断，但 Windows 当前通过反向链路完成认证。

### 5.2 当前反向认证协议

Windows `WatchKey.BleBridge` 发布：

| 功能 | UUID | 属性 |
|---|---|---|
| Windows 反向服务 | `7d2a0011-8f3b-4c91-a2d0-123456789abc` | Primary |
| Challenge | `7d2a0014-8f3b-4c91-a2d0-123456789abc` | READ |
| Signature | `7d2a0015-8f3b-4c91-a2d0-123456789abc` | WRITE |

流程：

1. Python 生成 16 字节随机 nonce。
2. Python 向 `127.0.0.1:47831` 发送：

   ```text
   AUTH <32位十六进制 nonce>
   ```

3. C# Bridge 创建一次性 Windows GATT 服务并广播 nonce。
4. 手表扫描 0011 服务、连接并读取 0014 Challenge。
5. 手表构造：

   ```text
   "WatchKey authentication v1" + 0x00 + nonce
   ```

6. 手表使用 Android Keystore 私钥执行 `SHA256withECDSA`。
7. 手表向 0015 Signature 写入 DER 签名。
8. Bridge 返回：

   ```text
   SIGNATURE <Base64 DER ECDSA signature>
   ```

9. Python 使用 `watchkey_public_key.der` 验证签名。

已实测签名长度包括：

```text
70、71、72 字节
```

不要假设 ECDSA DER 签名固定长度。

### 5.3 身份数据

注册公钥：

```text
watchkey_public_key.der
91 bytes
```

身份指纹：

```text
A4E1-F0AD-93FE-810A-E25F-2D8D-828F-EE45
```

绝对不要：

- 重新生成手表密钥。
- 修改 `watchkey_device_identity_v1`。
- 删除或覆盖 `watchkey_public_key.der`。
- 清空手表应用数据。
- 卸载重装手表应用以“尝试修复”。

### 5.4 正向 vs 反向 BLE 架构核查结论与选型决策（2026-12-08 实测定案）

#### 1. 历史核查结论
- 2026-11-22 11:36–19:49 期间，正向 GATT（`watchkey_gatt_test.py` 与 `watchkey_enroll.py`）曾在本机成功完成 `0002` 握手与 `0003` 91 字节公钥读取。
- 随后手表端新增 `0004`/`0005` 特征，存在两处代码隐患：
  1. `WatchKeyService.kt` 在无签名时对 `0005` 预读返回 `BluetoothGatt.GATT_FAILURE`；
  2. `onCharacteristicReadRequest` 未按 `offset` 对 `response` 切片（已在 2026-12-08 一并修复）。
- Windows 仓库无历史 commit 与正向认证失败日志（历史报错存在原始日志缺口）。

#### 2. 原生 WinRT（无 MSIX）实机对照验证结果
使用独立编译的 `Experiments/WinRtForwardProbe/WinRtForwardProbe.exe`（非 MSIX、原生 WinRT `BluetoothLEAdvertisementWatcher` + `BluetoothLEDevice` + `ECDsaCng`）与基线 `watchkey_gatt_test.py` 在真机（OPPO Watch X3 `OWW261` + Windows 11 build 26100）实测：

| 实验组 | 发现模式 | 结果 | 耗时与现象 |
|---|---|---|---|
| `WinRtForwardProbe.exe`（修复前） | `Uncached` | FAIL | `MaxPduSize=527`，但 `GetGattServicesForUuidAsync` 43.5s / 60.9s 后返回 `Status=Unreachable` |
| `WinRtForwardProbe.exe`（修复前） | `Cached` | FAIL | 61.9s 后返回 `Status=Unreachable` |
| `WinRtForwardProbe.exe`（修复 `0005` 空读与 `offset` 后） | `Uncached` | FAIL | 32.4s 后仍返回 `Status=Unreachable` |
| `watchkey_gatt_test.py`（`bleak 3.1.0` 基线） | 默认 | FAIL | 31.5s `device unreachable when getting services`，60s `TimeoutError` |
| 反向 GATT（同机同时段 `WatchKeyReverseAuthenticator` + `BleBridge`） | 反向 `0011` | **PASS** | **1.85 秒**完成扫描→连接→读 nonce→ECDSA 签名→写回 71B 签名→验签通过 |

手表 `adb logcat` 抓包根因：
- Windows 11 发起 GATT 服务发现时，OPPO Watch X3 的双芯蓝牙栈 `oppo_erpc_gatt_server` 在完成 `handle=166` 响应后约 0.9 秒即触发 `bluesleep_tx_timer_expire: BT WAKE: set to sleep` / `hsuart_power: last_on = 1 on = 0`，导致 Windows 侧等待后续 ATT 响应直至 30 秒 Bluetooth ATT 超时并断开（`GattCommunicationStatus.Unreachable`）。
- 这属于 **OPPO Watch X3 双芯 eRPC BLE 固件 / `bluesleep` 与 Windows 11 全量 GATT 服务发现之间的底层硬件/系统级不兼容**，并非 Python `bleak` 封装或单一应用层代码缺陷。

#### 3. 最终选型决策：**路线 B（保留反向 GATT + 安全隔离与省电改造）**
- 保留 Windows MSIX `WatchKey.BleBridge` 作为纯传输代理（因 `GattServiceProvider.StartAdvertising()` 强制需要 MSIX 包身份），但剥离其所有敏感状态与授权权限。
- 后续由 Session 0 `LocalSystem` 服务承载核心状态机、公钥验签、信封加密保险库与 `SYSTEM`-only 命名管道（服务 Credential Provider），通过受令牌保护的本地 IPC 调用 MSIX Bridge。
- 手表端将 `WatchKeyReverseAuthenticator` 的 100% 占空比死循环扫描（`SCAN_MODE_LOW_LATENCY`，实机日志 `scan_interval=6553, scan_window=6553`）改造为基于在腕传感器 `LLOB`（type 34）+ Keyguard 门禁 + `SCAN_MODE_LOW_POWER` / 事件触发窗口的省电模式（详见 `NEXT_STAGE_SECURITY_DESIGN.md`）。

## 6. Android 端

### 主要文件

```text
app/src/main/java/com/watchkey/app/
├─ MainActivity.kt
├─ WatchKeyService.kt
├─ WatchKeyKeyManager.kt
└─ WatchKeyReverseAuthenticator.kt
```

### WatchKeyReverseAuthenticator.kt

职责：

- 扫描 Windows 的 0011 GATT 服务。
- 连接 Windows BLE Peripheral。
- 请求 MTU 247。
- 读取 16 字节 Challenge。
- 调用 `WatchKeyKeyManager.sign()`。
- 将 DER 签名写入 0015 Signature。
- 成功后关闭 GATT 和外设连接。

关键参数：

- 扫描超时：30 秒。
- 签名超时：15 秒。
- 首选 MTU：247。

### WatchKeyService.kt

职责：

- 原有手表广播、握手、公钥和正向 GATT 服务。
- 启动反向认证扫描循环。
- 认证成功后延迟 3 秒再次扫描，等待下一次 Windows 请求。
- 停止服务时清理 GATT、扫描和认证状态。

### Android 权限

当前手表是 Android 11/API 30，BLE 扫描需要：

```text
android.permission.ACCESS_FINE_LOCATION
```

Android 12+ 还声明：

```text
android.permission.BLUETOOTH_SCAN
android.permission.BLUETOOTH_CONNECT
android.permission.BLUETOOTH_ADVERTISE
```

## 7. Windows BLE Bridge

目录：

```text
D:\pycharm\WatchKey-Windows\BleBridge
```

文件：

```text
Program.cs
AppxManifest.xml
Build.ps1
Install.ps1
Launch.ps1
BootstrapTools.ps1
README.md
```

### MSIX 包身份

```text
Name: WatchKey.BleBridge
PackageFamilyName: WatchKey.BleBridge_kcph8kj4vtyp2
Version: 1.0.0.0
SignatureKind: Developer
```

Bridge 必须有 MSIX 包身份和 Bluetooth capability，普通 `exe` 或普通 Python
进程调用 `GattServiceProvider.StartAdvertising()` 会返回
`E_ACCESSDENIED`。

### 本地接口

```text
127.0.0.1:47831
```

协议：

```text
Request:  AUTH <nonce hex>
Response: SIGNATURE <base64>
Response: ERROR <message>
```

当前接口只绑定 loopback，但没有独立访问令牌。生产化前应增加本地访问令牌。

### 构建

```powershell
cd D:\pycharm\WatchKey-Windows
.\BleBridge\Build.ps1
```

首次构建会根据需要下载 Microsoft Windows SDK BuildTools 和
Windows SDK Contracts 到项目 `.cache`。

### 安装/更新

在管理员 PowerShell 中运行：

```powershell
.\BleBridge\Install.ps1
```

脚本会：

- 编译 Bridge。
- 打包 MSIX。
- 使用 `CN=WatchKeyDev` 开发证书签名。
- 信任开发证书。
- 安装 MSIX。

### 启动

```powershell
.\BleBridge\Launch.ps1
```

通常无需手工启动；`watchkey_bridge.py` 会在认证时自动启动 Bridge。

## 8. Python 认证 Agent

### `watchkey_bridge.py`

公共桥接客户端：

- 加载注册公钥。
- 计算指纹。
- 自动启动 MSIX Bridge。
- 发送 nonce。
- 接收签名。

### `watchkey_auth_test.py`

一次性认证测试：

```powershell
cd D:\pycharm\WatchKey-Windows
chcp 65001
$env:PYTHONUTF8 = "1"
.\.venv\Scripts\python.exe .\watchkey_auth_test.py --iterations 3
```

每轮执行：

- 新 nonce。
- Challenge-Response。
- 公钥验签。
- 修改 nonce 后必须失败。
- 修改签名后必须失败。

### `watchkey_agent.py`

常驻身份和接近状态机。

状态：

```text
FAR
NEAR_UNAUTHENTICATED
AUTHENTICATED
```

默认参数：

| 参数 | 默认值 |
|---|---:|
| 近距离阈值 | -65 dBm |
| 远距离阈值 | -75 dBm |
| 近距连续样本 | 3 |
| 远距连续样本 | 5 |
| 认证失败重试 | 10 秒 |
| 周期重认证 | 60 秒 |
| 广播丢失判定离开 | 15 秒 |
| 自动锁屏宽限期 | 15 秒 |
| 自动锁屏 | 开启 |

自动锁屏条件：

- 当前 Agent 进程曾成功进入 `AUTHENTICATED`。
- 之后进入 `FAR`。
- FAR 持续超过锁屏宽限期。
- Agent 开始运行时原本就是 FAR，不会立即锁屏。
- Agent 正常停止不会触发锁屏。

运行 30 秒测试：

```powershell
.\.venv\Scripts\python.exe .\watchkey_agent.py --duration 30
```

锁屏 dry-run：

```powershell
.\.venv\Scripts\python.exe .\watchkey_agent.py `
    --duration 45 `
    --far-timeout-seconds 5 `
    --lock-grace-seconds 3 `
    --lock-dry-run
```

禁用自动锁屏：

```powershell
.\.venv\Scripts\python.exe .\watchkey_agent.py --disable-auto-lock
```

### 状态与日志

```text
%LOCALAPPDATA%\WatchKey\agent-status.json
%LOCALAPPDATA%\WatchKey\agent.log
```

## 9. 计划任务

任务名：

```text
WatchKey Agent
```

安装/启动：

```powershell
cd D:\pycharm\WatchKey-Windows
.\Install-Agent.ps1
```

卸载：

```powershell
.\Uninstall-Agent.ps1
```

查看：

```powershell
Get-ScheduledTask -TaskName "WatchKey Agent"
Get-ScheduledTaskInfo -TaskName "WatchKey Agent"
```

任务用 `pythonw.exe` 在后台运行，不显示控制台窗口。

## 10. Android 构建与安装

编译：

```powershell
cd C:\Users\hao\AndroidStudioProjects\WatchKey
.\gradlew.bat :app:compileDebugKotlin --console=plain
```

构建：

```powershell
.\gradlew.bat :app:assembleDebug --console=plain
```

安装：

```powershell
adb devices -l
adb -s <serial> install -r .\app\build\outputs\apk\debug\app-debug.apk
```

Android 11 授予扫描权限：

```powershell
adb -s <serial> shell pm grant com.watchkey.app android.permission.ACCESS_FINE_LOCATION
```

不要用 `adb uninstall`，不要清空应用数据。

## 11. 当前构建产物

APK（2026-12-09 修复 `LLOB` wake-up 传感器获取 `getDefaultSensor(34, true)`，含在腕门禁、Keyguard 校验与 `SCAN_MODE_LOW_POWER` 省电扫描，未触碰身份密钥）：

```text
C:\Users\hao\AndroidStudioProjects\WatchKey\app\build\outputs\apk\debug\app-debug.apk
SHA256: 112FA0876035FA25E113B3712C6EEE49E9DF521FDC8A551BE8857A7D93154714
```

MSIX：

```text
D:\pycharm\WatchKey-Windows\BleBridge\.build\WatchKey.BleBridge.msix
SHA256: 853C68744A865DB40009FD886F5BE84CF453334CCF91B1A3A16CBE0E74CA77FF
Authenticode: Valid
```

Bridge EXE：

```text
D:\pycharm\WatchKey-Windows\BleBridge\WatchKey.BleBridge.exe
SHA256: 036D3F2CAD3DB2E83F89C976A573D17678503141B2EC0E75ED1FAD6F54753A7A
```

Agent：

```text
D:\pycharm\WatchKey-Windows\watchkey_agent.py
SHA256: CEC6BEB116F1AA4CAB7C19A662C4F1F4BE8E24351C57B25ED30F1AC21617C0D3
```

原生 WinRT 正向 GATT 探针（非 MSIX，实验验证产物）：

```text
D:\pycharm\WatchKey-Windows\Experiments\WinRtForwardProbe\WinRtForwardProbe.exe
SHA256: 6B1121A2FCBCCDC2E29EB0AFF43AA53A05E0295F7281E971BB5B50C88EF04942
```

零凭据 C++ Credential Provider（已在 `win11hao` Windows 11 build 26300.9974 内使用 VS 2022 Build Tools x64 编译并完成阶段 1 验收）：

```text
源码：D:\pycharm\WatchKey-Windows\CredentialProvider\WatchKeyZeroProvider\WatchKeyZeroProvider.cpp
SHA256: 75A788F9B916AF404B5703ED1A6A11D93ADC7487D445D5975CF6123C0432ECF7

VM 编译产物：C:\WatchKeyTest\CredentialProvider\WatchKeyZeroProvider\build-x64\WatchKeyZeroProvider.dll
SHA256: 74ACD7CE8FC49763CA42343FDE784E33C30470A00B565D9D7EFD0F9E84B840EA
```

阶段 2/3 Credential Provider V2 + Mock `LocalSystem` 授权服务（含 64×64 手表图标、后台 `CredentialsChanged` 异步唤醒与每锁屏周期单次自动提交，已部署至 `win11hao`）：

```text
WatchKeyMockAuthService.exe SHA256: 343FDAE413121E746B35D2ACEDA9EAC1666948677F47BB101479C0721DD50697
WatchKeyGrantTool.exe       SHA256: 25140D1E5138CE78EE3ABBF79B2DEB812919DF10CEBF328CCBF42B843ACFE43F
WatchKeyStage2Provider.dll  SHA256: 20E84A88468875EF0787663BD6C5FCC1A40BF585B942C6004D29141E96F942DA
```

源代码改动后必须重新计算哈希。

## 12. 已验证项目

已完成真机验证：

- 首次注册公钥指纹一致。
- Windows 能扫描并连接反向 BLE 服务。
- 手表能读取 Windows nonce。
- 手表使用 Android Keystore 签名。
- Windows Python 使用注册公钥验签成功。
- 连续三轮认证成功。
- 签名修改后失败。
- nonce 修改后失败。
- 70/71/72 字节 DER 签名均可处理。
- RSSI 状态 `FAR -> NEAR_UNAUTHENTICATED -> AUTHENTICATED`。
- 周期重认证。
- 手表广播消失进入 FAR。
- 返回后重新认证。
- `LockWorkStation` 真实自动锁屏。
- Agent 锁屏后仍保持运行。
- MSIX 能从关闭状态自动启动。
- 原生 WinRT（非 MSIX）正向 GATT 探针真机对照测试，证实 OPPO Watch X3 双芯 `oppo_erpc_gatt_server` / `bluesleep` 导致正向 GATT 服务发现 30–60 秒 ATT 超时，反向 GATT 1.85 秒稳定完成。
- OPPO Watch X3（`OWW261`）实机硬件核查确认原生支持 `Sensor.TYPE_LOW_LATENCY_OFFBODY_DETECT`（`LLOB`, type 34, `perm: n/a`）。
- 覆盖安装（`adb install -r`）更新版 APK 后设备身份指纹保持 `A4E1-F0AD-93FE-810A-E25F-2D8D-828F-EE45` 不变。
- Windows 11 隔离 VM（`win11hao`, build 26300.9974）内编译、注册、锁屏/解锁、重启登录回归与卸载 `WatchKeyZeroProvider.dll`（`LogonUI.exe` 零崩溃；普通测试账户密码输错时系统提示显示 `null` 为本地账户无密码提示语现象，仍可正常解锁）。

尚未验证：

- Credential Provider 阶段 2（`SYSTEM`-only 命名管道 Mock 授权 + 手动点击测试凭据磁贴）。
- Session 0 `LocalSystem` 服务与 MSIX Bridge 令牌隔离链路。
- 手表端 `LLOB` 在腕门禁、低功耗事件触发扫描与信封加密 `DEK` 解包。
- 多台手表。
- 多个 Windows 用户。
- RDP。
- 睡眠、休眠、快速用户切换后的全部组合。
- 其他蓝牙适配器。
- Windows 11 正式 Credential Provider 解锁。
- 实时中继攻击。

## 13. 当前安全边界

已经有的保护：

- Android Keystore 私钥不可导出。
- Windows 随机 nonce。
- 每次认证重新生成 nonce。
- DER ECDSA 验签。
- 注册公钥严格绑定。
- RSSI 信号平滑和阈值。
- 认证成功前不触发锁屏后状态。
- 认证失败后重试。

仍存在的风险：

- RSSI 不是可靠距离。
- Challenge-Response 不能单独防御实时中继。
- 当前 Bridge loopback 接口没有访问令牌。
- 当前用户下的恶意程序仍可能触发或干扰认证。
- Agent 不能判断手表是否真的戴在手腕上。
- 当前没有自动解锁，因此没有保存 Windows 密码风险。

不要把“身份验证成功”描述成“电脑已安全解锁”。

## 14. 现有研究结论

微软 Windows Hello Companion Device Framework：

- Windows 10 2004 起已弃用。
- 不再向普通开发者账户授予 required capability。
- 不能作为新项目依赖。

Credential Provider：

- 只能收集和序列化凭据。
- 密码解锁需 `KERB_INTERACTIVE_UNLOCK_LOGON`。
- 证书/智能卡解锁需企业证书与账户映射。
- 当前电脑为 `WORKGROUP` 本地账户，没有 AD 或 Entra ID。

同类项目：

- `whyy1/watch-unlock-windows`
  - CurrentUser DPAPI 保存真实密码。
  - IRK/RPA、RSSI、LogonUI 命名管道。
  - `KERB_INTERACTIVE_UNLOCK_LOGON`。
  - AGPL-3.0。
- `anishdevtech/windows-unlock`
  - 手机受 Keystore/生物识别保护的密钥解包 Windows 密码。
  - 更复杂，部分真机登录链路未完成。
- `shivaarajput/phonekey`
  - ECDSA challenge-response、RSSI、RTT、分离密钥保险库。
- `Kinetix-x/BltWinUnlock`
  - 任意在线已配对蓝牙设备，machine DPAPI，按回车解锁。
- `W1lsp0/BluetoothWinUnlock`
  - LocalSystem 服务、machine DPAPI、Credential Provider。
- `jorjanion/WristKey`
  - IRK/RPA、Apple Continuity、自动锁屏和 CP 解锁。

不要直接复制 AGPL 项目代码到非 AGPL 项目。

## 15. Credential Provider MVP 下一步

必须先读：

- `WINDOWS_UNLOCK_FEASIBILITY.md`
- `WINDOWS_CP_MVP_PLAN.md`
- `WATCH_UNLOCK_PROJECT_RESEARCH.md`

建议阶段：

1. Windows VM 新快照。
2. 创建专用普通测试账户和独立管理员恢复账户。
3. 构建“零凭据”的空 Provider。
4. 验证 Provider 注册、加载、卸载和系统 PIN/密码回退。
5. 加入命名管道和手动短时授权。
6. 只有有效授权时枚举测试凭据。
7. 测试手动提交。
8. 最后测试一次性自动提交。
9. 完成安全测试后才接入 WatchKey。

绝不能：

- 过滤系统 PIN/密码 Provider。
- 包装系统 Provider。
- 修改当前主机的登录组件作为第一次实验。
- 在无快照、无恢复账户时安装 Provider。

### 现有 VMware

```text
VMware Workstation 26.0.1
D:\xvniji VMware
VM: D:\xvniji VMware\WIN xnj\Windows 10 x64\Windows 10 x64.vmx
Guest: Windows 10 Pro build 19045
4 vCPU / 6.5 GiB / EFI / NAT
```

该 VM 可以做 Credential Provider 安全原型，但最终仍需 Windows 11
build 26100 或接近版本验收。

`vmrun.exe list` 当前报无法启动，优先通过 VMware Workstation GUI 操作。
VMware 内置蓝牙通常不能稳定直通；Provider 阶段先用 mock IPC 授权，
真实 BLE 仍在宿主机或另一台物理 Windows 上测试。

## 16. 运行与排障

查看 Agent 状态：

```powershell
Get-Content "$env:LOCALAPPDATA\WatchKey\agent-status.json" -Raw
```

查看 Agent 日志：

```powershell
Get-Content "$env:LOCALAPPDATA\WatchKey\agent.log" -Tail 50
```

查看 Bridge 日志：

```powershell
Get-Content "$env:LOCALAPPDATA\Packages\WatchKey.BleBridge_kcph8kj4vtyp2\LocalCache\Local\WatchKey\BleBridge.log" -Tail 50
```

查看手表日志：

```powershell
adb -s <serial> logcat -d | Select-String "WatchKeyReverseAuth|WatchKeyGatt"
```

常见问题：

- Agent 一直是 FAR：手表 App 没启动、广播停止、蓝牙关闭或 RSSI 未达阈值。
- Bridge 无响应：MSIX 未安装、启动失败或端口 47831 被占用。
- 自动锁屏没触发：当前进程未成功认证过，或仍处于锁屏宽限期。
- 自动锁屏立即触发：确认是否曾进入 AUTHENTICATED；启动时原本 FAR 不应锁屏。
- 状态文件短暂不可写：已处理为下一轮重试，不应导致 Agent 退出。

## 17. 恢复与卸载

停止自动锁屏 Agent：

```powershell
Stop-ScheduledTask -TaskName "WatchKey Agent"
```

重新启动：

```powershell
Start-ScheduledTask -TaskName "WatchKey Agent"
```

完全移除 Agent：

```powershell
cd D:\pycharm\WatchKey-Windows
.\Uninstall-Agent.ps1
```

移除 MSIX Bridge：

```powershell
Get-AppxPackage -Name "WatchKey.BleBridge" | Remove-AppxPackage
```

重新安装 Bridge：

```powershell
.\BleBridge\Install.ps1
```

当前宿主机未注册任何 Credential Provider，不存在登录界面锁死风险。

### Credential Provider 注册、卸载与紧急回滚（仅限隔离 VM 内执行）

- Provider CLSID：`{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}`
- 源码与脚本目录：`D:\pycharm\WatchKey-Windows\CredentialProvider\`
- **在 VM 内编译（x64 Developer PowerShell for VS）**：

```powershell
.\CredentialProvider\WatchKeyZeroProvider\Build-Provider.ps1
```

- **在 VM 内注册（管理员 PowerShell，内建宿主机 `DESKTOP-I2MTS6J` 硬拦截与 `-ConfirmVmEnvironment` 二次确认）**：

```powershell
.\CredentialProvider\Scripts\Register-WatchKeyProvider.ps1 `
    -DllPath ".\CredentialProvider\WatchKeyZeroProvider\build-x64\WatchKeyZeroProvider.dll" `
    -ConfirmVmEnvironment
```

- **在 VM 内正常卸载（管理员 PowerShell）**：

```powershell
.\CredentialProvider\Scripts\Unregister-WatchKeyProvider.ps1
```

- **零依赖紧急恢复（正常模式 / 安全模式管理员 PowerShell）**：

```powershell
.\CredentialProvider\Scripts\Emergency-Remove-WatchKeyProvider.ps1
```

- **安全模式 / WinRE 离线注册表手工回滚命令**：
  - 在线安全模式 `cmd.exe`：

    ```cmd
    reg delete "HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}" /f
    reg delete "HKLM\SOFTWARE\Classes\CLSID\{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}" /f
    ```

  - WinRE 离线加载系统盘 `SOFTWARE` 配置单元到 `HKLM\OFFLINE_SOFTWARE` 后：

    ```cmd
    reg delete "HKLM\OFFLINE_SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}" /f
    reg delete "HKLM\OFFLINE_SOFTWARE\Classes\CLSID\{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}" /f
    ```

  - 若以上仍异常，使用独立恢复管理员账户（`wkadmin`）或直接回滚 VMware 基线快照。

## 18. 工作区状态

截至交接：

- Android 仓库存在未提交修改。
- Windows 仓库存在大量未提交/未跟踪文件。
- 这些改动可能来自多个 Agent，禁止直接 reset、checkout 或覆盖。
- 修改前先运行 `git status --short` 和 `git diff`。
- 只修改与任务直接相关的文件。

## 19. 接手后的第一步

当前阻塞点：
- 宿主机未安装 Visual Studio / MSVC Build Tools，且禁止在宿主机注册 Credential Provider；需要先由用户在 VMware GUI 中准备干净的 Windows 11 x64（或现有 Windows 10 x64）隔离 VM、基线快照、双测试账户及 MSVC C++ x64 编译环境（详见 `CredentialProvider/VM_PRECHECK_CHECKLIST.md`）。

下一步行动：

1. 按 `CredentialProvider/VM_PRECHECK_CHECKLIST.md` 在 VMware GUI 完成 Windows 11 隔离 VM 创建、双测试账户（`wktest` + `wkadmin`）、MSVC Build Tools 安装与基线快照。
2. 将 `CredentialProvider/` 拷贝进 VM，编译 `WatchKeyZeroProvider.dll`，完成阶段 1（零凭据空 Provider）的注册、锁屏/重启回归与卸载/紧急恢复验证。
3. 按 `NEXT_STAGE_SECURITY_DESIGN.md` 推进路线 B 的两项并行开发：
   - 手表端接入 `LLOB`（type 34）在腕门禁 + Keyguard 校验 + 低功耗事件触发扫描（替代 100% 占空比死循环）；
   - Windows 端实现 Session 0 `LocalSystem` 服务与 MSIX Bridge 令牌隔离、以及 `\\.\pipe\WatchKeyCpAuth` Mock 授权管道（阶段 2）。

## 20. 文档维护要求

每次完成阶段后更新：

- 本文“当前阶段”。
- 已构建产物哈希。
- 已验证和未验证列表。
- 当前阻塞和下一步。
- 任何 Credential Provider 注册、卸载或恢复流程变化。

不要在日志、交接文档或 Git 中写入：

- Windows 密码或 PIN。
- Android 私钥。
- 完整 IRK。
- 凭据保险库密钥。
- 可用于重放的有效 nonce/签名组合。
