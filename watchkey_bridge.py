import base64
import hashlib
import os
import socket
import subprocess
import time
from pathlib import Path
from typing import Optional, Tuple

from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec


BRIDGE_HOST = "127.0.0.1"
BRIDGE_PORT = 47831
BRIDGE_TIMEOUT = 70
BRIDGE_PACKAGE_FAMILY = "WatchKey.BleBridge_kcph8kj4vtyp2"

PROJECT_DIR = Path(__file__).resolve().parent
REGISTERED_KEY_FILE = PROJECT_DIR / "watchkey_public_key.der"
LAUNCH_BRIDGE_SCRIPT = PROJECT_DIR / "BleBridge" / "Launch.ps1"


def load_bridge_token() -> str:
    local_app_data = Path(
        os.environ.get("LOCALAPPDATA", str(Path.home()))
    )
    candidates = [
        local_app_data
        / "Packages"
        / BRIDGE_PACKAGE_FAMILY
        / "LocalCache"
        / "Local"
        / "WatchKey"
        / "bridge.token",
        local_app_data / "WatchKey" / "bridge.token",
    ]
    for path in candidates:
        if path.is_file():
            token = path.read_text(encoding="ascii").strip()
            if len(token) == 64:
                return token

    raise RuntimeError(
        "未找到 Bridge 访问令牌文件（bridge.token）。请重新安装/启动 WatchKey.BleBridge。"
    )


def calculate_fingerprint(public_key: bytes) -> str:
    digest = hashlib.sha256(
        b"WatchKey enrollment fingerprint v1\x00" + public_key
    ).digest()[:16]

    return "-".join(
        digest.hex().upper()[index:index + 4]
        for index in range(0, 32, 4)
    )


def load_registered_public_key():
    if not REGISTERED_KEY_FILE.is_file():
        raise FileNotFoundError(
            f"未找到注册公钥：{REGISTERED_KEY_FILE}"
        )

    registered_key = REGISTERED_KEY_FILE.read_bytes()
    public_key = serialization.load_der_public_key(registered_key)

    if not isinstance(public_key, ec.EllipticCurvePublicKey):
        raise ValueError("注册公钥不是 EC 公钥")

    if not isinstance(public_key.curve, ec.SECP256R1):
        raise ValueError("注册公钥不是 NIST P-256 / secp256r1")

    return registered_key, public_key


def verify_signature(
    public_key,
    signature: bytes,
    signing_data: bytes
) -> bool:
    try:
        public_key.verify(
            signature,
            signing_data,
            ec.ECDSA(hashes.SHA256())
        )
        return True
    except InvalidSignature:
        return False


def bridge_is_listening() -> bool:
    try:
        with socket.create_connection(
            (BRIDGE_HOST, BRIDGE_PORT),
            timeout=1
        ):
            return True
    except OSError:
        return False


def launch_bridge():
    if not LAUNCH_BRIDGE_SCRIPT.is_file():
        raise FileNotFoundError(
            f"未找到桥接启动脚本：{LAUNCH_BRIDGE_SCRIPT}"
        )

    subprocess.Popen(
        [
            "powershell.exe",
            "-NoProfile",
            "-ExecutionPolicy",
            "Bypass",
            "-File",
            str(LAUNCH_BRIDGE_SCRIPT),
        ],
        creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0)
    )

    deadline = time.monotonic() + 10

    while time.monotonic() < deadline:
        if bridge_is_listening():
            return
        time.sleep(0.25)

    raise RuntimeError(
        "WatchKey BLE Bridge 未启动。请先运行 "
        "BleBridge\\Install.ps1"
    )


def _send_bridge_command(command_line: str) -> str:
    with socket.create_connection(
        (BRIDGE_HOST, BRIDGE_PORT),
        timeout=5
    ) as connection:
        connection.settimeout(BRIDGE_TIMEOUT)
        connection.sendall(command_line.encode("ascii"))

        response_bytes = bytearray()

        while not response_bytes.endswith(b"\n"):
            chunk = connection.recv(4096)

            if not chunk:
                break

            response_bytes.extend(chunk)

    return response_bytes.decode("ascii").strip()


def request_signature_with_rtt(
    nonce: bytes,
    max_rtt_ms: Optional[int] = None
) -> Tuple[bytes, Optional[int]]:
    if not bridge_is_listening():
        launch_bridge()

    response = ""
    for attempt in range(2):
        token = load_bridge_token()
        response = _send_bridge_command(
            f"AUTH {token} {nonce.hex().upper()}\n"
        )
        if response == "ERROR unauthorized" and attempt == 0:
            time.sleep(0.25)
            continue
        break

    if response.startswith("ERROR "):
        raise RuntimeError(response[6:])

    if not response.startswith("SIGNATURE "):
        raise RuntimeError(f"桥接返回未知响应：{response}")

    parts = response.split()
    if len(parts) < 2:
        raise RuntimeError(f"桥接返回格式异常：{response}")

    signature = base64.b64decode(parts[1], validate=True)
    gatt_rtt_ms: Optional[int] = None
    if len(parts) >= 3:
        try:
            parsed_rtt = int(parts[2])
            if parsed_rtt >= 0:
                gatt_rtt_ms = parsed_rtt
        except ValueError:
            gatt_rtt_ms = None

    if (
        max_rtt_ms is not None and
        max_rtt_ms > 0 and
        gatt_rtt_ms is not None and
        gatt_rtt_ms > max_rtt_ms
    ):
        raise RuntimeError(
            f"GATT RTT 超限：{gatt_rtt_ms} ms > {max_rtt_ms} ms"
        )

    return signature, gatt_rtt_ms


def request_signature(nonce: bytes) -> bytes:
    signature, _ = request_signature_with_rtt(nonce)
    return signature


def request_vault_exchange(
    payload: bytes,
    max_rtt_ms: Optional[int] = None
) -> Tuple[bytes, Optional[int]]:
    if not bridge_is_listening():
        launch_bridge()

    b64_payload = base64.b64encode(payload).decode("ascii")
    response = ""
    for attempt in range(2):
        token = load_bridge_token()
        response = _send_bridge_command(
            f"VAULT {token} {b64_payload}\n"
        )
        if response == "ERROR unauthorized" and attempt == 0:
            time.sleep(0.25)
            continue
        break

    if response.startswith("ERROR "):
        raise RuntimeError(response[6:])

    if not response.startswith("VAULT_RESP "):
        raise RuntimeError(f"桥接返回未知保险库响应：{response}")

    parts = response.split()
    if len(parts) < 2:
        raise RuntimeError(f"桥接返回格式异常：{response}")

    raw_resp = base64.b64decode(parts[1], validate=True)
    gatt_rtt_ms: Optional[int] = None
    if len(parts) >= 3:
        try:
            parsed_rtt = int(parts[2])
            if parsed_rtt >= 0:
                gatt_rtt_ms = parsed_rtt
        except ValueError:
            gatt_rtt_ms = None

    if (
        max_rtt_ms is not None and
        max_rtt_ms > 0 and
        gatt_rtt_ms is not None and
        gatt_rtt_ms > max_rtt_ms
    ):
        raise RuntimeError(
            f"保险库 GATT RTT 超限：{gatt_rtt_ms} ms > {max_rtt_ms} ms"
        )

    return raw_resp, gatt_rtt_ms
