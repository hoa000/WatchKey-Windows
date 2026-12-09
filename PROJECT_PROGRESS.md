# WatchKey 项目进度总览

更新日期：2026-12-09  
硬件基线：国行 OPPO Watch X3（`OWW261`, Android 11 / API 30） + Windows 11 x64（宿主机 build 26100 / 隔离测试 VM `win11hao` build 26300）

---

## 一、核心架构定案

| 维度 | 最终方案 | 实证依据 |
|---|---|---|
| **BLE 认证链路** | **路线 B：反向 GATT（Windows MSIX 广播 `0011`，手表扫描连接）** | 原生 WinRT（非 MSIX）探针与 `bleak` 对照实测证实：正向 GATT（Windows 连手表 `0001`）在 OPPO Watch X3 双芯 `oppo_erpc_gatt_server` / `bluesleep` 下稳定触发 30–60 秒 ATT 超时返回 `Unreachable`；反向 GATT 同机实测 0.4–2.5 秒稳定完成。 |
| **解锁凭据机制** | **信封加密密码保险库（手表参与解包 `DEK`）+ Windows Credential Provider V2** | 微软 Companion Device Framework 已自 Win10 2004 弃用，WORKGROUP 本地账户无企业 PKI；通过 `AES-256-GCM(DEK)` 密文存盘 + 手表 Keystore RSA-2048 OAEP 解包 `DEK` + 一次性 ECDH/HKDF 重封装，避免退化为纯本机 DPAPI 开关。 |
| **系统安全边界** | **离线纯蓝牙（零 Wi-Fi 依赖）+ 严禁过滤/包装系统 PIN/密码 Provider** | 系统默认 PIN/密码始终作为恢复入口保留；授权与明文凭据仅在内存中瞬时存在并调用 `SecureZeroMemory` 清零。 |

---

## 二、已完成并真机验收的里程碑

### 1. 手表端（Android 11 / `OWW261`）
- **双密钥隔离**：
  - 现有设备身份密钥 `watchkey_device_identity_v1`（ECDSA P-256，Android Keystore）全程保持完好未变；
  - 新增独立保险库包装密钥 `watchkey_vault_wrap_v1`（RSA-2048 OAEP-SHA256，[WatchKeyVaultKeyManager.kt](file:///C:/Users/hao/AndroidStudioProjects/WatchKey/app/src/main/java/com/watchkey/app/WatchKeyVaultKeyManager.kt)），私钥永不离开 Keystore。
- **在腕与锁屏门禁**：
  - 接入 OPPO Watch X3 原生低延迟离腕传感器 `Sensor.TYPE_LOW_LATENCY_OFFBODY_DETECT`（wake-up `LLOB`, type 34）与 `KeyguardManager.isDeviceLocked`，实现离腕/锁屏立即停扫并拒签；亮屏时自动刷新 `LLOB` 防驱动读数滞后。
- **后台扫描与官方控件体验**：
  - 修复 Android 11 后台 BLE 扫描权限（`foregroundServiceType="connectedDevice|location"` + `ACCESS_BACKGROUND_LOCATION` + Doze 白名单），**退回表盘无需打开 App 即可稳定解包**；
  - 接入 OPPO 官方表盘顶部 Indicator（`show_heytap_indicator = true`）；
  - 首页使用官方 `HeySwitch` 提供 **「解锁确认弹窗」**（OPPO 官方 `HeyDialog` 圆屏 `✕`/`✓` + 震动）与 **「极速响应模式」**（3.5s/1.5s 呼吸节拍 vs 25% `BALANCED` + 抬腕 5 秒突发窗）双开关；
  - 广播频率提升至 100ms（`ADVERTISE_MODE_LOW_LATENCY`）优化 RSSI 刷新流畅度。

### 2. Windows 端：MSIX BLE Bridge 与信封加密保险库
- **Bridge 安全与性能升级**（[BleBridge/Program.cs](file:///D:/pycharm/WatchKey-Windows/BleBridge/Program.cs)）：
  - 启动生成随机 256-bit 会话令牌写入受严格 ACL 保护的 `bridge.token`，`127.0.0.1:47831` 强制 `AUTH|VAULT <token> <payload>` 常量时间校验，拦截非法/旧格式请求；
  - 精确测量纯 BLE 往返 RTT（实测普通认证 `204 ms`，RSA-OAEP `DEK` 解包 `455–607 ms`）；
  - 复用 `GattServiceProvider` 减少 ~200ms 重建开销，并增加客户端提前断开的 `IOException` 容错。
- **手表参与解包 `DEK` 保险库**（[watchkey_vault.py](file:///D:/pycharm/WatchKey-Windows/watchkey_vault.py)）：
  - `enroll-vault-key`：通过原 ECDSA 身份密钥验签获取并绑定手表 RSA-2048 保险库公钥；
  - `seal-test` / `unwrap-test`：实机跑通 `DEK` 封装、一次性 ECDH P-256 + HKDF-SHA256 + AES-256-GCM 重封装、ECDSA 验签、RTT 上限校验与内存即时清零。

### 3. Windows 11 隔离机 Credential Provider（阶段 1 → 2 → 3 → 4 联调）
- **阶段 1（零凭据空 Provider）**：`WatchKeyZeroProvider.dll` 在 `win11hao` 零警告编译（`/W4 /WX /guard:cf`），登录/锁屏/重启回归与卸载验收通过，`LogonUI.exe` 零崩溃。
- **阶段 2 & 3（`SYSTEM`-only 管道 + 64×64 手表图标 + 46ms 异步全自动解锁）**：
  - [WatchKeyMockAuthService.cpp](file:///D:/pycharm/WatchKey-Windows/CredentialProvider/Stage2/WatchKeyMockAuthService.cpp)：Session 0 `LocalSystem` 服务，`\\.\pipe\WatchKeyCpAuth` 仅允许 `SYSTEM` 访问并校验对端进程确为 `LogonUI.exe`，单次消费即 `SecureZeroMemory` 清零；
  - [WatchKeyStage2Provider.cpp](file:///D:/pycharm/WatchKey-Windows/CredentialProvider/Stage2/WatchKeyStage2Provider.cpp)：实现 Credential Provider V2（`ICredentialProvider` + `ICredentialProviderSetUserArray` + `ICredentialProviderCredential2`），支持 64×64 手表图标、后台 `GrantWatcher -> CredentialsChanged` 异步唤醒与每锁屏周期最多一次自动提交（管理员账户 `hoa` 与普通测试账户 `oha` 均验收通过）。
- **阶段 4（宿主机真实手表 ↔ Win11 VM 全链路联调）**：
  - [watchkey_vm_unlock_demo.py](file:///D:/pycharm/WatchKey-Windows/watchkey_vm_unlock_demo.py) 跑通“离开进入 `FAR` → `BUILTIN\Users` 标准 `LockWorkStation` 自动锁屏 → 走近检测 `LogonUI.exe` 锁屏态 → 真实手表在腕/验签/解包 `DEK`（455 ms）→ Win11 免手自动解锁”。

---

## 三、待推进与下一阶段路线

1. **纯蓝牙无抢占探索（实验 B）**：验证“BLE 纯广播测 RSSI + 经典蓝牙 RFCOMM（SPP）按需直连解包”在 OPPO Watch X3 + Windows 11 上的可行性与延迟（目标：零 Wi-Fi、零 BLE 扫描抢占、摆脱 MSIX 依赖）。
2. **宿主机生产化收口**：
   - 将 Python 联调原型收敛为 Windows Session 0 `LocalSystem` 正式服务（集成状态机、ECDSA 验签、信封加密保险库与 `\\.\pipe\WatchKeyCpAuth`）；
   - 在隔离 Win11 VM 完整回归冷启动首次登录、睡眠/休眠唤醒、修改密码、卸载与 WinRE 紧急恢复后，再评估部署到日常宿主机。
