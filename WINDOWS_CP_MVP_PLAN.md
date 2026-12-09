# WatchKey Credential Provider MVP Plan

日期：2026-11-24

## 现有 VMware 环境

- VMware Workstation 26.0.1
- 安装目录：`D:\xvniji VMware`
- 已有虚拟机：`D:\xvniji VMware\WIN xnj\Windows 10 x64\Windows 10 x64.vmx`
- Guest：Windows 10 Pro，build 19045
- 配置：4 vCPU、6.5 GiB RAM、EFI、NAT、NVMe 系统盘
- 已有快照：`Windows 10 x64-Snapshot1`
- 主机虚拟化已启用
- `vmrun.exe list` 当前启动失败，但 VMware 服务和虚拟机文件存在，可优先使用
  VMware Workstation GUI

这个 VM 可用于第一阶段 Provider 安全验证，但不能替代最终的 Windows 11
验收环境。当前主机是 Windows build 26100，而 VM 是 build 19045。

## MVP 目标

只验证完整登录链路：

1. Credential Provider DLL 能被 LogonUI 正常加载和卸载。
2. 它可以与受信任的本地服务通过命名管道通信。
3. 只有服务确认一次有效授权后，Provider 才提交测试账户凭据。
4. 用户可以使用系统 PIN/密码正常恢复登录。
5. 任何异常、超时、进程退出或服务不可用都不会破坏登录界面。

本阶段不直接使用当前日常 Windows 账户。

## 测试账户

虚拟机中需要：

- 一个专用普通测试账户，设置已知密码。
- 一个独立管理员恢复账户。
- 系统自带 Pin/Password Provider 始终保留。

禁止：

- 禁用或过滤系统 Credential Provider。
- 包装 Windows 自带 Provider。
- 修改当前日常主机登录组件。
- 在 VM 未做快照前安装测试 Provider。

## 分阶段实施

### 阶段 0：虚拟机准备

- 关闭测试 VM。
- 创建新快照，名称建议：
  `WatchKey CP Baseline 2026-11-24`。
- 启动 VM，确认普通测试账户和恢复管理员账户都能登录。
- 记录当前 `WTSQuerySessionInformation`、锁屏和凭据 Provider 工作状态。

验收：两个账户均可正常登录；快照可以恢复。

### 阶段 1：空 Provider

- 构建 x64 Credential Provider DLL。
- 注册 COM CLSID 和 Credential Provider GUID。
- Provider 只枚举零个凭据。
- 不读取密码、不启动服务、不自动提交。

验收：

- PIN/密码磁贴完全不变。
- 登录、锁屏、解锁、重启都正常。
- 卸载脚本可以删除 Provider 注册。

### 阶段 2：命名管道 + 手动授权

- 增加 LocalSystem 测试服务或管理员启动的测试服务。
- Provider 通过命名管道查询短时授权状态。
- 增加本地测试工具，手动创建 30 秒一次性授权。
- 授权有效时枚举测试凭据磁贴；无效时枚举零个凭据。
- 用户手动点击磁贴后才提交密码。

验收：

- 无授权时 Provider 完全静默。
- 授权只可消费一次。
- 过期、断开和服务退出均不能提交凭据。
- 系统 PIN/密码仍可用。

### 阶段 3：自动提交

- 仅在 Provider、授权、锁屏会话和测试凭据都有效时，尝试一次自动提交。
- 每个锁屏周期最多一次。
- 失败后不循环提交，不覆盖系统 Provider。

验收：

- VM 锁屏后可以自动解锁测试账户。
- 每个锁屏周期仅提交一次。
- 取消、超时和错误密码保留系统恢复入口。

### 阶段 4：接入 WatchKey 认证

- WatchKey Agent 在已认证后向本机服务提交一次短时授权。
- Credential Provider 不直接接受用户会话发来的密码请求。
- 授权必须绑定：
  - 当前 Windows 用户 SID；
  - 当前交互会话；
  - 当前锁屏周期；
  - 一次性 nonce；
  - 过期时间；
  - 已认证 WatchKey 公钥指纹。

验收：

- 手表未认证或离开时不能解锁。
- 重新进入且认证成功后可自动解锁一次。
- 重放旧授权无效。

### 阶段 5：Windows 11 验收

Windows 10 VM 只用于安全原型。

最终必须在 Windows 11 build 26100 或接近版本上重复：

- Provider 加载。
- 锁屏/解锁。
- 睡眠/唤醒。
- 重启后首次登录。
- 修改密码。
- 卸载与紧急恢复。

## 建议的最终密钥方案

第一版可以用 CurrentUser DPAPI 保存专用测试密码，先把登录链路跑通。

第二版再升级为双因素保管：

- Windows 保存 AES-GCM 加密后的密码。
- AES 密钥由 Windows 临时公钥和手表 Keystore 密钥共同保护。
- 每次解锁生成新 nonce 和临时密钥。
- 手表验证成功后只释放本次解密所需材料。
- 解包后的明文密码只在最小必要时间内存在，并尽快清零。

## 紧急恢复

安装 Provider 前必须实现并验证：

- `Emergency-Remove-WatchKeyProvider.ps1`
- 删除本项目 CLSID/Provider GUID 注册。
- 不依赖项目服务即可执行。
- 不依赖具体系统 PIN Provider GUID。
- 可从安全模式或 WinRE 手工执行等价注册表清理。

## 下一步

1. 确认使用现有 Windows 10 VM 做阶段 1。
2. 在 VM 中创建快照和恢复管理员账户。
3. 检查 VM 内是否有 x64 C++ 编译工具链。
4. 构建只枚举零凭据的 Provider。
5. 完成注册、登录回归和卸载验证。
