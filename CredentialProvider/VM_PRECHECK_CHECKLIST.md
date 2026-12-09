# WatchKey Credential Provider VM 人工前置检查清单

> **强制隔离红线**：严禁在当前日常宿主机（`DESKTOP-I2MTS6J`）上注册或测试任何 Credential Provider；严禁过滤或包装系统自带 PIN/密码 Provider。

本清单支持两条虚拟机准备路径：**方案 A（推荐，全新 Windows 11 x64 VM，对齐宿主机 build 26100）** 与 **方案 B（复用现有 Windows 10 x64 VM）**。所有涉及 VMware Workstation GUI 的步骤均需人工完成并确认后，再进入 VM 内编译与注册测试。

---

## 一、人工在 VMware Workstation GUI 执行的步骤（需手动完成）

### 方案 A（推荐）：新建 Windows 11 x64 隔离测试机
- [ ] **A1. 创建虚拟机**：在 VMware Workstation 26.0.1 中新建 Windows 11 x64 虚拟机（建议配置：4 vCPU、8 GiB RAM、60 GiB NVMe 盘、UEFI + 虚拟 TPM，关闭宿主机共享文件夹自动写入，或仅在拷贝构建产物时临时启用只读共享）。
- [ ] **A2. 使用本地账户完成 OOBE**：断网或使用本地账户完成安装，避免绑定个人微软主账号。
- [ ] **A3. 创建双隔离测试账户**（管理员 PowerShell）：
  - 专用普通测试账户（如 `wktest`，标准用户，设置仅用于 VM 的测试密码）。
  - 独立恢复管理员账户（如 `wkadmin`，加入 `Administrators` 组，设置独立已知密码）。
  - 确认两账户均可通过系统默认密码/PIN 登录、锁屏（`Win+L`）与解锁。
- [ ] **A4. 安装 x64 C++ 编译工具链**（因宿主机当前未安装 MSVC）：
  - 在 VM 内安装 **Visual Studio 2022 Build Tools**（勾选 *Desktop development with C++*，含 `MSVC v143 x64 build tools` 与 `Windows 11 SDK`）以及 CMake（可选，亦支持直接使用 `Build-Provider.ps1` 调用 `cl.exe`）。
- [ ] **A5. 关机创建干净基线快照**：
  - 完整关闭 VM（非挂起）。
  - 在 VMware GUI 中创建快照，命名建议：`WatchKey-CP-Win11-Baseline-2026-12-08`。
  - 验证可正常重启进入登录界面，且能恢复快照。

### 方案 B（备选）：复用现有 Windows 10 Pro VM
- 目标 VM：`D:\xvniji VMware\WIN xnj\Windows 10 x64\Windows 10 x64.vmx`（Windows 10 Pro build 19045）。
- [ ] **B1.** 在 VMware GUI 中确认 VM 已关机，创建新快照：`WatchKey-CP-Win10-Baseline-2026-12-08`。
- [ ] **B2.** 启动 VM，创建专用普通测试账户（`wktest`）与独立恢复管理员账户（`wkadmin`），验证均可登录与锁屏解锁。
- [ ] **B3.** 安装 Visual Studio Build Tools（C++ x64 工具链 + Windows SDK）。
- [ ] **B4.** 再次关机创建带编译环境的快照：`WatchKey-CP-Win10-Toolchain-Ready`。

---

## 二、进入阶段 1（零凭据空 Provider）测试前核对项

在 VM 内运行任何注册脚本前，请逐项确认：
- [ ] 当前操作环境确认是 **VM 内部**，而非宿主机 `DESKTOP-I2MTS6J`。
- [ ] 已存在可一键回滚的 VMware 新快照。
- [ ] 独立恢复管理员账户 `wkadmin` 已实测登录成功。
- [ ] 已将 `CredentialProvider/` 目录（含 `Emergency-Remove-WatchKeyProvider.ps1`）拷贝至 VM 本地目录（如 `C:\WatchKeyTest\CredentialProvider`）。
- [ ] 已在 VM 内使用 x64 Developer PowerShell 编译出 `WatchKeyZeroProvider.dll`，并核对 SHA-256。

---

## 三、阶段 1（零凭据空 Provider）验收标准

1. 执行 `Scripts\Register-WatchKeyProvider.ps1 -ConfirmVmEnvironment` 注册 COM CLSID 与 Credential Provider GUID。
2. 按 `Win+L` 锁屏，再重启 VM：
   - 系统自带密码/PIN 磁贴外观与功能**完全不变**；
   - `wktest` 与 `wkadmin` 均可正常登录与解锁；
   - LogonUI 无崩溃、无黑屏、无额外异常磁贴（因 `GetCredentialCount` 恒返回 `0`）。
3. 执行 `Scripts\Unregister-WatchKeyProvider.ps1` 或 `Scripts\Emergency-Remove-WatchKeyProvider.ps1`，确认注册表键值已彻底清除且重启后登录正常。
