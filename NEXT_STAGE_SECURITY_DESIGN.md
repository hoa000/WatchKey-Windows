# WatchKey 下一阶段安全架构设计文档

日期：2026-12-08  
适用范围：基于阶段 1/2 实测结论（**路线 B：保留反向 GATT**）的下一阶段演进设计。  
约束声明：本文档仅做架构与协议设计，**不修改现有手表身份密钥 `watchkey_device_identity_v1` 或公钥 `watchkey_public_key.der`**。

---

## 一、路线 B 系统架构：Session 0 服务与 MSIX Bridge 安全隔离

### 1.1 为什么保留反向 GATT（路线 B）
经真机实测（`WinRtForwardProbe.exe` + `watchkey_gatt_test.py` + OPPO Watch X3 `logcat`）：
- 正向 GATT（Windows 作 BLE Central 连接手表 `7d2a0001`）在 `GetGattServicesAsync` / `GetGattServicesForUuidAsync`（无论 `Cached` 还是 `Uncached`，也无论是否修复 `0005` 预读与 `offset` 切片）均稳定触发 **30–60 秒 ATT 超时并返回 `GattCommunicationStatus.Unreachable`**；手表日志证实 OPPO 双芯 `oppo_erpc_gatt_server` 在响应 `handle=166` 后 0.9 秒即将蓝牙串口进入休眠（`bluesleep_tx_timer_expire` / `hsuart_power: on = 0`）。
- 反向 GATT（Windows MSIX 广播 `7d2a0011`，手表作 Central 连接）在同机同秒实测仅需 **1.85 秒** 完成全链路认证。
- 因为 Windows `GattServiceProvider.StartAdvertising()` 强制要求 MSIX 包身份与 `bluetooth` capability（普通 Win32 或 Session 0 `LocalSystem` 进程调用返回 `E_ACCESSDENIED`），故采用**权限分离的双组件架构**。

### 1.2 信任边界与安全隔离设计

```text
[Session 0: WatchKeyService (LocalSystem)]  <-- 高特权可信核
  ├─ 持有：已注册公钥、信封加密密文库、认证状态机、锁屏控制 (WTSDisconnectSession)
  ├─ 持有：仅 SYSTEM 可访问命名管道 \\.\pipe\WatchKeyCpAuth (SDDL: D:(A;;GA;;;SY))
  └─ 不直接调用 GattServiceProvider.StartAdvertising()
          │
          │  受保护本地 IPC（命名管道 + 256-bit 会话令牌 + 进程身份校验）
          ▼
[Session 1: WatchKey.BleBridge (MSIX)]      <-- 降权为“哑传输代理”
  ├─ 仅负责：发布 0011 GATT Peripheral 广播、收发公开 nonce/密文包/签名
  ├─ 不持有：任何 Windows 密码、明文 DEK、注册策略或解锁授权权
  └─ 即使当前用户会话被恶意程序入侵，也无法伪造手表签名或解包 DEK
          │
          │  BLE 反向 GATT (0011)
          ▼
[OPPO Watch X3: WatchKey]                   <-- 硬件隔离信任根
  ├─ Android Keystore ECDSA P-256 (watchkey_device_identity_v1)
  ├─ 新增独立解包/协商密钥 (不改动现有身份密钥)
  └─ 在腕传感器 (LLOB type 34) + Keyguard 门禁 + 事件触发省电扫描
```

### 1.3 取代当前无鉴权 `127.0.0.1:47831` TCP 接口的方案
1. **改用本地命名管道（`\\.\pipe\WatchKeyBleBridge_<SessionId>`）或强制令牌认证的 Loopback**：
   - 启动 Bridge 前，Session 0 服务生成 32 字节（256-bit）随机 `BridgeSessionToken`，写入仅 `SYSTEM` 与当前交互用户 SID 可读的临时受保护目录，并通过 `CreateProcessAsUser`（或安全启动通道）拉起 MSIX。
   - 每次请求均需携带 `HMAC-SHA256(BridgeSessionToken, seq || command || payload)` 防重放与防本地任意进程注入。
   - 服务端调用 `GetNamedPipeClientProcessId` 校验对端进程包身份确为 `WatchKey.BleBridge_kcph8kj4vtyp2`。
2. **最小权限原则**：Bridge 永远不接触明文凭据；`\\.\pipe\WatchKeyCpAuth` 仅对 `SYSTEM` 开放，Bridge 与普通用户进程完全无法连接。

---

## 二、密码保险库设计：信封加密 + 手表参与解包 `DEK`

> **核心目标**：避免退化为“纯本机 DPAPI 开关”（即攻击者仅拷贝本机磁盘文件并在当前用户态调用 `CryptUnprotectData` 即可还原明文密码）。

### 2.1 密钥层级与存储布局
- **现有身份密钥（只读复用，绝不改动）**：`watchkey_device_identity_v1`（ECDSA P-256，用于证明手表身份与签名每次解包响应）。
- **新增手表保险库包装密钥（`watchkey_vault_wrap_v1`）**：
  - 存储于 Android Keystore（RSA-OAEP-256 或硬件支持条件下的 AES-256-GCM / ECDH 密钥；Android 11 API 30 优先选用 **RSA-2048 OAEP with SHA-256**，Keystore API 23+ 原生支持，兼容性最佳）。
  - 私钥永不离开手表 Keystore。
- **数据加密密钥 `DEK`（256-bit 随机 AES 密钥）**：
  - 仅在配置保险库时于 PC 内存中生成一次。
  - **明文 `DEK` 永不落盘**。
- **PC 端落盘文件**（存于仅 `SYSTEM` 可读写的 `%ProgramData%\WatchKey\vault.bin`）：
  1. `EncryptedCredential = AES-256-GCM(key = DEK, nonce = iv_12B, plaintext = UTF16(Domain\User + Password), aad = UserSID || MachineGuid || KeyFingerprint)`
  2. `WatchWrappedDEK = RSA-OAEP-SHA256-Encrypt(pub = WatchVaultPubKey, plaintext = DEK)`
  3. 上述整个结构体再外层套一层 `LocalMachine/SYSTEM` DPAPI（`CryptProtectData`）防离线直接读取。

### 2.2 锁屏解锁时的瞬时解包与内存清零流程
1. **锁屏态检测与靠近触发**：Session 0 服务确认目标交互会话处于锁屏态，且手表 RSSI 进入近距阈值并满足“先离开、再回来”状态机。
2. **生成一次性临时会话密钥**：Session 0 服务生成：
   - 16 字节新鲜 `challengeNonce`；
   - 一次性临时 **ECDH P-256 密钥对** `(ephPriv, ephPub)`（或临时 RSA-2048 公钥，仅本次解锁有效，存纯内存）。
3. **通过反向 GATT 发送解包请求**：
   - 将 `challengeNonce || ephPub || WatchWrappedDEK` 发布到 Bridge 扩展特征（MTU 247 支持分片或单次写入）。
4. **手表端门禁校验与重封装**：
   - 校验 **在腕状态（`LLOB == 1.0f`）** 且 **手表未锁屏（`!KeyguardManager.isDeviceLocked`）**；任一不满足立即拒绝。
   - 若开启“轻触确认”策略，弹窗等待用户点按确认（超时 8 秒自动拒绝）。
   - 手表用 `watchkey_vault_wrap_v1` 私钥在 Keystore 内解包得到 `DEK`，立即用 PC 传来的 `ephPub` 做 ECDH + HKDF-SHA256 派生 `sessionKey`，再用 `AES-256-GCM(sessionKey, DEK)` 重新封装为 `RewrappedDEK`，并立即清零手表内存中的 `DEK` 字节数组。
   - 手表用现有 `watchkey_device_identity_v1` 对 `domain || challengeNonce || SHA256(ephPub) || SHA256(RewrappedDEK)` 做 ECDSA 签名，一并写回 Bridge。
5. **Windows 端验签、瞬时解密与 `SecureZeroMemory`**：
   - Session 0 服务验证 ECDSA 签名、RTT 上限、会话与锁屏周期绑定。
   - 用内存中一次性 `ephPriv` 解出 `DEK`，立即销毁 `ephPriv`。
   - 用 `DEK` 解密 `EncryptedCredential` 得到明文凭据，立即 `SecureZeroMemory(DEK)`。
   - 通过 `SYSTEM`-only 命名管道将一次性凭据交给 LogonUI 中的薄 C++ Credential Provider；Provider 序列化为 `KERB_INTERACTIVE_UNLOCK_LOGON` 提交给 LSA 后，双方立即对所有明文缓冲执行 `SecureZeroMemory` 并标记本次锁屏周期已消费。

---

## 三、手表端在腕门禁、抗中继增强与省电改造

### 3.1 硬件实测核查结论（OPPO Watch X3 / `OWW261` / Android 11）
通过 `adb -s 84c93188 shell dumpsys sensorservice` 实机核查确认：
- **原生支持低延迟离腕传感器**：
  `0x00000022) LLOB | OPPO | ver: 3 | type: android.sensor.low_latency_offbody_detect(34) | perm: n/a | flags: 0x00000003`
  - 无需申请敏感权限 `BODY_SENSORS`（`perm: n/a`）；
  - `flags: 0x00000003` 表示其为 **Wake-up + On-Change** 硬件传感器，待机功耗极低。
- **Keyguard 锁屏状态**：Android 11 原生支持 `KeyguardManager.isDeviceLocked` 与 `KeyguardManager.isKeyguardLocked`。

### 3.2 在腕门禁策略（“离腕拒签 + 停扫省电”）
- 在 `WatchKeyService` 中注册 `Sensor.TYPE_LOW_LATENCY_OFFBODY_DETECT` 监听：
  - `event.values[0] == 1.0f`：在腕（`ON_BODY`）；
  - `event.values[0] == 0.0f`：离腕（`OFF_BODY`）。
- **门禁硬规则**：
  1. 只要检测到 `OFF_BODY` **或** `keyguardManager.isDeviceLocked == true`：
     - **立即停止 BLE 反向扫描**（省电）；
     - **拒绝对任何 Challenge/DEK 解包请求签名**（防摘表盗刷）。
  2. 仅当重新佩戴（`ON_BODY`）且用户完成手表解锁（`!isDeviceLocked`）后，才恢复广播与扫描调度。

### 3.3 反向扫描省电改造（替代当前 100% 占空比死循环）
当前 `WatchKeyReverseAuthenticator.kt` 使用 `SCAN_MODE_LOW_LATENCY`（实机 logcat 证实为 `scan_interval=6553, scan_window=6553`，即 100% 连续开射频）且每 30 秒超时后间隔 3 秒死循环重启，功耗极高。改造分两层：
1. **常驻低功耗扫描替代高功耗死循环**：
   - 将默认后台扫描模式改为 `SCAN_MODE_LOW_POWER`（占空比约 10%，且配合硬件 `ScanFilter(SERVICE_UUID = 0011)` 下沉到蓝牙芯片过滤，AP 可休眠）。
   - 仅在检测到 `ON_BODY` 且屏幕亮起/抬腕（`Wrist_Tilt` type 26）或收到 Windows 唤醒信标时，短时升档至 `SCAN_MODE_BALANCED` / `LOW_LATENCY` 窗口（例如 10 秒突发窗口），超时自动回落。
2. **认证成功后退避**：
   - 锁屏解锁完成后无需 3 秒后立即高频扫描，可按当前状态延长退避间隔（例如 30–50 秒对齐 PC 周期重认证，或仅由 PC 锁屏态按需发起广播）。

### 3.4 抗中继增强策略（RTT 上限 + 可选轻触确认）
- **明确安全边界**：BLE RSSI 与纯 Challenge-Response **不能彻底防御**具备低延迟转发能力的有源中继攻击。
- **缓解措施**：
  1. **RTT 上限校验**：Windows 端在 Bridge 记录“手表连接读 `0014` → 写回 `0015`”的纯 GATT 往返耗时（本机实测直连约 150–300 ms，含 Keystore 签名约 126 ms）。锁屏解锁场景可设严格上限（如 `<= 600 ms`，具体按真机 P99 标定），超过即拒绝解锁，提高跨网中继门槛。
  2. **可选轻触确认（高安全模式）**：锁屏解锁时在手表弹出震动提示与“确认解锁电脑”按钮（仅在用户主动点击后释放签名与 `RewrappedDEK`），彻底阻断无感知中继解锁。
