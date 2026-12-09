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

## 三、阶段 5 计划（宿主机生产化落地，暂缓推进）

1. **后端全面重构为原生 C++ 单机一体化服务（替代 Python + `RfcommProbe.exe` + SSH）**：
   - 将现有 `WatchKeyMockAuthService.cpp` 升级为完整的 **C++（C++/WinRT + Win32/BCrypt）Session 0 `LocalSystem` 正式服务**，彻底告别 Python 运行时、子进程桥接、SSH 与 `WatchKeyGrantTool.exe`；
   - **原生集成能力**：
     - BLE 测距：C++/WinRT `BluetoothLEAdvertisementWatcher`；
     - 按需解包：Win32 Winsock `AF_BTH` / WinRT 经典蓝牙 RFCOMM（支持靠近趋势预建连）；
     - 锁屏感知：通过 `SERVICE_CONTROL_SESSIONCHANGE` 原生订阅 `WTS_SESSION_LOCK` / `WTS_SESSION_UNLOCK` 事件（零轮询、零耗时）；
     - 密码学与内存安全：Windows CNG (`BCrypt`) 完成 ECDSA 验签 + ECDH/HKDF/AES-256-GCM 解包，明文凭据全程驻留受控缓冲区并在提交给 Credential Provider 后立即 `SecureZeroMemory` 物理清零；
     - 资源占用目标：单进程常驻内存 **~5–10 MB**，零外部运行环境依赖。
2. **Session 0 权限与 DPAPI 作用域验证**：
   - 在隔离 VM 实测 Session 0 `LocalSystem` 下 WinRT BLE 扫描与经典蓝牙 RFCOMM 权限行为；
   - 将保险库外层 DPAPI 改为 `SYSTEM` / `LOCAL_MACHINE` 作用域（或独立服务封存工具），确保锁屏无用户登录态时可正常读取。
3. **账户类型兼容与宿主机安全兜底**：
   - 核对宿主机登录方式（本地账户密码 vs 微软账号密码；注意 Windows Hello PIN 不走密码凭据，且始终保留系统自带 PIN/指纹/密码 Provider 作为恢复入口）；
   - 在隔离 Win11 VM 完整回归冷启动首次登录、睡眠/休眠唤醒、修改密码、卸载清理；
   - 宿主机部署前创建 **系统还原点** 并确认独立恢复管理员账户与一键卸载脚本。
