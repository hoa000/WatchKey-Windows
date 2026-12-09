import argparse
import asyncio
import getpass
import json
import os
import statistics
import subprocess
import sys
import time
from collections import deque
from pathlib import Path

from bleak import BleakScanner

from watchkey_vault import (
    _wipe_bytearray,
    seal_secret,
    unwrap_secret_with_watch,
)

WATCH_SERVICE_UUID = "7d2a0001-8f3b-4c91-a2d0-123456789abc"


def _default_vm_vault_path() -> Path:
    local_app_data = Path(os.environ.get("LOCALAPPDATA", str(Path.home())))
    d = local_app_data / "WatchKey"
    d.mkdir(parents=True, exist_ok=True)
    return d / "vm_vault.bin"


def cmd_seal_vm_cred(args) -> int:
    print(f"正在为隔离 VM 测试账户 '{args.vm_test_user}' 创建手表信封加密保险库（明文不落盘）")
    password = getpass.getpass(f"请输入 VM 测试账户 '{args.vm_test_user}' 的密码（不回显）: ")
    if not password:
        print("[错误] 密码不能为空")
        return 2

    payload = bytearray(
        json.dumps(
            {"username": args.vm_test_user, "password": password},
            separators=(",", ":"),
        ).encode("utf-8")
    )
    try:
        seal_secret(bytes(payload), args.vault)
    finally:
        _wipe_bytearray(payload)
    return 0


def cmd_unlock_vm(args) -> int:
    print("============================================================")
    print(" WatchKey 阶段 4 全链路联调：真实手表解包 DEK -> Win11 VM 自动解锁")
    print("============================================================")
    print(f"保险库路径   : {args.vault}")
    print(f"目标隔离 VM  : {args.vm_ssh_user}@{args.vm_host}")
    print(f"RTT 上限     : {args.max_rtt_ms} ms（0 表示不限）")
    print("\n[1/3] 正在通过反向 BLE 通道请求手表解包 DEK（若手表开启了确认弹窗，请在手表上点 ✓）……")

    plaintext, rtt_ms = unwrap_secret_with_watch(
        args.vault,
        max_rtt_ms=args.max_rtt_ms,
    )

    try:
        cred = json.loads(bytes(plaintext).decode("utf-8"))
        target_user = cred["username"]
        target_pass = cred["password"]
        print(f"[2/3] 手表在腕/验签/解包 DEK 成功！目标 VM 账户='{target_user}'，纯 GATT RTT={rtt_ms} ms")
        print("[3/3] 正在通过加密 SSH 通道向 win11hao WatchKeyMockAuth 发放 30 秒一次性自动解锁授权……")

        ssh_cmd = [
            "ssh",
            "-i",
            str(args.ssh_key),
            "-o",
            "StrictHostKeyChecking=accept-new",
            "-o",
            "BatchMode=yes",
            "-o",
            "ConnectTimeout=8",
            f"{args.vm_ssh_user}@{args.vm_host}",
            f'"C:\\Program Files\\WatchKey\\WatchKeyGrantTool.exe" {target_user} 30 --auto',
        ]

        # 通过 stdin 传入密码（绝不出现在命令行参数或日志中）
        proc = subprocess.run(
            ssh_cmd,
            input=(target_pass + "\n").encode("utf-8"),
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=20,
        )
        out_text = proc.stdout.decode("utf-8", errors="replace").strip()
        err_text = proc.stderr.decode("utf-8", errors="replace").strip()
        if out_text:
            print(out_text)
        if proc.returncode != 0:
            if err_text:
                print(f"[错误] VM 授权失败：{err_text}", file=sys.stderr)
            return proc.returncode

        print("\n[完成] 一次性自动解锁授权已送达 win11hao！请观察 VM 锁屏界面自动解锁回桌面。")
        return 0
    finally:
        _wipe_bytearray(plaintext)


def _is_vm_locked(args) -> bool:
    ssh_cmd = [
        "ssh",
        "-i",
        str(args.ssh_key),
        "-o",
        "StrictHostKeyChecking=accept-new",
        "-o",
        "BatchMode=yes",
        "-o",
        "ConnectTimeout=5",
        f"{args.vm_ssh_user}@{args.vm_host}",
        'tasklist /FI "IMAGENAME eq LogonUI.exe" /NH',
    ]
    try:
        proc = subprocess.run(
            ssh_cmd,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=8,
        )
        out = proc.stdout.decode("utf-8", errors="replace")
        return "LogonUI.exe" in out
    except Exception:
        return False


def _lock_vm_session(args) -> bool:
    # 使用 BUILTIN\Users 交互组计划任务在当前任意已登录用户（hoa 或 oha）桌面执行
    # rundll32.exe user32.dll,LockWorkStation，避免 tsdiscon 导致 VMware 黑屏。
    ps_script = (
        "$a = New-ScheduledTaskAction -Execute 'rundll32.exe' -Argument 'user32.dll,LockWorkStation'; "
        "$p = New-ScheduledTaskPrincipal -GroupId 'BUILTIN\\Users' -RunLevel Limited; "
        "Register-ScheduledTask -TaskName 'WatchKeyVmLock' -Action $a -Principal $p -Force | Out-Null; "
        "Start-ScheduledTask -TaskName 'WatchKeyVmLock'; "
        "Start-Sleep -Milliseconds 800; "
        "Unregister-ScheduledTask -TaskName 'WatchKeyVmLock' -Confirm:$false -ErrorAction SilentlyContinue"
    )
    ssh_cmd = [
        "ssh",
        "-i",
        str(args.ssh_key),
        "-o",
        "StrictHostKeyChecking=accept-new",
        "-o",
        "BatchMode=yes",
        "-o",
        "ConnectTimeout=8",
        f"{args.vm_ssh_user}@{args.vm_host}",
        f'powershell -NoProfile -Command "{ps_script}"',
    ]
    proc = subprocess.run(
        ssh_cmd,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=15,
    )
    return proc.returncode == 0


async def _run_watch_daemon(args) -> int:
    print("============================================================")
    print(" WatchKey 阶段 4 常驻联调守护（实时 RSSI + 离开自动锁屏 + 靠近自动解锁 VM）")
    print("============================================================")
    print(f"目标隔离 VM  : {args.vm_ssh_user}@{args.vm_host}")
    print(f"近距解锁阈值 : smoothed_rssi >= {args.near_rssi} dBm（连续 {args.near_samples} 样本）")
    print(f"远距离开阈值 : smoothed_rssi <= {args.far_rssi} dBm 或广播消失 > {args.far_timeout}s")
    print(f"自动锁屏 VM  : {not args.disable_auto_lock}（离开宽限 {args.lock_grace}s） | Dry-Run: {args.dry_run}")
    print("按 Ctrl+C 停止。\n")

    rssi_window = deque(maxlen=5)
    state = "FAR"
    near_count = 0
    far_count = 0
    last_seen = 0.0
    last_raw = None
    smoothed = None
    last_unlock_at = 0.0
    last_print_at = 0.0
    armed = True  # FAR -> NEAR 触发一次后置为 False，需离开进入 FAR 后重新武装
    has_been_near = False
    lock_pending_until = None

    def on_detect(_device, adv):
        nonlocal last_seen, last_raw, smoothed, near_count, far_count
        uuids = {u.lower() for u in (adv.service_uuids or [])}
        if WATCH_SERVICE_UUID not in uuids:
            return
        last_seen = time.monotonic()
        last_raw = adv.rssi
        if adv.rssi is not None:
            rssi_window.append(adv.rssi)
            smoothed = round(statistics.median(rssi_window), 1)
            if smoothed >= args.near_rssi:
                near_count += 1
                far_count = 0
            elif smoothed <= args.far_rssi:
                far_count += 1
                near_count = 0
            else:
                near_count = 0
                far_count = 0

    scanner = BleakScanner(detection_callback=on_detect)
    await scanner.start()
    try:
        while True:
            now = time.monotonic()
            if last_seen == 0.0 or (now - last_seen) > args.far_timeout:
                if state != "FAR":
                    state = "FAR"
                    armed = True
                    near_count = 0
                    if has_been_near and not args.disable_auto_lock:
                        lock_pending_until = now + args.lock_grace
                    print(f"[{time.strftime('%H:%M:%S')}] 状态变化 -> FAR（广播超时，已重新武装等待下次靠近）")
            elif smoothed is not None:
                if state != "FAR" and far_count >= 5:
                    state = "FAR"
                    armed = True
                    near_count = 0
                    if has_been_near and not args.disable_auto_lock:
                        lock_pending_until = now + args.lock_grace
                    print(f"[{time.strftime('%H:%M:%S')}] 状态变化 -> FAR（RSSI={smoothed} dBm，已重新武装）")
                elif state == "FAR" and near_count >= args.near_samples:
                    state = "NEAR"
                    has_been_near = True
                    lock_pending_until = None
                    print(f"[{time.strftime('%H:%M:%S')}] 状态变化 -> NEAR（RSSI={smoothed} dBm）")

            if lock_pending_until is not None and now >= lock_pending_until:
                lock_pending_until = None
                if args.dry_run:
                    print(f"[{time.strftime('%H:%M:%S')}] [DRY-RUN] 满足离开自动锁屏 VM 条件")
                else:
                    print(f"[{time.strftime('%H:%M:%S')}] 离开宽限已到，正在自动锁定 win11hao…")
                    ok = await asyncio.to_thread(_lock_vm_session, args)
                    print(f"[{time.strftime('%H:%M:%S')}] win11hao 自动锁屏结果：{'已锁屏' if ok else '未找到活动会话或锁屏失败'}")

            if now - last_print_at >= 1.0:
                last_print_at = now
                age = f"{now - last_seen:.1f}s" if last_seen > 0 else "never"
                print(
                    f"[{time.strftime('%H:%M:%S')}] state={state:<4} armed={str(armed):<5} "
                    f"raw={last_raw} dBm  median={smoothed} dBm  last_seen={age}"
                )

            if state == "NEAR" and armed and (now - last_unlock_at) >= args.cooldown:
                armed = False
                last_unlock_at = now
                if args.dry_run:
                    print(f"[{time.strftime('%H:%M:%S')}] [DRY-RUN] 满足靠近解锁条件（未实际解锁）")
                else:
                    vm_locked = await asyncio.to_thread(_is_vm_locked, args)
                    if not vm_locked:
                        print(f"[{time.strftime('%H:%M:%S')}] win11hao 当前未锁屏，跳过解锁请求（不打扰手表）")
                        continue
                    print(f"[{time.strftime('%H:%M:%S')}] 检测到 win11hao 已锁屏，触发手表解包 DEK -> 自动解锁（暂止 PC 扫描）…")
                    await scanner.stop()
                    try:
                        rc = await asyncio.to_thread(cmd_unlock_vm, args)
                        if rc != 0:
                            armed = True
                            print(f"[{time.strftime('%H:%M:%S')}] 本轮解锁未完成（rc={rc}），冷却 {args.cooldown}s 后若仍在近距将自动重试")
                    except Exception as exc:
                        armed = True
                        print(f"[{time.strftime('%H:%M:%S')}] 本轮解锁异常：{exc}（冷却 {args.cooldown}s 后若仍在近距将自动重试）")
                    finally:
                        await scanner.start()

            await asyncio.sleep(0.5)
    finally:
        await scanner.stop()
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(
        description="WatchKey 阶段 4 联调工具：真实手表解包 DEK -> Win11 VM Credential Provider 自动解锁"
    )
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_seal = sub.add_parser("seal-vm-cred", help="封装 VM 测试账户凭据到 vm_vault.bin")
    p_seal.add_argument("--vm-test-user", required=True, help="VM 内的测试用户名（如 oha 或 hoa）")
    p_seal.add_argument("--vault", type=Path, default=_default_vm_vault_path())

    p_unlock = sub.add_parser("unlock-vm", help="由真实手表解包 DEK 并触发 Win11 VM 自动解锁")
    p_unlock.add_argument("--vault", type=Path, default=_default_vm_vault_path())
    p_unlock.add_argument("--vm-host", default="192.168.142.130")
    p_unlock.add_argument("--vm-ssh-user", default="hoa")
    p_unlock.add_argument(
        "--ssh-key",
        type=Path,
        default=Path.home() / ".ssh" / "watchkey_vm_ed25519",
    )
    p_unlock.add_argument(
        "--max-rtt-ms",
        type=int,
        default=15000,
        help="纯 GATT RTT 上限（ms）；关闭确认弹窗时建议 1000，开启弹窗时建议 15000",
    )

    p_daemon = sub.add_parser("watch-daemon", help="常驻监听手表 RSSI（支持实时调参 + 离开再靠近自动解锁 VM）")
    p_daemon.add_argument("--vault", type=Path, default=_default_vm_vault_path())
    p_daemon.add_argument("--vm-host", default="192.168.142.130")
    p_daemon.add_argument("--vm-ssh-user", default="hoa")
    p_daemon.add_argument(
        "--ssh-key",
        type=Path,
        default=Path.home() / ".ssh" / "watchkey_vm_ed25519",
    )
    p_daemon.add_argument("--near-rssi", type=int, default=-60, help="进入近距触发阈值（dBm），默认 -60")
    p_daemon.add_argument("--far-rssi", type=int, default=-75, help="判定离开重新武装阈值（dBm），默认 -75")
    p_daemon.add_argument("--near-samples", type=int, default=2, help="连续近距样本数，默认 2")
    p_daemon.add_argument("--far-timeout", type=float, default=12.0, help="广播消失判定离开秒数，默认 12")
    p_daemon.add_argument("--cooldown", type=float, default=20.0, help="两次解锁尝试最小间隔秒数，默认 20")
    p_daemon.add_argument("--lock-grace", type=float, default=5.0, help="进入 FAR 后自动锁定 VM 的宽限秒数，默认 5")
    p_daemon.add_argument("--disable-auto-lock", action="store_true", help="禁用离开自动锁定 VM")
    p_daemon.add_argument("--max-rtt-ms", type=int, default=15000)
    p_daemon.add_argument("--dry-run", action="store_true", help="仅实时打印 RSSI 与状态切换，用于校准阈值")

    args = parser.parse_args()
    if args.cmd == "seal-vm-cred":
        return cmd_seal_vm_cred(args)
    if args.cmd == "unlock-vm":
        return cmd_unlock_vm(args)
    if args.cmd == "watch-daemon":
        try:
            return asyncio.run(_run_watch_daemon(args))
        except KeyboardInterrupt:
            print("\n已停止常驻联调守护。")
            return 0
    return 2


if __name__ == "__main__":
    raise SystemExit(main())
