# WatchKey Windows 自动解锁可行性验证

验证日期：2026-11-24

## 结论

在当前电脑上，不能使用微软仍在支持的通用 API，实现“只靠近手表、
不输入 Windows PIN/密码、也不保存可恢复登录秘密”的自动解锁。

当前推荐方案：

1. 保留已完成的 `AUTHENTICATED` / `FAR` 状态机和离开自动锁屏。
2. 锁屏后，手表靠近并完成 challenge-response 时，在手表上要求一次
   明确确认。
3. Windows 仍使用系统 Windows Hello PIN 或其他系统凭据完成解锁。
4. 不安装 Credential Provider，不保存 Windows 密码。

如果必须做到完全无操作解锁，只能在以下两类方案中选择：

- 在 Credential Provider 中保存可恢复的 Windows 密码，并依赖
  DPAPI/TPM 保护。技术上可行，但会降低安全边界，也不符合当前项目
  “不保存固定密码”的原则。
- 使用证书/智能卡登录。当前电脑未加入域或 Entra ID，没有相应 PKI，
  因此不适用。

## 官方依据

### Windows Hello Companion Device Framework

微软文档明确注明：

> The API for the Windows Hello companion device framework is deprecated
> in Windows 10, version 2004.

同时，所需 restricted capability
`Microsoft.secondaryAuthenticationFactorForLogon_8wekyb3d8bbwe`
自 Windows 10 2004 起不再授予开发者账户。

该框架还要求：

- 微软特别批准的 UWP 配套应用。
- Windows 侧设置 Windows Hello PIN。
- 每次解锁都必须有用户意图信号和用户存在信号。
- 设备保存 HMAC 密钥并参与更复杂的解锁协议。

因此不能用它作为当前 Windows 11 版本的新项目依赖。

参考：

- https://learn.microsoft.com/windows/uwp/security/companion-device-unlock
- https://learn.microsoft.com/windows/uwp/packaging/app-capability-declarations

### Credential Provider

微软对 Credential Provider 的定位是：

- 收集、描述和序列化凭据。
- 将凭据交给 LSA/认证包进行验证。
- Credential Provider 本身不是身份验证或安全策略执行机制。

因此，自定义 Credential Provider 不能直接把“手表签名验证成功”
声明成 Windows 登录成功。它仍须提交认证包认可的凭据。

参考：

- https://learn.microsoft.com/windows/win32/secauthn/credential-providers-in-windows
- https://learn.microsoft.com/windows/win32/api/credentialprovider/nn-credentialprovider-icredentialprovider

### 密码解锁结构

`KERB_INTERACTIVE_UNLOCK_LOGON` 用于交互式工作站解锁，其底层仍是密码
登录凭据。若要完全无操作解锁，必须能够提供可验证的 Windows 密码。

参考：

- https://learn.microsoft.com/windows/win32/api/ntsecapi/ns-ntsecapi-kerb_interactive_unlock_logon

### 证书/智能卡解锁结构

`KERB_CERTIFICATE_UNLOCK_LOGON` 支持智能卡证书解锁，但需要：

- 受信任 CA 签发的登录证书。
- 正确的账户映射和登录策略。
- 证书私钥或智能卡 PIN。

通常用于企业域、Entra ID 或 PKI 环境，不适合当前未加入域的本地账户。

参考：

- https://learn.microsoft.com/windows/win32/api/ntsecapi/ns-ntsecapi-kerb_certificate_unlock_logon

### Remote Windows Hello for Business

Remote Windows Hello for Business 允许已注册的便携设备作为桌面认证
伴侣，但要求：

- 桌面必须加入 Azure AD/Entra ID。
- 配套设备必须配置 Windows Hello for Business PIN。

当前电脑不满足这些条件。

参考：

- https://learn.microsoft.com/graph/api/resources/intune-onboarding-deviceenrollmentwindowshelloforbusinessconfiguration

## 当前电脑环境

只读检查结果：

```text
Windows build:       26100
Computer domain:     WORKGROUP
Part of domain:      No
AzureAdJoined:       NO
EnterpriseJoined:    NO
DomainJoined:        NO
Current account:     DESKTOP-I2MTS6J\hao
```

因此：

- 域智能卡/PKI 解锁：不适用。
- Remote Windows Hello for Business：不适用。
- Windows Hello Companion Device Framework：已弃用且能力受限。
- 自定义 Credential Provider 直接放行：不可行。

## 可选路线

### 路线 A：安全的近场确认解锁

建议优先采用。

流程：

1. Windows 已锁屏。
2. 手表处于近距离并通过 challenge-response。
3. 手表显示“解锁此电脑？”并要求按键确认。
4. Windows 显示系统 PIN/Windows Hello。
5. 用户输入 PIN 完成解锁。

安全优势：

- 不保存 Windows 密码。
- 不绕过 Windows 登录策略。
- 手表提供身份和明确意图，Windows 系统凭据仍由系统验证。

限制：

- 不能做到完全无操作解锁。

### 路线 B：Credential Provider + 受保护密码

技术流程：

1. 一次性配置时，用户主动提供 Windows 密码。
2. 使用 DPAPI-NG/TPM 绑定当前用户和设备后保存。
3. 手表 challenge-response 成功后，Credential Provider 解密密码。
4. 提交 `KERB_INTERACTIVE_UNLOCK_LOGON`。

主要风险：

- 系统中存在可恢复的登录秘密。
- Credential Provider 运行在 Winlogon 上下文，错误可能导致无法登录。
- 修改密码、账户迁移、TPM 变化和系统更新都可能导致故障。
- 必须保留系统 PIN/密码作为恢复方式。

不建议在当前日常账户直接实验。

### 路线 C：企业证书/智能卡

仅适用于具备 AD、Entra ID 和证书基础设施的环境。

当前 WORKGROUP 本地账户不适用。

## 建议

暂不开发 Credential Provider。

下一步先实现路线 A 的安全体验：

- Windows 锁屏。
- 手表靠近并自动完成身份验证。
- 手表显示明确的“确认解锁”操作。
- 用户确认后，Windows 显示系统 PIN。

如果后续明确接受“保存受 TPM/DPAPI 保护的 Windows 密码”，再在虚拟机和
备用管理员账户下另行验证 Credential Provider。
