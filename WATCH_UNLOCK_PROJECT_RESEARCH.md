# Windows 手表/手机自动解锁项目调研

调研日期：2026-11-24

## 结论

`whyy1/watch-unlock-windows` 确实实现了 Windows 全自动解锁，但采用的就是
“保存真实 Windows 密码，再由 Credential Provider 提交给 LSA”的方案。

它不是通过 Windows Hello Companion Device Framework，也没有一种 Windows
原生 API 可以直接把蓝牙认证结果转换成登录成功。

它是目前检索到的同类项目中安全设计较完整的一类实现：

- Credential Provider 运行在 LogonUI。
- 常驻守护进程扫描 Apple Watch BLE 广播。
- 使用 IRK 解析 Apple Watch 的轮换随机地址。
- 使用 RSSI 和“先离开、再回来”的状态机判断接近。
- 当前 Windows 用户密码使用 CurrentUser DPAPI 静态加密。
- 守护进程只允许 SYSTEM LogonUI 在同一会话中通过命名管道取一次密码。
- Provider 使用 `KERB_INTERACTIVE_UNLOCK_LOGON` 提交真实密码。

## 目标项目实现

仓库：

- https://github.com/whyy1/watch-unlock-windows
- 调研提交：`1316b20d068c8196dc571b3bde58ac5229ab85fd`
- 许可证：AGPL-3.0

主要组件：

```text
apps/desktop/             Tauri 配置界面
backend/crates/domain     距离和返回解锁状态机
backend/crates/watchd     BLE、锁屏监测、凭据保管、命名管道
backend/crates/provider   Windows Credential Provider
```

### 身份与距离

- 从 Windows 的蓝牙配对数据中读取 Apple Watch IRK。
- 对 BLE 随机地址执行 `ah(IRK, prand)`，识别轮换后的 RPA。
- 不把 BLE MAC 当作永久身份。
- RSSI 只用作近距离门槛，并经过状态机和信号新鲜度检查。
- 必须发生“先离开、再回来”，避免手表原本就在旁边时自动解锁。
- 每次锁屏周期最多提交一次自动解锁。

局限：

- IRK 只证明地址能由 IRK 解析，不构成双向 challenge-response。
- 无法可靠判断手表是否戴着或已解锁。
- RSSI 不是可靠距离。
- 不能抵御广播重放、信号放大或实时中继。

### Windows 凭据保存

- 密码、手表 IRK 和通知密钥使用 DPAPI 按当前 Windows 用户加密。
- 密码必须可还原，因为最后要提交给 Windows 验证。
- 目录 ACL 限制为当前用户和 SYSTEM。
- DPAPI 只保护静态文件；当前用户下的恶意程序仍可能解密。

### Credential Provider 链路

- Provider DLL 位于只有管理员可写的 `Program Files`。
- Provider 运行在 SYSTEM `LogonUI`。
- 守护进程与 Provider 使用命名管道通信。
- 守护进程检查连接方是同一会话的 SYSTEM `LogonUI`。
- Provider 通过 `SECURITY_IDENTIFICATION` 防止管道服务端冒充 LogonUI。
- 验证状态、锁屏状态、Provider 已就绪和配置完整后，才释放密码。
- Provider 打包 `KERB_INTERACTIVE_UNLOCK_LOGON` 并交给 Windows 认证包。

### 状态与限制

- 只在已锁屏、屏幕重新点亮或合盖后开盖等场景提交。
- 单独按 `Win+L` 且屏幕一直点亮时不会自动提交。
- 冷启动首次登录、注销后登录、UAC、CredUI 和改密码界面不处理。
- 不支持 RDP、快速用户切换和多用户并发场景。
- 本项目只负责解锁；自动锁屏依赖 Windows Dynamic Lock 或其他机制。

## 同类项目

### xiaoka520/watch-unlock-windows

- https://github.com/xiaoka520/watch-unlock-windows
- 目标项目的上游前身。
- Rust、Credential Provider、IRK/RPA、RSSI、真实密码。
- 许可证 AGPL-3.0。

### jorjanion/WristKey

- https://github.com/jorjanion/WristKey
- Rust/Tauri、Credential Provider、DPAPI、IRK/RPA。
- README 声称解析 Apple Continuity 数据来判断手表是否佩戴和解锁。
- 同时提供自动锁屏和自动解锁。
- 这些 Apple 私有广播字段的稳定性与实现完整性仍需独立验证。
- GitHub 许可证元数据为 `NOASSERTION`，使用代码前需要单独核对许可。

### Kinetix-x/BltWinUnlock

- https://github.com/Kinetix-x/BltWinUnlock
- C#/C++，Credential Provider。
- 把任意已配对并在线的蓝牙设备作为钥匙。
- 设备在线时显示默认凭据磁贴，按回车解锁。
- 密码使用 machine-scope DPAPI 保存。
- 不读取 RSSI，无法判断距离。
- 许可证 GPL-3.0。

### W1lsp0/BluetoothWinUnlock

- https://github.com/W1lsp0/BluetoothWinUnlock
- C++ Credential Provider + LocalSystem Windows 服务。
- 保存 Windows 用户名和密码。
- 密码使用 LocalMachine DPAPI 保存。
- 可信蓝牙设备靠近后产生短时授权窗口。
- Provider 通过命名管道取密码并提交
  `KerbWorkstationUnlockLogon`。
- README 明确说明当前没有 challenge-response，后续应升级。

### anishdevtech/windows-unlock

- https://github.com/anishdevtech/windows-unlock
- 工程规模较大，包含 Android 客户端、Windows LocalSystem 服务、
  Credential Provider、本地 relay 和手机审批协议。
- Windows 密码使用 AES-GCM 加密，密码密钥由 Android Keystore 中的
  RSA 密钥包裹。
- 每次解锁由 Windows 生成新的 challenge 和临时 RSA 密钥，手机在
  BiometricPrompt 后解包 AES 密钥并重新封装给本次 Windows 会话。
- Windows 端验证签名、过期时间、绑定关系和 AES-GCM 认证标签后，
  才把密码交给系统 Negotiate。
- 这比单纯 DPAPI 保存密码多了“手机持有解包密钥 + 每次生物识别/
  设备密钥释放”的一层保护。
- 项目自身说明仍有未完成的真机 LogonUI、首次开机、休眠恢复和安全
  审计验证，不能把 README 中的设计当成已经全面验收的结论。

### shivaarajput/phonekey

- https://github.com/shivaarajput/phonekey
- Android P-256 ECDSA + Windows Credential Provider + LocalSystem 服务。
- 设计包括 256 位一次性 nonce、BLE GATT challenge-response、RSSI
  双阈值、RTT 限制、DPAPI 加手机绑定 AES 密钥的分片保险库。
- README 声称是 production-grade，但公开仓库的自述和自审计不能替代
  独立安全审计、真实 Winlogon 验收和目标硬件验证。
- 其“手机释放解密密码”的方向值得参考，但需要重点审查 relay、
  RTT、密钥分片和本地 IPC 的实际实现。

### dennis6481/unlock-windows-with-iphone

- https://github.com/dennis6481/unlock-windows-with-iphone
- Windows Credential Provider + LocalSystem 服务，保存加密的 Windows
  密码。
- 需要在锁屏界面选择 `Unlock with iPhone`，再由用户在 Windows 端
  发起一次 presence check；不是完全无操作解锁。
- 需要已存在且已锁定的交互式 Windows 会话，不支持首次开机登录、
  注销后首次登录和远程桌面。
- 该项目明确承认 RSSI 不是安全距离，且不能防中继。

### serejaishkin/WristKey

- https://github.com/serejaishkin/WristKey
- Wear OS 客户端 + 桌面 daemon，使用 Android Keystore ECDSA、
  challenge-response、时间戳和运动/user-presence 信号。
- README 的 Windows Credential Provider 自动解锁仍在 roadmap，
  当前主要验证的是 BLE 协议和锁定/手动挑战链路。
- 适合参考“手表确认”和 RTT/运动信号，不宜把 roadmap 当成现有能力。

### 早期项目

- `Jeric-X/Wintooth`
- `cjbarker/BluetoothProximity`
- `tclass/bluelock`

这些项目较早，主要演示蓝牙在线状态、距离判断或锁屏/解锁，安全设计、
现代 Windows 兼容性和登录界面集成均不适合直接照搬。

## 与当前 WatchKey 的差异

当前 WatchKey 已有：

- ECDSA P-256 Android Keystore 身份。
- Windows nonce challenge-response。
- 注册公钥严格绑定。
- BLE RSSI 和认证状态机。
- Windows 离开自动锁屏。

这些设备认证能力比目标项目的 IRK/RPA 判断更强。目标项目目前仍缺少：

- 真实 Windows 密码的安全保存。
- Credential Provider。
- 登录界面与守护进程的可信 IPC。
- 一次性凭据提交和锁屏周期状态。

## 可借鉴设计

可以独立实现相同架构：

1. 保留现有 ECDSA challenge-response，不使用 IRK 作为完整身份证明。
2. 仅在“已认证后离开并重新接近”时允许解锁。
3. 每次锁屏周期最多提交一次凭据。
4. Credential Provider 必须与当前会话的 SYSTEM LogonUI 通过受限命名管道通信。
5. Credential Provider 和守护程序安装在管理员可写目录。
6. 保存的 Windows 密码使用 CurrentUser DPAPI，并考虑额外的手表密钥分片。
7. 永远保留系统 PIN/密码 Provider 和紧急恢复脚本。
8. 只在隔离虚拟机中开发和首次测试 Provider。

## 代码和许可证注意事项

目标项目是 AGPL-3.0，不能直接把其代码复制进闭源分发项目而不处理
AGPL 义务。

建议基于公开 Windows API、协议和架构独立实现。若复制或修改目标项目代码，
必须按 AGPL-3.0 提供对应源码并保留许可证与 NOTICE。

## 最终判断

如果接受“系统中保存可恢复 Windows 密码”，全自动解锁是可以实现的，
目标项目已经验证这条路线。

适合 WatchKey 的方案是：

- 保留目前更强的 ECDSA 身份认证。
- 借鉴目标项目的 Credential Provider、DPAPI、命名管道、锁屏状态机和
  一次性提交设计。
- 不照搬 IRK/RSSI 作为身份验证。
- 在虚拟机中先实现最小 Provider + 密码保管原型。

### 更强的密码保管方向

如果以后要实现比简单的 CurrentUser DPAPI 密码更好的安全边界，可以
采用“两把钥匙”的方向：

1. Windows 只保存 AES-GCM 加密后的密码。
2. AES 密钥不是直接由 Windows 保存，而是由手表 Keystore 中的
   独立密钥包裹。
3. 每次解锁由 Windows 生成新的 challenge 和临时公钥。
4. 手表先用现有 ECDSA 私钥证明身份，再用受用户确认/生物识别保护的
   密钥解包密码密钥，并重新封装给本次 Windows 会话。
5. Windows 验证签名、nonce、绑定关系、过期时间和临时公钥后才交给
   Credential Provider。
6. 解锁后立即清除明文缓冲，并保留系统 PIN/密码 Provider。

这仍然不能让已控制电脑的高权限恶意程序永远看不到解锁瞬间的密码，
但它可以避免“只复制磁盘上的 DPAPI blob 就能恢复密码”。
