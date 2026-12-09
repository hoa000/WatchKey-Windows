# WatchKey 项目进度总览

更新日期：2026-12-09  
硬件基线：国行 OPPO Watch X3（`OWW261`, Android 11 / API 30） + Windows 11 x64（宿主机 build 26100 / 隔离测试 VM `win11hao` build 26300）

---

## 一、核心架构定案

| 维度 | 最终方案 | 实证依据 |
|---|---|---|
| **通信架构** | **BLE 100ms 不可连接广播（专职 RSSI 测距）+ 经典蓝牙 RFCOMM 按需直连（鉴权与 DEK 解包）** | 正向 BLE GATT 在 OPPO Watch X3 双芯 `oppo_erpc_gatt_server` 下稳定 30–60 秒超时；反向 BLE GATT 存在单天线扫描与广播争抢且强依赖 MSIX；切为经典蓝牙 RFCOMM（`7d2a0021-...`）后，**零 Wi-Fi、零 MSIX、零 BLE 扫描争抢**，普通鉴权纯 RTT **229–295 ms**，RSA-OAEP 解包纯 RTT **472–515 ms**，常驻预建连下 PC 侧额外开销仅 **8 ms**。 |
| **解锁凭据机制** | **信封加密密码保险库（手表参与解包 `DEK`）+ Windows Credential Provider V2** | 微软 Companion Device Framework 已自 Win10 2004 弃用，WORKGROUP 本地账户无企业 PKI；通过 `AES-256-GCM(DEK)` 密文存盘 + 手表 Keystore RSA-2048 OAEP 解包 `DEK` + 一次性 ECDH/HKDF 重封装，避免退化为纯本机 DPAPI 开关。 |
| **系统安全边界** | **离线纯蓝牙 + 严禁过滤/包装系统 PIN/密码 Provider** | 系统默认 PIN/密码始终作为恢复入口保留；授权与明文凭据仅在内存中瞬时存在并调用 `SecureZeroMemory` 清零。 |

---

## 二、已完成并真机验收的里程碑

### 1. 手表端（Android 11 / `OWW261`）
- **双密钥隔离**：
  - 设备身份密钥 `watchkey_device_identity_v1`（ECDSA P-256，Android Keystore）全程保持完好未变（指纹 `A4E1-F0AD-93FE-810A-E25F-2D8D-828F-EE45`）；
  - 独立保险库包装密钥 `watchkey_vault_wrap_v1`（RSA-2048 OAEP-SHA256，[WatchKeyVaultKeyManager.kt](file:///C:/Users/hao/AndroidStudioProjects/WatchKey/app/src/main/java/com/watchkey/app/WatchKeyVaultKeyManager.kt)），私钥永不离开 Keystore。
- **极简双通道服务端**：
  - [WatchKeyService.kt](file:///C:/Users/hao/AndroidStudioProjects/WatchKey/app/src/main/java/com/watchkey/app/WatchKeyService.kt) 已彻底清除废弃的正向 GATT Server 与反向 BLE 扫描（从 ~1450 行瘦身至 ~365 行），BLE 射频 100% 专职 100ms 不可连接广播（`7d2a0001-...`）；
  - [WatchKeyRfcommServer.kt](file:///C:/Users/hao/AndroidStudioProjects/WatchKey/app/src/main/java/com/watchkey/app/WatchKeyRfcommServer.kt) 提供按需经典蓝牙 RFCOMM 服务端（`op=0x00 AUTH` / `op=0x01 UNWRAP` / `op=0x02 VAULTPUB`）。
- **在腕与锁屏门禁 + 官方控件体验**：
  - 接入 OPPO Watch X3 原生低延迟离腕传感器 `Sensor.TYPE_LOW_LATENCY_OFFBODY_DETECT`（wake-up `LLOB`, type 34）与 `KeyguardManager.isDeviceLocked`，离腕/锁屏时直接拒签，亮屏自动刷新 `LLOB`；
  - 接入 OPPO 官方表盘顶部 Indicator（`show_heytap_indicator = true`）；
  - 首页精简为「运行状态 + 开始/停止广播按钮 + 解锁确认弹窗开关（OPPO 官方 `HeySwitch` + `HeyDialog` 圆屏 `✕`/`✓`）」，移除极速响应模式开关与指纹展示。

### 2. Windows 端：纯 RFCOMM 客户端、保险库与宿主机守护
- **常驻 RFCOMM 引擎**（[Experiments/RfcommProbe/Program.cs](file:///D:/pycharm/WatchKey-Windows/Experiments/RfcommProbe/Program.cs)）：
  - 无 MSIX 依赖，支持 `--daemon` 常驻模式（缓存 `BluetoothDevice`/SDP，消除进程冷启动）与 `PRECONNECT` 靠近趋势预建连。
- **信封加密保险库与宿主机守护**：
  - [watchkey_vault.py](file:///D:/pycharm/WatchKey-Windows/watchkey_vault.py)、[watchkey_agent.py](file:///D:/pycharm/WatchKey-Windows/watchkey_agent.py)、[watchkey_auth_test.py](file:///D:/pycharm/WatchKey-Windows/watchkey_auth_test.py) 全部切至纯 RFCOMM；
  - 仓库已删除旧 `BleBridge/` 与 `watchkey_bridge.py`，宿主机已卸载旧 MSIX 包 `WatchKey.BleBridge`，宿主机 `WatchKey Agent` 计划任务已切至 RFCOMM 实测通过（纯 RTT `264 ms`）。

### 3. Windows 11 隔离机 Credential Provider（阶段 1 → 2 → 3 → 4 联调）
- **阶段 1（零凭据空 Provider）**：`WatchKeyZeroProvider.dll` 在 `win11hao` 零警告编译（`/W4 /WX /guard:cf`），登录/锁屏/重启回归与卸载验收通过，`LogonUI.exe` 零崩溃。
- **阶段 2 & 3（`SYSTEM`-only 管道 + 64×64 手表图标 + 46ms 异步全自动解锁）**：
  - [WatchKeyMockAuthService.cpp](file:///D:/pycharm/WatchKey-Windows/CredentialProvider/Stage2/WatchKeyMockAuthService.cpp)：Session 0 `LocalSystem` 服务，`\\.\pipe\WatchKeyCpAuth` 仅允许 `SYSTEM` 访问并校验对端进程确为 `LogonUI.exe`，单次消费即 `SecureZeroMemory` 清零；
  - [WatchKeyStage2Provider.cpp](file:///D:/pycharm/WatchKey-Windows/CredentialProvider/Stage2/WatchKeyStage2Provider.cpp)：实现 Credential Provider V2，支持 64×64 手表图标、后台 `GrantWatcher -> CredentialsChanged` 异步唤醒与每锁屏周期最多一次自动提交（管理员账户 `hoa` 与普通测试账户 `oha` 均验收通过）。
- **阶段 4（宿主机真实手表 ↔ Win11 VM 全链路联调）**：
  - [watchkey_vm_unlock_demo.py](file:///D:/pycharm/WatchKey-Windows/watchkey_vm_unlock_demo.py) 跑通 Active Console 会话锁屏检测 + 状态直驱 2×2 逻辑（已解锁且信号弱 → 自动锁屏；已锁屏且信号强 → RFCOMM 预建连解包 DEK → Win11 免手自动解锁；失败/离腕误判按 `--retry-cooldown` 3 秒快速重试）。

---

## 三、阶段 5（宿主机原生 C++ 一体化服务落地）

### 已完成并真机/VM 验收
1. **Session 0 `LocalSystem` 蓝牙与权限探针（宿主机真手表实测全通）**：
   - [WatchKeySession0BtProbe.cpp](file:///D:/pycharm/WatchKey-Windows/Experiments/Session0BtProbe/WatchKeySession0BtProbe.cpp) 在宿主机 Session 0 `NT AUTHORITY\SYSTEM` 下实测通过：
     - `DPAPI CRYPTPROTECT_LOCAL_MACHINE` 加解密闭环通过；
     - C++/WinRT `BluetoothLEAdvertisementWatcher` 5 秒捕获手表广播 10 次（RSSI `-35 ~ -37 dBm`）；
     - Win32 Winsock `AF_BTH` RFCOMM 直连通过（建连 `282 ms`，RTT `121 ms`）；
     - C++/WinRT RFCOMM 直连通过（建连 `117 ms`，RTT `65 ms`）。
2. **原生 C++ 单机一体化服务与 CNG 保险库套件（`NativeService/`，零 Python / 零 .NET / 零 OpenSSL / 零 MSIX）**：
   - 全部二进制以 `/W4 /WX /std:c++20 /guard:cf` 零警告编译（[Build-Native.ps1](file:///D:/pycharm/WatchKey-Windows/NativeService/Build-Native.ps1)）；
   - **纯 Windows CNG 密码学**（[WatchKeyCrypto.h](file:///D:/pycharm/WatchKey-Windows/NativeService/WatchKeyCrypto.h)、[WatchKeyVaultOps.h](file:///D:/pycharm/WatchKey-Windows/NativeService/WatchKeyVaultOps.h)）：实现 `RSA-2048 OAEP(SHA-256, MGF1-SHA1)`、`ECDSA P-256`、`ECDH P-256`、`HKDF-SHA256`、`AES-256-GCM` 与 `DPAPI LOCAL_MACHINE`，与手表 Android 11 Keystore 逐字节对齐；
   - **保险库管理工具**（[WatchKeyVaultCli.cpp](file:///D:/pycharm/WatchKey-Windows/NativeService/WatchKeyVaultCli.cpp)）：宿主机真手表实测 `enroll`（RTT `316 ms`）→ `seal` → `unwrap-test`（`matched=true`，RTT `527 ms`）一次全通；
   - **Session 0 `LocalSystem` 正式服务**（[WatchKeyService.cpp](file:///D:/pycharm/WatchKey-Windows/NativeService/WatchKeyService.cpp)）：集成 BLE 测距平滑、靠近趋势异步 RFCOMM 预建连、`SERVICE_CONTROL_SESSIONCHANGE` 零轮询锁屏感知、`post_lock_cooldown_sec`（默认 5 秒防刚 `Win+L` 误解）、`WTSQueryUserToken` 跨会话自动锁屏开关、以及 `SYSTEM`-only `\\.\pipe\WatchKeyCpAuth` 管道；
   - **宿主机 `LocalSystem` 实测**：私有内存仅 **`3.23 MB`**（WorkingSet `16.34 MB`），`Win + L` 触发 `WTS_SESSION_LOCK` → 预建连复用 `pre=1`（`connect=0ms`）→ 真手表解包纯 RTT **`498 ms`** → `GRANT ISSUED`，解锁瞬间 `SecureZeroMemory` 清零。
3. **正式版 Credential Provider 与隔离 VM (`win11hao`) 端到端回归**：
   - [WatchKeyCredentialProvider.cpp](file:///D:/pycharm/WatchKey-Windows/NativeService/WatchKeyCredentialProvider.cpp) + [Install-WatchKeySuite.ps1](file:///D:/pycharm/WatchKey-Windows/NativeService/Install-WatchKeySuite.ps1) + [Uninstall-WatchKeySuite.ps1](file:///D:/pycharm/WatchKey-Windows/NativeService/Uninstall-WatchKeySuite.ps1)；
   - 在 `win11hao` 完整验收锁屏/解锁、冷启动首次登录、`SYSTEM`-only 管道隔离、`LogonUI.exe` 零崩溃（Application Event Log 零 Error）以及一键卸载清理。

### 宿主机正式上线验收（2026-12-09）
- 已在宿主机（`DESKTOP-I2MTS6J`）创建专属系统还原点、核对本地管理员账户并停用旧版 Python 计划任务；
- 已部署正式版 `WatchKeyService.exe` + `WatchKeyVaultCli.exe` + `WatchKeyCredentialProvider.dll`，无回显封存本机凭据到 `C:\ProgramData\WatchKey\vault.bin`（`SYSTEM + Administrators` ACL 加固），真手表解包自检通过（`rtt_ms=414`）；
- **宿主机 `Win + L` 实机真手表免手自动解锁一次性验收通过**，阶段 5 圆满收官！
