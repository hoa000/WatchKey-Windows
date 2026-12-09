import argparse
import asyncio
import csv
import getpass
import io
import json
import os
import re
import statistics
import subprocess
import sys
import time
from collections import deque
from pathlib import Path

from bleak import BleakScanner

from watchkey_vault import (
    RfcommDaemonClient,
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


def cmd_unlock_vm(args, rfcomm_client: RfcommDaemonClient | None = None) -> int:
    t0 = time.perf_counter()
    print("============================================================")
    print(" WatchKey 阶段 4 全链路联调：真实手表解包 DEK -> Win11 VM 自动解锁")
    print("============================================================")
    print(f"保险库路径   : {args.vault}")
    print(f"目标隔离 VM  : {args.vm_ssh_user}@{args.vm_host}")
    print(f"RTT 上限     : {args.max_rtt_ms} ms（0 表示不限）")
    print("\n[1/3] 正在通过 RFCOMM 通道请求手表解包 DEK（若手表开启了确认弹窗，请在手表上点 ✓）……")

    plaintext, rtt_ms = unwrap_secret_with_watch(
        args.vault,
        max_rtt_ms=args.max_rtt_ms,
        rfcomm_client=rfcomm_client,
    )

    try:
        cred = json.loads(bytes(plaintext).decode("utf-8"))
        target_user = cred["username"]
        target_pass = cred["password"]
        t_unwrap_ms = int((time.perf_counter() - t0) * 1000)
        print(
            f"[2/3] 手表在腕/验签/解包 DEK 成功！目标 VM 账户='{target_user}'，"
            f"纯 RFCOMM RTT={rtt_ms} ms（步骤1总耗时={t_unwrap_ms} ms）"
        )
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

        t_total_ms = int((time.perf_counter() - t0) * 1000)
        print(f"\n[完成] 一次性自动解锁授权已送达 win11hao（总耗时={t_total_ms} ms）！请观察 VM 锁屏界面自动解锁回桌面。")
        return 0
    finally:
        _wipe_bytearray(plaintext)


def _is_vm_locked(args) -> bool:
    """只检查 Active Console 会话是否存在 LogonUI.exe，避免误判后台已断开用户的残留 LogonUI。"""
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
        'qwinsta console & tasklist /FI "IMAGENAME eq LogonUI.exe" /FO CSV /NH',
    ]
    try:
        proc = subprocess.run(
            ssh_cmd,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=8,
        )
        out = proc.stdout.decode("utf-8", errors="replace")
        console_session_id = None
        for line in out.splitlines():
            low = line.lower()
            if "console" in low and not line.strip().startswith('"'):
                # 例如: " console   oha   2   活动" 或 " console   1   已连接"
                for tok in line.split():
                    if re.fullmatch(r"\d+", tok):
                        console_session_id = tok
                        break
                if console_session_id is not None:
                    break

        if console_session_id is None:
            return False

        for line in out.splitlines():
            s = line.strip()
            if not s.startswith('"'):
                continue
            for row in csv.reader(io.StringIO(s)):
                if len(row) >= 4 and row[0].lower() == "logonui.exe":
                    if row[3].strip() == console_session_id:
                        return True
        return False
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
    near_count = 0
    far_count = 0
    started_at = time.monotonic()
    last_seen = 0.0
    last_raw = None
    smoothed = None
    next_unlock_try_at = 0.0
    next_lock_check_at = 0.0
    last_print_at = 0.0
    lock_pending_until = None
    last_zone = "INIT"  # NEAR / MID / FAR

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

    rfcomm_client = RfcommDaemonClient()
    if not args.dry_run:
        try:
            await asyncio.to_thread(rfcomm_client.start)
            print("已启动常驻 RFCOMM 客户端（免冷启动 + 靠近预建连）。\n")
        except Exception as exc:
            print(f"[警告] 常驻 RFCOMM 客户端启动失败，将回退单次模式：{exc}\n")
            rfcomm_client = None

    preconnect_task: asyncio.Task | None = None
    scanner = BleakScanner(detection_callback=on_detect)
    await scanner.start()
    try:
        while True:
            now = time.monotonic()
            signal_timed_out = (
                (last_seen == 0.0 and (now - started_at) > args.far_timeout)
                or (last_seen > 0.0 and (now - last_seen) > args.far_timeout)
            )
            is_weak = signal_timed_out or (smoothed is not None and far_count >= 5)
            is_strong = (not signal_timed_out) and (smoothed is not None) and (near_count >= args.near_samples)

            if is_strong:
                zone = "NEAR"
            elif is_weak:
                zone = "FAR"
            else:
                zone = "MID"

            if zone != last_zone:
                print(f"[{time.strftime('%H:%M:%S')}] 信号区间变化：{last_zone} -> {zone}（median={smoothed} dBm）")
                last_zone = zone

            # 只要信号不再过弱，立刻取消待执行的自动锁屏
            if not is_weak and lock_pending_until is not None:
                lock_pending_until = None
                print(f"[{time.strftime('%H:%M:%S')}] 信号恢复（median={smoothed} dBm），已取消待执行的自动锁屏")

            # 靠近趋势预建连：出现第 1 个近距样本时提前在后台建好 RFCOMM 通道
            if (
                rfcomm_client is not None
                and not args.dry_run
                and not signal_timed_out
                and near_count >= 1
                and now >= next_unlock_try_at
                and (preconnect_task is None or preconnect_task.done())
            ):
                preconnect_task = asyncio.create_task(asyncio.to_thread(rfcomm_client.preconnect))

            if now - last_print_at >= 1.0:
                last_print_at = now
                age = f"{now - last_seen:.1f}s" if last_seen > 0 else "never"
                print(
                    f"[{time.strftime('%H:%M:%S')}] zone={zone:<4} "
                    f"raw={last_raw} dBm  median={smoothed} dBm  last_seen={age}"
                )

            # 规则 1：信号过弱 -> 若电脑当前已解锁，则宽限后锁屏；若已锁屏则不操作
            if is_weak and not args.disable_auto_lock:
                if lock_pending_until is None and now >= next_lock_check_at:
                    if args.dry_run:
                        lock_pending_until = now + args.lock_grace
                        print(f"[{time.strftime('%H:%M:%S')}] [DRY-RUN] 信号过弱，{args.lock_grace}s 后将触发自动锁屏")
                    else:
                        vm_locked = await asyncio.to_thread(_is_vm_locked, args)
                        if not vm_locked:
                            lock_pending_until = now + args.lock_grace
                            print(f"[{time.strftime('%H:%M:%S')}] 电脑当前已解锁且信号过弱，{args.lock_grace}s 后自动锁屏…")
                        else:
                            next_lock_check_at = now + 5.0
                elif lock_pending_until is not None and now >= lock_pending_until:
                    lock_pending_until = None
                    if args.dry_run:
                        next_lock_check_at = now + 5.0
                        print(f"[{time.strftime('%H:%M:%S')}] [DRY-RUN] 宽限已到，执行自动锁屏")
                    else:
                        vm_locked = await asyncio.to_thread(_is_vm_locked, args)
                        if not vm_locked:
                            print(f"[{time.strftime('%H:%M:%S')}] 宽限已到，正在自动锁定 win11hao…")
                            ok = await asyncio.to_thread(_lock_vm_session, args)
                            print(f"[{time.strftime('%H:%M:%S')}] win11hao 自动锁屏结果：{'已锁屏' if ok else '未找到活动会话或锁屏失败'}")
                        next_lock_check_at = time.monotonic() + 5.0

            # 规则 2：信号强 -> 若电脑当前已锁屏，则解锁；若已解锁则不操作
            elif is_strong and now >= next_unlock_try_at:
                if args.dry_run:
                    next_unlock_try_at = now + args.cooldown
                    print(f"[{time.strftime('%H:%M:%S')}] [DRY-RUN] 信号强，满足解锁条件（未实际解锁）")
                else:
                    vm_locked = await asyncio.to_thread(_is_vm_locked, args)
                    if not vm_locked:
                        next_unlock_try_at = time.monotonic() + 5.0
                        if rfcomm_client is not None:
                            await asyncio.to_thread(rfcomm_client.close_preconnected)
                    else:
                        print(f"[{time.strftime('%H:%M:%S')}] 检测到 win11hao 已锁屏且信号强，正在通过 RFCOMM 极速解包 DEK -> 自动解锁…")
                        try:
                            rc = await asyncio.to_thread(cmd_unlock_vm, args, rfcomm_client)
                            if rc != 0:
                                next_unlock_try_at = time.monotonic() + args.retry_cooldown
                                print(f"[{time.strftime('%H:%M:%S')}] 本轮解锁未完成（rc={rc}），{args.retry_cooldown}s 后若仍在近距将自动重试")
                            else:
                                next_unlock_try_at = time.monotonic() + args.cooldown
                        except Exception as exc:
                            next_unlock_try_at = time.monotonic() + args.retry_cooldown
                            print(f"[{time.strftime('%H:%M:%S')}] 本轮解锁异常：{exc}（{args.retry_cooldown}s 后若仍在近距将自动重试）")

            await asyncio.sleep(0.25)
    finally:
        await scanner.stop()
        if rfcomm_client is not None:
            rfcomm_client.close()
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
    p_daemon.add_argument("--cooldown", type=float, default=20.0, help="解锁成功后的冷却秒数，默认 20")
    p_daemon.add_argument("--retry-cooldown", type=float, default=3.0, help="解锁失败/离腕门禁拒绝后的快速重试间隔秒数，默认 3")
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
