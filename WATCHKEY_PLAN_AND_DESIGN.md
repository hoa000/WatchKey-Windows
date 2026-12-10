# WatchKey 项目全景规划、架构设计与演进文档

最后更新：2026-12-10  
整合范围：合并原根目录全部 7 份调研、可行性、MVP 计划、安全架构、交接、阶段进度与阶段 6 加固方案文档，作为本项目唯一的权威设计、进度与运维总纲。

---

## 一、项目定位、硬件基线与工程红线

### 1.1 硬件与运行环境基线
| 维度 | 实机锁定基线 |
| --- | --- |
| **手表端** | 国行 OPPO Watch X3（型号 `OWW261`，ColorOS Watch / Android 11 / API 30，纯 32 位 `armeabi-v7a`，466×466 圆屏，2GB RAM，支持原生低延迟离腕传感器 `LLOB` type 34） |
| **Windows 端** | Windows 11 x64（宿主机 `WORKGROUP` 本地账户 build 26100；隔离测试 VM `win11hao` build 26300） |
| **代码仓库约定** | Windows 与手表端统一维护于 `D:\pycharm\WatchKey-Windows`；**自阶段 6 起以 `WatchKey-Windows\WatchApp` 为手表端唯一开发主仓**，弃用独立副本 `C:\Users\hao\AndroidStudioProjects\WatchKey` |

### 1.2 核心标识与不可触碰红线
* **手表身份密钥（只读复用，绝不改动）**：
  * Android Keystore 别名：`watchkey_device_identity_v1`（ECDSA P-256，私钥永不导出）
  * 已注册公钥：`watchkey_public_key.der`（91 bytes），指纹：`A4E1-F0AD-93FE-810A-E25F-2D8D-828F-EE45`
  * **严禁**：重新生成手表身份密钥、修改别名、覆盖/删除注册公钥、执行 `adb uninstall` 或清空手表应用数据。
* **系统登录安全红线**：
  * Credential Provider CLSID：`{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}`
  * **严禁**过滤或包装 Windows 原生密码/PIN Provider；始终保留系统默认恢复登录入口。
  * **严禁**模拟键盘输入 Windows 密码、**严禁**将凭据/私钥/可重放签名写入日志或 Git。
* **安全边界认知**：
  * BLE MAC 与 RSSI 仅作近距辅助触发，不作为身份凭证；
  * 纯 Challenge-Response 与 RSSI 不能彻底防御低延迟有源中继攻击，需通过 RTT 上限、在腕/锁屏门禁与可选手表确认弹窗构筑纵深防御。

---

## 二、可行性验证与同类项目调研结论

### 2.1 Windows 官方登录机制可行性（2026-11-24 实证）
对 Windows 11 build 26100（`WORKGROUP` 本地账户，未加 AD / Entra ID）的官方 API 约束核查结论：
1. **Windows Hello Companion Device Framework**：微软已自 Windows 10 2004 起正式弃用，且受限能力 `Microsoft.secondaryAuthenticationFactorForLogon_8wekyb3d8bbwe` 不再向开发者授予，不可作为新项目依赖。
2. **证书/智能卡（`KERB_CERTIFICATE_UNLOCK_LOGON`）与 Remote Windows Hello for Business**：均强依赖企业 AD / Entra ID / PKI 基础设施，不适用于 `WORKGROUP` 本地账户。
3. **Credential Provider V2（`ICredentialProvider`）**：微软对其定位是“收集与序列化凭据并交给 LSA 验证”，不能直接把蓝牙验签结果声明为登录成功；要实现免手自动解锁，最终必须向 LSA 提交 `KERB_INTERACTIVE_UNLOCK_LOGON` / `KerbInteractiveLogon` 凭据。

### 2.2 同类开源项目横向对比与借鉴边界
| 项目 | 通信与身份方式 | 凭据保管与解锁方式 | 核心局限 / 许可注意 |
| --- | --- | --- | --- |
| `whyy1/watch-unlock-windows`（及上游 `xiaoka520`） | Apple Watch IRK/RPA + RSSI（先离开再回来） | CurrentUser DPAPI 存真实密码 + LogonUI 命名管道 + CP | 无双向 Challenge-Response；无法可靠判断佩戴状态；**AGPL-3.0（禁止直接复制代码）** |
| `anishdevtech/windows-unlock` | Android 客户端 + 生物识别审批 | AES-GCM 加密密码，AES 密钥由 Android Keystore RSA 包裹，临时会话重封装 | 架构思路最值得借鉴，但原仓真机 LogonUI/休眠恢复未完全验收 |
| `shivaarajput/phonekey` | Android P-256 ECDSA + BLE GATT + RTT 限制 | DPAPI + 手机分片密钥保险库 + CP | 缺少独立真机安全审计 |
| `jorjanion/WristKey` | IRK/RPA + Apple Continuity | DPAPI + CP + 自动锁屏 | Apple 私有广播字段稳定性存疑；许可元数据为 `NOASSERTION` |
| `W1lsp0/BluetoothWinUnlock` / `BltWinUnlock` | 已配对蓝牙在线状态 | Machine DPAPI + LocalSystem 服务 + CP | 无 Challenge-Response，安全边界较弱 |
| `serejaishkin/WristKey` | Wear OS Keystore ECDSA + 运动/存在信号 | CP 自动解锁仍在 Roadmap | 可参考手表确认与运动门禁 |

**WatchKey 独立设计决策**：基于公开 Windows API 独立实现，融合“强 ECDSA 身份认证 + 信封加密（手表 Keystore 持有解包私钥）+ Session 0 `LocalSystem` 服务 + `SYSTEM`-only 命名管道 + Credential Provider V2”，避免退化为“纯本机 DPAPI 静态开关”。

---

## 三、核心架构演进与最终定案

### 3.1 蓝牙通信架构演进实证
1. **阶段 1 探索（正向 BLE GATT）— 实证淘汰**：
   * 经原生 WinRT 探针（`WinRtForwardProbe.exe`）与手表 `adb logcat` 抓包证实：Windows 11 发起正向 GATT 服务发现时，OPPO Watch X3 双芯蓝牙栈 `oppo_erpc_gatt_server` 在响应约 0.9 秒后触发 `bluesleep_tx_timer_expire` / `hsuart_power: on = 0`，导致 Windows 侧稳定 **30–60 秒 ATT 超时（`Unreachable`）**。
2. **阶段 2 过渡（反向 BLE GATT + MSIX `BleBridge`）— 已退役**：
   * Windows MSIX 发布 `7d2a0011` 外设服务，手表作 Central 扫描回连（1.85 秒完成）。缺点是强依赖 MSIX 包身份、跨会话进程通信复杂、且手表端单天线扫描与广播争抢功耗高。现已全面移除 `BleBridge` 与旧 MSIX 包。
3. **最终定案（BLE 不可连接广播测距 + 经典蓝牙 RFCOMM 按需直连）**：
   * **BLE 信道（`7d2a0001-8f3b-4c91-a2d0-123456789abc`）**：手表 100ms 不可连接广播，专职为 Windows 提供实时 RSSI 测距。
   * **RFCOMM 信道（`7d2a0021-8f3b-4c91-a2d0-123456789abc`）**：经典蓝牙按需直连，**零 Wi-Fi、零 MSIX、零扫描争抢**。实测普通鉴权 RTT **229–295 ms**，RSA-OAEP 解包 RTT **472–515 ms**，靠近趋势预建连复用下 PC 侧建连开销仅 **0–8 ms**。

### 3.2 密码学与信封加密保险库架构
* **双密钥隔离（手表 Android Keystore）**：
  * `watchkey_device_identity_v1`（ECDSA P-256）：证明手表身份，签名 `VAULTPUB` 与每次 `UNWRAP` 响应。
  * `watchkey_vault_wrap_v1`（RSA-2048 OAEP-SHA256 / MGF1-SHA1）：专职解包 `DEK`，私钥永不离开 Keystore。
* **信封落盘（`C:\ProgramData\WatchKey\vault.bin`，纯 Windows CNG）**：
  * 随机生成 256-bit `DEK`（明文永不落盘）→ `AES-256-GCM(DEK, iv, WatchKeyCredentialPayload, aad)` 加密凭据；
  * 用手表 `watchkey_vault_wrap_v1` 公钥 RSA-OAEP 加密 `DEK` 得到 `wrappedDek`；
  * 整个信封外层再套 `CryptProtectData(CRYPTPROTECT_LOCAL_MACHINE)` 防离线直接拷贝。
* **解锁瞬时重封装流程**：
  1. Windows Session 0 服务感知锁屏 + 手表靠近（通过平滑 RSSI 与 `post_lock_cooldown_sec` 防误解），生成 16B `nonce` 与一次性内存 **ECDH P-256** 密钥对 `(pcEphPriv, pcEphPub)`；
  2. 通过 RFCOMM（`op=0x01 UNWRAP`）发送 `nonce || pcEphPub || wrappedDek`；
  3. 手表校验 **在腕（`LLOB == 1.0f`）** 且 **未锁屏（`!KeyguardManager.isDeviceLocked`）**（以及可选 `HeyDialog` 确认弹窗）后，在 Keystore 解出 `DEK`，与 `pcEphPub` 做 ECDH + HKDF-SHA256 派生一次性 `wrapKey`，用 AES-256-GCM 重封装 `DEK` 并立即清零手表内存中的 `DEK`，再由 `watchkey_device_identity_v1` 对响应做 ECDSA 签名返回；
  4. Windows 验签、校验 RTT、派生 `wrapKey` 解出 `DEK` → 解密凭据 → 立即 `SecureZeroMemory` 清零 `DEK` 与临时私钥；
  5. 通过 `SYSTEM`-only 命名管道 `\\.\pipe\WatchKeyCpAuth`（SDDL `D:(A;;GA;;;SY)`）一次性移交 `LogonUI.exe` 内的 `WatchKeyCredentialProvider.dll` 提交 LSA，消费后双方立即 `SecureZeroMemory` 清零。

### 3.3 系统核心组件清单
| 组件 | 路径 / 语言 | 职责 |
| --- | --- | --- |
| `WatchKeyService.exe` | `NativeService/WatchKeyService.cpp` (C++20) | Session 0 `LocalSystem` 常驻服务：BLE 测距平滑、RFCOMM 预建连与解包、锁屏感知（`SERVICE_CONTROL_SESSIONCHANGE`）、跨会话自动锁屏、命名管道授权签发 |
| `WatchKeyCredentialProvider.dll` | `NativeService/WatchKeyCredentialProvider.cpp` (C++20) | LogonUI 内运行的 Credential Provider V2：64×64 手表图标、后台异步唤醒、单次消费防重放 |
| `WatchKeyVaultCli.exe` | `NativeService/WatchKeyVaultCli.cpp` (C++20) | 纯 CNG 保险库管理工具（`enroll` / `seal` / `unwrap-test`） |
| `WatchKeyManager.exe` | `WatchKeyManager/` (C# / .NET 8 WPF) | Fluent UI 桌面控制面板与系统托盘：距离阈值校准、服务控制、密码封存、日志查看 |
| `WatchApp` | `WatchApp/` (Kotlin / Android 11) | OPPO Watch X3 前台服务（带官方表盘顶部 Indicator）：BLE 测距广播、RFCOMM 服务端、`LLOB`+Keyguard 门禁、官方 `HeyDialog` 确认弹窗 |

---

## 四、已完成里程碑回顾（阶段 0 → 阶段 5，已收官）

| 阶段 | 达成内容与实机验收结论 |
| --- | --- |
| **阶段 0–1（隔离 VM 空 Provider）** | 在 Win11 隔离 VM（`win11hao`, build 26300）建立基线快照与双测试账户；`WatchKeyZeroProvider.dll` 以 `/W4 /WX /guard:cf` 零警告编译，完成注册、锁屏/解锁、重启回归与卸载验收，`LogonUI.exe` 零崩溃。 |
| **阶段 2–3（`SYSTEM`-only 管道 + 自动提交）** | 实现 `\\.\pipe\WatchKeyCpAuth` 仅 `SYSTEM` + `LogonUI.exe` 校验、64×64 手表磁贴、`GrantWatcher -> CredentialsChanged` **46 ms** 异步唤醒与每锁屏周期单次自动提交（管理员 `hoa` 与普通用户 `oha` 均通过）。 |
| **阶段 4（真手表 ↔ VM 联调）** | 完成手表端 `LLOB`（type 34）+ Keyguard 门禁、双密钥隔离与 RFCOMM 服务端瘦身；宿主机真手表与 Win11 VM 跑通 2×2 靠近解锁/离开锁屏闭环。 |
| **阶段 5（原生 C++ 一体化服务与宿主机上线）** | 落地零 Python / 零 .NET / 零 OpenSSL / 零 MSIX 的 `NativeService/` 套件与 `WatchKeyManager` 控制面板；宿主机 `LocalSystem` 实测私有内存仅 **3.23 MB**，预建连 `connect=0ms`，真手表解包 RTT **414–498 ms**；宿主机 `Win + L` 免手自动解锁一次性验收通过（2026-12-09）。 |

---

## 五、阶段 6 计划：代码体检复核、安全加固与体验优化

### 5.1 体检报告（76 / 100）实机复核结论
经逐行核对三端源码，报告定位的漏洞与代码行号全部属实，但结合实际威胁模型与实机约束作如下修正：
* **确认属实的真 Bug / 真痛点（必改）**：
  1. 手表确认弹窗超时（12s）与 PC 默认 `max_rtt_ms=2000` 直接冲突，导致弹窗模式实际不可用（**提级为 P0**）；
  2. `CpPipeThread` 对 `FILE_FLAG_OVERLAPPED` 管道传 `nullptr` 执行同步读写，属 Win32 未定义行为且无超时；
  3. `WatchKeyManager` 每秒在 UI 线程拉起 `sc.exe`（日均 86,400 次）、托盘 `HICON` GDI 句柄泄漏、修改配置暴力 `sc stop` + `Sleep(700)` + `sc start` 易触发 `1056` 失败；
  4. 电脑睡眠唤醒/开关蓝牙后 `BluetoothLEAdvertisementWatcher` 触发 `Stopped` 不自愈；停服时 `.detach()` 线程存在访问已销毁全局对象的 UAF 风险。
* **风险偏高但顺手加固性价比极高的项**：
  * `VerifyPipeClientIsSystemLogonUI` 补全 `<System32>\LogonUI.exe` 完整路径与 `ProcessIdToSessionId` 校验（纵深防御）；
  * `WatchKeyManager` 改用 `ProcessStartInfo.ArgumentList` 消除命令行参数拼接问题。
* **⚠️ 4 项实机避坑约束（禁止机械照搬报告原建议）**：
  1. **防 `UNWRAP` 预言机优先做协议层 PC 公钥双向验签**：Watch X3 与 Windows 若为 Just Works 配对，Session 0 强改 `BluetoothEncryptionWithAuthentication` 可能导致建连失败且无法弹窗，需实测后再决定是否升级链路级；
  2. **`isOnWrist` 初值改 `false` 前须实测 `LLOB` 首帧回调**：`LLOB` 为 `on-change` 传感器，须确认已佩戴启动服务时驱动会立即补发首帧 `1.0f`，避免死锁拒签；
  3. **`config.ini` 必须统一为带 BOM 的 UTF-16LE（`Encoding.Unicode`）**：Win32 `GetPrivateProfileStringW` 不支持 UTF-8，写成 UTF-8 会导致中文路径乱码；
  4. **离腕停广播必须配合 PC 键鼠空闲门禁与充电状态区分**：严防摘表放电脑旁充电或 ADB 调试时误锁正在使用的电脑。

### 5.2 专项设计：离腕省电与“摘表充电/调试不误锁”闭环
1. **PC 端新增「键鼠空闲门禁」（防误锁核心）**：
   * 自动锁屏条件升级为：**（手表远离或广播失联）AND（当前交互会话键鼠无操作时间 >= `auto_lock_idle_sec`，默认 15s）**。
   * Session 0 直接调用 `WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, sid, WTSSessionInfo, ...)` 读取 `WTSINFO::LastInputTime`，零跨进程依赖。
   * 效果：摘表放桌边充电/调试、手表没电或蓝牙抖动时，只要还在动键鼠**绝不误锁**；起身走开超过 15 秒仍自动锁屏。
2. **手表端广播策略（区分在腕 / 离腕充电 / 离腕未充电）**：
   * **在腕**：保持 `ADVERTISE_MODE_LOW_LATENCY`（100ms）广播；
   * **离腕 + 正在充电（`BatteryManager.EXTRA_PLUGGED != 0`）**：保持广播（可选附带 1B 状态位标记 `OFF_WRIST | CHARGING`，PC 仅禁止解锁而不触发离开锁屏）；
   * **离腕 + 未充电**：直接 `stopAdvertising()` 暂停广播省电（**不切换 `LOW_POWER`**，避免重戴测距延迟恶化与 ColorOS 广播器状态异常），重新佩戴后自动恢复。

### 5.3 第一批实施清单（零协议变更 — ✅ 已完成编译与宿主机部署验收，2026-12-10）
1. **`NativeService` 管道、内存与目录安全**：
   * `CpPipeThread` 改用局部 `OVERLAPPED` + 3s 超时 + `CancelIoEx`；
   * `VerifyPipeClientIsSystemLogonUI` 补齐 `GetSystemDirectoryW` 完整路径比对 + `ProcessIdToSessionId` 一致性校验；
   * 目录创建统一应用 `WATCHKEY_DIR_SDDL`；`WatchKeySetup.iss` 增加 `[Dirs]` 段在复制文件前设置独占 ACL；
   * `g_grant` 内存页调用 `VirtualLock`；`Build-Native.ps1` 补充 `/SDL /Qspectre /CETCOMPAT`。
2. **`WatchKeyService` 稳定性、冷启动提速、热重载与防误锁**：
   * **开机冷启动解锁提速（重点）**：
     * 服务注册增加对蓝牙支持服务 `bthserv` 的依赖（`WatchKeySetup.iss` / `Install-WatchKeySuite.ps1`），避免抢跑撞上蓝牙驱动未就绪；
     * 注册 `SERVICE_ACCEPT_POWEREVENT` + 主循环检测 `watcher.Status()` 非运行态时快速重试自愈（开机/唤醒初期 1s 重试，异常退避）；
     * 修复冷启动首次登录界面状态盲区：除 `WTS_SESSIONSTATE_LOCK` 外，当控制台会话处于无登录用户（`WTSConnected`）或 `LogonUI.exe` 主动连上管道查询状态时，立即判定为“待解锁态”并第一时间后台预热 RFCOMM + 触发解包（不干等 BLE 攒满多帧）；
   * 消除 `TriggerPreconnectAsync` / `TriggerUnwrapAsync` 的 `.detach()` 竞态，停服前等待 in-flight 归零；
   * `config.ini` 统一 UTF-16LE 并支持 `SERVICE_CONTROL_PARAMCHANGE` / 文件时间戳热重载（新增 `auto_lock_idle_sec=15`）；
   * 接入 `WTSINFO::LastInputTime` 键鼠空闲门禁；服务与 CP 日志超 2MB 自动轮转。
3. **`WatchKeyManager` 性能、自启提速与健壮性**：
   * 用 `ServiceController` / `QueryServiceStatusEx` 替换每秒拉起 `sc.exe`，最小化到托盘后降频至 3–5s 或用 `FileSystemWatcher` 监听 `status.json`；
   * `--minimized` 静默启动时延迟加载日志，构建开启 `<PublishReadyToRun>true</PublishReadyToRun>`，自启可选改为计划任务 `AtLogon` 绕过 Windows 11 的 10 秒 `Run` 延迟；
   * 预生成缓存托盘图标并 `DestroyIcon` 消除 GDI 句柄泄漏；
   * `RunProcess` 改为 `ProcessStartInfo.ArgumentList` + MAC/用户名正则校验；
   * `ReadLogTail` 改为文件尾部反向 `Seek` 读取最后 16KB；密码提交改用 `char[]` 并立即 `Array.Clear`。
4. **仓库整洁度与隐私清理**：
   * 剥离正式代码中的个人蓝牙 MAC 与主机名默认硬编码；
   * 清理 `WatchKeyCredentialProvider.cpp` 中 `WatchKeyStage2Provider`、`QueryMockPipe` 等原型命名；移除正式版 CLI `--test-password` / `--expect-password` 明文参数；
   * 归档或清理根目录历史 Python 脚本、`Experiments/`、`CredentialProvider/Stage2/`。

### 5.4 第二批实施清单（双端协议增强 — ✅ 已完成编码、单测、三端编译与手表覆盖安装，2026-12-10）
1. **弹窗超时与无感 RTT 分离 + 手表并发处理**：
   * 手表 `UNWRAP` 响应新增 1B `flags`（如 `0x01 = USER_CONFIRMED`）并纳入 ECDSA 签名；PC 端无感模式严卡 `2000ms`，人工确认模式放宽至 `15000ms`；
   * 手表 `WatchKeyRfcommServer` 改为每连接独立工作线程 + 读写超时。
2. **协议层双向认证（彻底封死 `UNWRAP` 预言机）**：
   * PC 侧 CNG 生成 P-256 身份密钥对（私钥受 `DPAPI LOCAL_MACHINE` / CNG KSP 保护），`enroll` 时向手表绑定 PC 公钥；
   * `UNWRAP` 请求附带 PC 对 `"WatchKey pc unwrap v1\0" || nonce || pcEphPub || wrappedDek` 的 ECDSA 签名，手表验签通过才解包；
   * 在宿主机 Session 0 实测 `BluetoothEncryptionWithAuthentication` 兼容性后再决定是否启用。
3. **Vault AAD 加固、DER 严格校验与单元测试**：
   * `SealCredentialToVault` / `UnwrapCredentialWithWatch` 将注册表 `MachineGuid` + `UserSID` 纳入 AES-GCM AAD；
   * `WatchKeyCrypto.h` 补强 `rsaEncryption` OID、`outerEnd == der.size()`、最短长度编码与 `r/s != 0` 校验；
   * 新增 C++ 单元测试覆盖 `WatchKeyCrypto.h`、`VaultEnvelope` 编解码与 RSSI 状态机。
4. **手表加固、省电闭环与 CP 零轮询唤醒**：
   * `WatchApp/app/src/main/AndroidManifest.xml` 设 `android:allowBackup="false"`；真机实测 `LLOB` 首帧行为后收敛 `isOnWrist` 初值；
   * 落地 5.2 节手表端「在腕 / 充电 / 离腕」BLE 广播省电策略；
   * 服务与 CP 间新增 `SYSTEM`-only 命名事件 `Global\WatchKeyGrantReady` 替代 500ms 轮询，解锁延迟再降约 250ms。

### 5.5 阶段 6 验收标准
| 批次 | 核心验收项 | 通过标准 |
| --- | --- | --- |
| **第一批** | 管道并发与安全 | 挂起客户端 3s 自动超时断开不卡死解锁通道；非 `<System32>\LogonUI.exe` 或跨 Session 请求被拒绝 |
| **第一批** | 冷启动与睡眠自愈 | 宿主机冷启动进登录界面后数秒内即触发手表解锁；睡眠唤醒或开关蓝牙后 10s 内自动恢复 BLE 测距与解锁 |
| **第一批** | 管理端与热重载 | 托盘运行 10 分钟内 `sc.exe` 启动次数为 **0**、GDI 句柄无增长；改开关免重启即时生效，中文路径正常 |
| **第一批** | 防误锁门禁 | 开启自动锁屏后，持续操作键鼠时摘表/关蓝牙不锁屏；停止操作超 15s 后自动锁屏 |
| **第二批** | 弹窗模式端到端 | 开启手表弹窗，等待 4–8 秒点 `✓` 成功解锁；无感模式超过 2000ms 仍拒签 |
| **第二批** | 双向认证防预言机 | 未注册 PC 公钥或篡改签名发起 RFCOMM `UNWRAP`，手表直接拒绝 |
| **第二批** | 单测与 CP 提速 | 密码学单测 100% 通过；Grant 签发到 CP 唤醒提交耗时 `< 50ms` |

---

## 六、阶段 7：多设备与跨形态兼容架构升级（分支 `feat/multi-device-arch`）

> 稳定基线：`master` 分支已打标签 `v1.1.0-single-device-stable`；本阶段全部开发均在独立分支 `feat/multi-device-arch` 推进。

### 6.1 已完成实现与编译验证（2026-12-10）
1. **PC 端多设备注册表、`ITransport` 抽象与 `WKV4` 单密文多信封（`NativeService/`）**：
   * 新增 [WatchKeyTransport.h](file:///D:/pycharm/WatchKey-Windows/NativeService/WatchKeyTransport.h)（`ITransport` 纯虚接口），`RfcommClient` 实现该接口，上层 `WatchKeyVaultOps.h` 与底层传输彻底解耦，为未来 iOS BLE GATT / LAN TLS 留出扩展口；
   * 新增 [WatchKeyDeviceRegistry.h](file:///D:/pycharm/WatchKey-Windows/NativeService/WatchKeyDeviceRegistry.h)（`C:\ProgramData\WatchKey\devices.json` 零依赖 JSON 读写 + 自动从旧 `config.ini` 无缝迁移）；
   * 升级 [WatchKeyCrypto.h](file:///D:/pycharm/WatchKey-Windows/NativeService/WatchKeyCrypto.h) 与 [WatchKeyVaultOps.h](file:///D:/pycharm/WatchKey-Windows/NativeService/WatchKeyVaultOps.h) 实现 `WKV4` 单密文多信封（1 份 AES-GCM 密文 + N 份每设备 `wrappedDek` 槽位），支持通过已有在线设备**免重输密码扩容**（`add-device-slot`）、单设备吊销（`revoke-device`）以及对旧 `WKV3` 保险库的透明向后兼容；
   * 升级 [WatchKeyService.cpp](file:///D:/pycharm/WatchKey-Windows/NativeService/WatchKeyService.cpp) 解析 BLE 30 字节单包广播（18B `7d2a0001-...` UUID + 12B `0x7D2A` Manufacturer Data 含 6B `short_id` 与形态/触发/充电标志位），按设备维护独立 RSSI 窗口、独立阈值、主备优先级调度与自动锁屏聚合；
   * `WatchKeyCryptoTests.cpp` 扩充至 **34 项断言 100% 通过**，全部 C++ 二进制 `/W4 /WX /guard:cf /sdl /Qspectre /CETCOMPAT` 零警告通过。
2. **Android 多 Gradle Module 拆分与 `PresenceGate` 抽象（`WatchApp/`）**：
   * 拆分为 `:watchkey-core`（零厂商依赖核心 + 30B BLE 广播 + `PresenceGate` + 通用 `WatchKeyRfcommServer`）、`:app-watch-oppo`（严格沿用 `applicationId = "com.watchkey.app"` 与原 Keystore 别名，零破坏现有 Watch X3 指纹）与 `:app-watch-wearos-android`（通用 Android / Wear OS 手表版，自动探测 LLOB 并在无传感器机型降级为强制轻触确认），两款手表 APK 均编译通过。
3. **桌面控制面板多设备管理 UI（`WatchKeyManager/`）**：
   * 接入 `devices.json` 与多设备 `status.json`，在「距离与设备」页新增已配对设备列表（显示主/备优先级、设备类型与实时 dBm）、添加设备（自动免密扩容）、设为优先与吊销功能。

### 6.2 后续待办：Android 手机端（`:app-phone`）与 iOS 扩展计划
* **`:app-phone`（Android 手机解锁模块，暂缓实施、协议已预留）**：
  * 复用 `:watchkey-core`（`WatchKeyKeyManager`、`WatchKeyVaultKeyManager`、`WatchKeyRfcommServer`、`WatchKeyBleAdvertiser(DEVICE_TYPE_PHONE)`）；
  * UI 采用 Material 3 + 系统下拉快捷磁贴（`TileService`）默认按需触发 30 秒突发 BLE 广播（`FLAG_ON_DEMAND = 0x04`，零后台耗电、不怕国产 ROM 杀后台），并保留可选亮屏常驻开关；
  * 门禁强制采用 `Keyguard 未锁屏 + BiometricPrompt（指纹/人脸生物识别）`，响应签入 `FLAG_USER_CONFIRMED | FLAG_BIOMETRIC_CONFIRMED (0x03)`，PC 端 `unlock_policy = "require_biometric"` 已就绪强制校验该标志位并放宽 RTT 至 20 秒。
* **iOS / Apple Watch 扩展**：通过实现 `watchkey::transport::ITransport` 的 BLE GATT 传输后端接入，无需改动上层 `WatchKeyVaultOps.h` 与 `WKV4` 保险库。

---

## 七、构建、部署、排障与紧急恢复手册

### 6.1 构建与安装命令
* **Windows 原生 C++ 套件**（`WatchKeyService.exe` / `WatchKeyVaultCli.exe` / `WatchKeyCredentialProvider.dll`）：
  ```powershell
  cd D:\pycharm\WatchKey-Windows
  .\NativeService\Build-Native.ps1
  ```
* **手表端（唯一主仓 `WatchApp/`，禁止 `adb uninstall` 或清数据）**：
  ```powershell
  cd D:\pycharm\WatchKey-Windows\WatchApp
  .\gradlew.bat :app:assembleDebug --console=plain
  adb install -r .\app\build\outputs\apk\debug\app-debug.apk
  ```
* **Windows 端数据与日志目录**（仅 `SYSTEM` + `Administrators` 可访问）：
  * `C:\ProgramData\WatchKey\config.ini` / `status.json` / `vault.bin`
  * `C:\ProgramData\WatchKey\watchkey-service.log` / `watchkey-cp.log`

### 6.2 Credential Provider 紧急恢复与离线回滚
如任何时候怀疑 Credential Provider 影响登录界面，可通过以下任意方式零依赖恢复（绝不影响系统自带 PIN/密码）：

1. **管理员 PowerShell 一键卸载**：
   ```powershell
   .\NativeService\Uninstall-WatchKeySuite.ps1
   # 或零依赖紧急清理脚本：
   .\CredentialProvider\Scripts\Emergency-Remove-WatchKeyProvider.ps1
   ```
2. **安全模式 `cmd.exe` 手工删除注册表**：
   ```cmd
   reg delete "HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}" /f
   reg delete "HKLM\SOFTWARE\Classes\CLSID\{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}" /f
   ```
3. **WinRE 离线恢复**（挂载系统盘 `SOFTWARE` 配置单元至 `HKLM\OFFLINE_SOFTWARE` 后执行）：
   ```cmd
   reg delete "HKLM\OFFLINE_SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}" /f
   reg delete "HKLM\OFFLINE_SOFTWARE\Classes\CLSID\{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}" /f
   ```
