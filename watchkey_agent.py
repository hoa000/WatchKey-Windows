import argparse
import asyncio
import ctypes
import json
import logging
import logging.handlers
import os
import secrets
import statistics
import time
from collections import deque
from datetime import datetime
from pathlib import Path

from bleak import BleakScanner

from watchkey_vault import (
    RfcommDaemonClient,
    calculate_fingerprint,
    load_registered_public_key,
    request_auth_signature_rfcomm,
    verify_signature,
)


WATCH_SERVICE_UUID = "7d2a0001-8f3b-4c91-a2d0-123456789abc"
AUTH_SIGNING_DOMAIN = b"WatchKey authentication v1\x00"
NONCE_SIZE = 16

STATE_FAR = "FAR"
STATE_NEAR_UNAUTHENTICATED = "NEAR_UNAUTHENTICATED"
STATE_AUTHENTICATED = "AUTHENTICATED"


class WatchKeyAgent:
    def __init__(
        self,
        public_key,
        fingerprint: str,
        near_rssi: int,
        far_rssi: int,
        near_samples: int,
        far_samples: int,
        auth_retry_seconds: float,
        reauthenticate_seconds: float,
        far_timeout_seconds: float,
        auto_lock: bool,
        lock_grace_seconds: float,
        lock_dry_run: bool,
        max_rtt_ms: int = 0
    ):
        self.public_key = public_key
        self.fingerprint = fingerprint
        self.near_rssi = near_rssi
        self.far_rssi = far_rssi
        self.near_samples_required = near_samples
        self.far_samples_required = far_samples
        self.auth_retry_seconds = auth_retry_seconds
        self.reauthenticate_seconds = reauthenticate_seconds
        self.far_timeout_seconds = far_timeout_seconds
        self.auto_lock = auto_lock
        self.lock_grace_seconds = lock_grace_seconds
        self.lock_dry_run = lock_dry_run
        self.max_rtt_ms = max_rtt_ms

        local_app_data = Path(
            os.environ.get("LOCALAPPDATA", str(Path.home()))
        )
        self.runtime_dir = local_app_data / "WatchKey"
        self.runtime_dir.mkdir(parents=True, exist_ok=True)
        self.status_file = self.runtime_dir / "agent-status.json"

        self.state = STATE_FAR
        self.rssi_samples = deque(maxlen=5)
        self.near_sample_count = 0
        self.far_sample_count = 0

        self.last_seen_monotonic = 0.0
        self.last_seen_at = None
        self.last_address = None
        self.last_rssi = None
        self.smoothed_rssi = None
        self.last_auth_attempt_monotonic = 0.0
        self.last_status_write_monotonic = 0.0
        self.last_auth_at = None
        self.last_gatt_rtt_ms = None
        self.last_error = None
        self.has_authenticated = False
        self.lock_pending_until = None
        self.last_lock_at = None
        self.last_lock_result = None

        self.auth_lock = asyncio.Lock()
        self.stop_event = asyncio.Event()
        self.agent_running = False
        self.rfcomm_client: RfcommDaemonClient | None = None

    def detection_callback(self, device, advertisement):
        service_uuids = {
            value.lower()
            for value in (advertisement.service_uuids or [])
        }

        if WATCH_SERVICE_UUID.lower() not in service_uuids:
            return

        rssi = advertisement.rssi
        self.last_seen_monotonic = time.monotonic()
        self.last_seen_at = datetime.now().astimezone().isoformat()
        self.last_address = device.address
        self.last_rssi = rssi

        if rssi is not None:
            self.rssi_samples.append(rssi)
            self.smoothed_rssi = round(
                statistics.median(self.rssi_samples),
                1
            )

            if self.smoothed_rssi >= self.near_rssi:
                self.near_sample_count += 1
                self.far_sample_count = 0
            else:
                self.near_sample_count = 0

            if self.smoothed_rssi <= self.far_rssi:
                self.far_sample_count += 1
            else:
                self.far_sample_count = 0

    def transition(
        self,
        new_state: str,
        reason: str,
        allow_auto_lock: bool = True
    ):
        if new_state == STATE_AUTHENTICATED:
            self.has_authenticated = True
            self.lock_pending_until = None

        if new_state in (
            STATE_NEAR_UNAUTHENTICATED,
            STATE_AUTHENTICATED
        ):
            self.lock_pending_until = None

        if self.state == new_state:
            return

        old_state = self.state
        self.state = new_state

        if new_state == STATE_FAR:
            self.near_sample_count = 0

            if (
                allow_auto_lock and
                self.auto_lock and
                self.has_authenticated
            ):
                self.lock_pending_until = (
                    time.monotonic() +
                    self.lock_grace_seconds
                )

        logging.info(
            "状态变化：%s -> %s（%s）",
            old_state,
            new_state,
            reason
        )
        self.write_status()

    def write_status(self):
        payload = {
            "updated_at": datetime.now().astimezone().isoformat(),
            "agent_running": self.agent_running,
            "state": self.state,
            "fingerprint": self.fingerprint,
            "device_address": self.last_address,
            "last_seen_at": self.last_seen_at,
            "last_auth_at": self.last_auth_at,
            "last_gatt_rtt_ms": self.last_gatt_rtt_ms,
            "raw_rssi": self.last_rssi,
            "smoothed_rssi": self.smoothed_rssi,
            "last_error": self.last_error,
            "auto_lock": self.auto_lock,
            "lock_dry_run": self.lock_dry_run,
            "lock_pending": self.lock_pending_until is not None,
            "lock_grace_remaining_seconds": (
                round(
                    max(
                        0.0,
                        self.lock_pending_until - time.monotonic()
                    ),
                        1
                    )
                if self.lock_pending_until is not None
                else None
            ),
            "last_lock_at": self.last_lock_at,
            "last_lock_result": self.last_lock_result,
        }

        temporary_file = self.status_file.with_suffix(".tmp")
        temporary_file.write_text(
            json.dumps(
                payload,
                ensure_ascii=False,
                indent=2
            ),
            encoding="utf-8"
        )
        try:
            os.replace(temporary_file, self.status_file)
        except PermissionError:
            try:
                temporary_file.unlink(missing_ok=True)
            except OSError:
                pass
            return

        self.last_status_write_monotonic = time.monotonic()

    def maybe_write_status(self):
        if (
            time.monotonic() -
            self.last_status_write_monotonic >= 1.0
        ):
            self.write_status()

    async def authenticate(self, reason: str) -> bool:
        async with self.auth_lock:
            self.last_auth_attempt_monotonic = time.monotonic()
            nonce = secrets.token_bytes(NONCE_SIZE)
            signing_data = AUTH_SIGNING_DOMAIN + nonce

            logging.info("开始认证（%s）", reason)

            try:
                signature, gatt_rtt_ms = await asyncio.to_thread(
                    request_auth_signature_rfcomm,
                    nonce,
                    self.max_rtt_ms if self.max_rtt_ms > 0 else None,
                    self.rfcomm_client
                )
            except Exception as error:
                self.last_error = (
                    f"{type(error).__name__}: {error}"
                )
                logging.error("认证请求失败：%s", self.last_error)
                self.last_auth_at = None
                self.transition(
                    STATE_NEAR_UNAUTHENTICATED,
                    "认证请求失败"
                )
                self.write_status()
                return False

            if not verify_signature(
                self.public_key,
                signature,
                signing_data
            ):
                self.last_error = "签名验证失败"
                logging.error(
                    "认证失败：签名验证未通过，长度=%d",
                    len(signature)
                )
                self.last_auth_at = None
                self.transition(
                    STATE_NEAR_UNAUTHENTICATED,
                    "签名验证失败"
                )
                self.write_status()
                return False

            self.last_error = None
            self.last_gatt_rtt_ms = gatt_rtt_ms
            self.last_auth_at = (
                datetime.now().astimezone().isoformat()
            )
            logging.info(
                "认证成功，签名长度=%d，纯 RFCOMM RTT=%s ms",
                len(signature),
                gatt_rtt_ms
            )
            self.transition(
                STATE_AUTHENTICATED,
                "挑战响应验证成功"
            )
            self.write_status()
            return True

    def process_pending_lock(self):
        if self.lock_pending_until is None:
            return

        if time.monotonic() < self.lock_pending_until:
            return

        self.lock_pending_until = None
        self.has_authenticated = False
        self.last_lock_at = (
            datetime.now().astimezone().isoformat()
        )

        if self.lock_dry_run:
            self.last_lock_result = "dry-run"
            logging.info("锁屏 dry-run：满足自动锁屏条件")
            self.write_status()
            return

        try:
            locked = bool(ctypes.windll.user32.LockWorkStation())
        except Exception as error:
            self.last_lock_result = (
                f"{type(error).__name__}: {error}"
            )
            logging.error("自动锁屏失败：%s", self.last_lock_result)
            self.write_status()
            return

        if locked:
            self.last_lock_result = "locked"
            logging.info("自动锁屏已触发")
        else:
            self.last_lock_result = "LockWorkStation returned false"
            logging.error(self.last_lock_result)

        self.write_status()

    async def tick(self):
        now = time.monotonic()
        self.maybe_write_status()

        self.process_pending_lock()

        if (
            self.last_seen_monotonic == 0.0 or
            now - self.last_seen_monotonic >
            self.far_timeout_seconds
        ):
            self.transition(STATE_FAR, "手表广播超时")
            return

        smoothed = self.smoothed_rssi

        if smoothed is None:
            return

        if (
            self.state == STATE_FAR and
            self.near_sample_count >= self.near_samples_required
        ):
            self.transition(
                STATE_NEAR_UNAUTHENTICATED,
                "进入近距离阈值"
            )

        if (
            self.state != STATE_FAR and
            self.far_sample_count >= self.far_samples_required
        ):
            self.transition(STATE_FAR, "低于远距离阈值")
            return

        if self.state == STATE_NEAR_UNAUTHENTICATED:
            elapsed = now - self.last_auth_attempt_monotonic

            if elapsed >= self.auth_retry_seconds:
                await self.authenticate("靠近认证")

        elif self.state == STATE_AUTHENTICATED:
            if self.last_auth_at is None:
                self.transition(
                    STATE_NEAR_UNAUTHENTICATED,
                    "认证状态缺失"
                )
                return

            auth_time = datetime.fromisoformat(
                self.last_auth_at
            ).timestamp()
            elapsed = time.time() - auth_time

            if elapsed >= self.reauthenticate_seconds:
                await self.authenticate("周期重认证")

    async def run(self, duration_seconds: float):
        self.agent_running = True
        self.write_status()

        logging.info(
            "Agent 启动（RFCOMM 模式），状态文件：%s",
            self.status_file
        )

        self.rfcomm_client = RfcommDaemonClient()
        try:
            await asyncio.to_thread(self.rfcomm_client.start)
        except Exception as error:
            logging.warning("常驻 RFCOMM 客户端启动失败，将回退单次模式：%s", error)
            self.rfcomm_client = None

        scanner = BleakScanner(
            detection_callback=self.detection_callback
        )
        await scanner.start()
        started_at = time.monotonic()

        try:
            while not self.stop_event.is_set():
                if (
                    duration_seconds > 0 and
                    time.monotonic() - started_at >= duration_seconds
                ):
                    break

                await self.tick()
                await asyncio.sleep(0.5)
        finally:
            await scanner.stop()
            if self.rfcomm_client is not None:
                self.rfcomm_client.close()
                self.rfcomm_client = None
            self.agent_running = False
            self.transition(
                STATE_FAR,
                "Agent 停止",
                allow_auto_lock=False
            )
            self.write_status()
            logging.info("Agent 已停止")


def configure_logging(debug: bool):
    local_app_data = Path(
        os.environ.get("LOCALAPPDATA", str(Path.home()))
    )
    log_dir = local_app_data / "WatchKey"
    log_dir.mkdir(parents=True, exist_ok=True)
    log_file = log_dir / "agent.log"

    formatter = logging.Formatter(
        "%(asctime)s [%(levelname)s] %(message)s"
    )

    file_handler = logging.handlers.RotatingFileHandler(
        log_file,
        maxBytes=1_000_000,
        backupCount=3,
        encoding="utf-8"
    )
    file_handler.setFormatter(formatter)

    console_handler = logging.StreamHandler()
    console_handler.setFormatter(formatter)

    logging.basicConfig(
        level=logging.DEBUG if debug else logging.INFO,
        handlers=[file_handler, console_handler]
    )


async def async_main(args) -> int:
    registered_key, public_key = load_registered_public_key()
    fingerprint = calculate_fingerprint(registered_key)

    agent = WatchKeyAgent(
        public_key=public_key,
        fingerprint=fingerprint,
        near_rssi=args.near_rssi,
        far_rssi=args.far_rssi,
        near_samples=args.near_samples,
        far_samples=args.far_samples,
        auth_retry_seconds=args.auth_retry_seconds,
        reauthenticate_seconds=args.reauthenticate_seconds,
        far_timeout_seconds=args.far_timeout_seconds,
        auto_lock=not args.disable_auto_lock,
        lock_grace_seconds=args.lock_grace_seconds,
        lock_dry_run=args.lock_dry_run,
        max_rtt_ms=args.max_rtt_ms
    )

    await agent.run(args.duration)
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(
        description="WatchKey 常驻 BLE 身份认证 Agent"
    )
    parser.add_argument("--near-rssi", type=int, default=-65)
    parser.add_argument("--far-rssi", type=int, default=-75)
    parser.add_argument("--near-samples", type=int, default=3)
    parser.add_argument("--far-samples", type=int, default=5)
    parser.add_argument("--auth-retry-seconds", type=float, default=10)
    parser.add_argument("--reauthenticate-seconds", type=float, default=60)
    parser.add_argument("--far-timeout-seconds", type=float, default=15)
    parser.add_argument("--lock-grace-seconds", type=float, default=15)
    parser.add_argument("--disable-auto-lock", action="store_true")
    parser.add_argument("--lock-dry-run", action="store_true")
    parser.add_argument("--max-rtt-ms", type=int, default=0)
    parser.add_argument(
        "--duration",
        type=float,
        default=0,
        help="运行秒数；0 表示持续运行"
    )
    parser.add_argument("--debug", action="store_true")
    args = parser.parse_args()

    if args.lock_grace_seconds < 0:
        parser.error("--lock-grace-seconds must be >= 0")

    configure_logging(args.debug)

    try:
        return asyncio.run(async_main(args))
    except KeyboardInterrupt:
        return 0
    except Exception as error:
        logging.exception(
            "Agent 启动失败：%s: %s",
            type(error).__name__,
            error
        )
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
