import argparse
import base64
import ctypes
import ctypes.wintypes
import getpass
import hashlib
import json
import os
import secrets
import subprocess
import threading
from pathlib import Path

from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec, padding, rsa
from cryptography.hazmat.primitives.ciphers.aead import AESGCM
from cryptography.hazmat.primitives.kdf.hkdf import HKDF

PROJECT_DIR = Path(__file__).resolve().parent
REGISTERED_KEY_FILE = PROJECT_DIR / "watchkey_public_key.der"
VAULT_PUBKEY_FILE = PROJECT_DIR / "watchkey_vault_pubkey.der"
RFCOMM_PROBE_EXE = PROJECT_DIR / "Experiments" / "RfcommProbe" / "RfcommProbe.exe"
DEFAULT_WATCH_BT_ADDR = "04:24:05:2A:E6:AC"

VAULT_PUBKEY_SIGN_DOMAIN = b"WatchKey vault pubkey v1\x00"
VAULT_UNWRAP_SIGN_DOMAIN = b"WatchKey vault unwrap v1\x00"
REWRAP_INFO = b"WatchKey vault rewrap v1"
CREDENTIAL_AAD_PREFIX = b"WatchKey vault secret v1\x00"


def calculate_fingerprint(public_key: bytes) -> str:
    digest = hashlib.sha256(
        b"WatchKey enrollment fingerprint v1\x00" + public_key
    ).digest()[:16]
    return "-".join(
        digest.hex().upper()[index : index + 4]
        for index in range(0, 32, 4)
    )


def load_registered_public_key():
    if not REGISTERED_KEY_FILE.is_file():
        raise FileNotFoundError(f"未找到注册公钥：{REGISTERED_KEY_FILE}")
    registered_key = REGISTERED_KEY_FILE.read_bytes()
    public_key = serialization.load_der_public_key(registered_key)
    if not isinstance(public_key, ec.EllipticCurvePublicKey):
        raise ValueError("注册公钥不是 EC 公钥")
    if not isinstance(public_key.curve, ec.SECP256R1):
        raise ValueError("注册公钥不是 NIST P-256 / secp256r1")
    return registered_key, public_key


def verify_signature(public_key, signature: bytes, signing_data: bytes) -> bool:
    try:
        public_key.verify(
            signature,
            signing_data,
            ec.ECDSA(hashes.SHA256()),
        )
        return True
    except InvalidSignature:
        return False


class DATA_BLOB(ctypes.Structure):
    _fields_ = [
        ("cbData", ctypes.wintypes.DWORD),
        ("pbData", ctypes.POINTER(ctypes.c_char)),
    ]


def _dpapi_protect(data: bytes) -> bytes:
    crypt32 = ctypes.windll.crypt32
    kernel32 = ctypes.windll.kernel32
    buf = ctypes.create_string_buffer(data, len(data))
    blob_in = DATA_BLOB(len(data), buf)
    blob_out = DATA_BLOB()
    if not crypt32.CryptProtectData(
        ctypes.byref(blob_in),
        "WatchKeyVault",
        None,
        None,
        None,
        0x01,  # CRYPTPROTECT_UI_FORBIDDEN
        ctypes.byref(blob_out),
    ):
        raise ctypes.WinError()
    try:
        return ctypes.string_at(blob_out.pbData, blob_out.cbData)
    finally:
        kernel32.LocalFree(blob_out.pbData)


def _dpapi_unprotect(data: bytes) -> bytes:
    crypt32 = ctypes.windll.crypt32
    kernel32 = ctypes.windll.kernel32
    buf = ctypes.create_string_buffer(data, len(data))
    blob_in = DATA_BLOB(len(data), buf)
    blob_out = DATA_BLOB()
    if not crypt32.CryptUnprotectData(
        ctypes.byref(blob_in),
        None,
        None,
        None,
        None,
        0x01,
        ctypes.byref(blob_out),
    ):
        raise ctypes.WinError()
    try:
        return ctypes.string_at(blob_out.pbData, blob_out.cbData)
    finally:
        kernel32.LocalFree(blob_out.pbData)


def _wipe_bytearray(buf: bytearray) -> None:
    for i in range(len(buf)):
        buf[i] = 0


def _default_vault_path() -> Path:
    local_app_data = Path(os.environ.get("LOCALAPPDATA", str(Path.home())))
    d = local_app_data / "WatchKey"
    d.mkdir(parents=True, exist_ok=True)
    return d / "vault.bin"


def _request_vault_over_rfcomm(
    op: int,
    payload: bytes,
    max_rtt_ms: int | None = None,
    bt_addr: str = DEFAULT_WATCH_BT_ADDR,
) -> tuple[bytes, int | None]:
    if not RFCOMM_PROBE_EXE.is_file():
        raise FileNotFoundError(f"未找到 RFCOMM 客户端：{RFCOMM_PROBE_EXE}")

    b64 = base64.b64encode(payload).decode("ascii")
    proc = subprocess.run(
        [
            str(RFCOMM_PROBE_EXE),
            "--addr",
            bt_addr,
            "--raw-op",
            str(op),
            "--payload-b64",
            b64,
        ],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=30,
    )
    out = proc.stdout.decode("utf-8", errors="replace").strip()
    err = proc.stderr.decode("utf-8", errors="replace").strip()
    if out:
        try:
            obj = json.loads(out.splitlines()[-1])
        except json.JSONDecodeError:
            obj = None
    else:
        obj = None

    if obj is None:
        raise RuntimeError(f"RFCOMM 通信失败 (rc={proc.returncode}): {err or out}")

    if not obj.get("ok"):
        status = obj.get("status")
        if status == 1:
            raise RuntimeError("手表在腕/锁屏门禁或用户确认拒绝了本次解包")
        raise RuntimeError(f"手表 RFCOMM 返回错误状态：{status}")
    if proc.returncode != 0:
        raise RuntimeError(f"RFCOMM 通信失败 (rc={proc.returncode}): {err or out}")

    rtt_ms = int(obj.get("rtt_ms", -1))
    if max_rtt_ms is not None and max_rtt_ms > 0 and rtt_ms > max_rtt_ms:
        raise RuntimeError(f"RFCOMM RTT 超限：{rtt_ms} ms > {max_rtt_ms} ms")

    return base64.b64decode(obj["data_b64"]), rtt_ms


class RfcommDaemonClient:
    """常驻 RfcommProbe --daemon 客户端：消除进程冷启动与 SDP 重复查询，支持预建连。"""

    def __init__(self, bt_addr: str = DEFAULT_WATCH_BT_ADDR) -> None:
        self.bt_addr = bt_addr
        self._lock = threading.Lock()
        self._proc: subprocess.Popen | None = None

    def _ensure_started_locked(self) -> subprocess.Popen:
        if self._proc is not None and self._proc.poll() is None:
            return self._proc
        if not RFCOMM_PROBE_EXE.is_file():
            raise FileNotFoundError(f"未找到 RFCOMM 客户端：{RFCOMM_PROBE_EXE}")
        proc = subprocess.Popen(
            [str(RFCOMM_PROBE_EXE), "--addr", self.bt_addr, "--daemon"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            bufsize=1,
        )
        assert proc.stdout is not None
        ready_line = proc.stdout.readline().strip()
        if not ready_line:
            err = proc.stderr.read().strip() if proc.stderr else ""
            raise RuntimeError(f"RFCOMM 守护进程启动失败：{err}")
        self._proc = proc
        return proc

    def start(self) -> None:
        with self._lock:
            self._ensure_started_locked()

    def _send_cmd_locked(self, line: str) -> dict:
        proc = self._ensure_started_locked()
        assert proc.stdin is not None and proc.stdout is not None
        try:
            proc.stdin.write(line + "\n")
            proc.stdin.flush()
            resp_line = proc.stdout.readline().strip()
        except Exception:
            self._kill_locked()
            proc = self._ensure_started_locked()
            assert proc.stdin is not None and proc.stdout is not None
            proc.stdin.write(line + "\n")
            proc.stdin.flush()
            resp_line = proc.stdout.readline().strip()
        if not resp_line:
            self._kill_locked()
            raise RuntimeError("RFCOMM 守护进程意外退出")
        return json.loads(resp_line)

    def preconnect(self) -> dict:
        with self._lock:
            return self._send_cmd_locked("PRECONNECT")

    def close_preconnected(self) -> None:
        with self._lock:
            if self._proc is not None and self._proc.poll() is None:
                try:
                    self._send_cmd_locked("CLOSE")
                except Exception:
                    pass

    def exchange(
        self,
        op: int,
        payload: bytes,
        max_rtt_ms: int | None = None,
    ) -> tuple[bytes, int | None]:
        b64 = base64.b64encode(payload).decode("ascii")
        with self._lock:
            obj = self._send_cmd_locked(f"EXCHANGE {op} {b64}")

        if not obj.get("ok"):
            status = obj.get("status")
            if status == 1:
                raise RuntimeError("手表在腕/锁屏门禁或用户确认拒绝了本次解包")
            err = obj.get("error") or f"status={status}"
            raise RuntimeError(f"手表 RFCOMM 返回错误：{err}")

        rtt_ms = int(obj.get("rtt_ms", -1))
        if max_rtt_ms is not None and max_rtt_ms > 0 and rtt_ms > max_rtt_ms:
            raise RuntimeError(f"RFCOMM RTT 超限：{rtt_ms} ms > {max_rtt_ms} ms")

        return base64.b64decode(obj["data_b64"]), rtt_ms

    def _kill_locked(self) -> None:
        if self._proc is not None:
            try:
                self._proc.terminate()
                self._proc.wait(timeout=2)
            except Exception:
                try:
                    self._proc.kill()
                except Exception:
                    pass
            self._proc = None

    def close(self) -> None:
        with self._lock:
            if self._proc is not None and self._proc.poll() is None:
                try:
                    assert self._proc.stdin is not None
                    self._proc.stdin.write("QUIT\n")
                    self._proc.stdin.flush()
                    self._proc.wait(timeout=2)
                except Exception:
                    self._kill_locked()
            self._proc = None


def _exchange_vault(
    op: int,
    payload: bytes,
    max_rtt_ms: int | None = None,
    transport: str = "rfcomm",
    rfcomm_client: RfcommDaemonClient | None = None,
) -> tuple[bytes, int | None]:
    if rfcomm_client is not None:
        return rfcomm_client.exchange(op, payload, max_rtt_ms=max_rtt_ms)
    return _request_vault_over_rfcomm(op, payload, max_rtt_ms=max_rtt_ms)


def request_auth_signature_rfcomm(
    nonce: bytes,
    max_rtt_ms: int | None = None,
    rfcomm_client: RfcommDaemonClient | None = None,
) -> tuple[bytes, int | None]:
    """通过经典蓝牙 RFCOMM (op=0x00) 请求手表对 16 字节 nonce 进行 ECDSA 签名。"""
    if len(nonce) != 16:
        raise ValueError("nonce 必须为 16 字节")
    return _exchange_vault(
        0x00,
        nonce,
        max_rtt_ms=max_rtt_ms,
        rfcomm_client=rfcomm_client,
    )


def enroll_vault_pubkey(max_rtt_ms: int = 2000, transport: str = "rfcomm") -> Path:
    registered_key, identity_pub = load_registered_public_key()
    fp = calculate_fingerprint(registered_key)
    nonce = secrets.token_bytes(16)

    print(f"已加载身份公钥指纹：{fp}")
    print(f"正在通过 {transport.upper()} 通道向手表请求已签名的保险库公钥（watchkey_vault_wrap_v1）……")
    resp, rtt_ms = _exchange_vault(
        0x02,
        nonce,
        max_rtt_ms=max_rtt_ms if max_rtt_ms > 0 else None,
        transport=transport,
    )

    if len(resp) < 5 or resp[0] != 0x02:
        raise RuntimeError(f"无效的 VAULTPUB 响应头（len={len(resp)}）")

    pub_len = (resp[1] << 8) | resp[2]
    if len(resp) < 3 + pub_len + 1:
        raise RuntimeError("VAULTPUB 响应长度截断")

    vault_pub_der = resp[3 : 3 + pub_len]
    sig_len = resp[3 + pub_len]
    sig = resp[4 + pub_len : 4 + pub_len + sig_len]

    sign_input = (
        VAULT_PUBKEY_SIGN_DOMAIN
        + nonce
        + hashlib.sha256(vault_pub_der).digest()
    )
    if not verify_signature(identity_pub, sig, sign_input):
        raise RuntimeError("手表保险库公钥的 ECDSA 身份签名验证失败！")

    pub_obj = serialization.load_der_public_key(vault_pub_der)
    if not isinstance(pub_obj, rsa.RSAPublicKey) or pub_obj.key_size != 2048:
        raise RuntimeError("保险库公钥不是预期的 RSA-2048 公钥")

    VAULT_PUBKEY_FILE.write_bytes(vault_pub_der)
    vault_fp = hashlib.sha256(vault_pub_der).hexdigest()[:16].upper()
    print(f"[成功] 已验证并保存手表保险库公钥：{VAULT_PUBKEY_FILE}")
    print(f"  RSA-2048 长度：{len(vault_pub_der)} 字节，摘要前缀：{vault_fp}，纯 GATT RTT：{rtt_ms} ms")
    return VAULT_PUBKEY_FILE


def seal_secret(secret_bytes: bytes, vault_path: Path) -> None:
    if not VAULT_PUBKEY_FILE.is_file():
        raise FileNotFoundError(
            f"未找到手表保险库公钥：{VAULT_PUBKEY_FILE}，请先运行 enroll-vault-key"
        )

    registered_key, _ = load_registered_public_key()
    fp = calculate_fingerprint(registered_key)
    vault_pub = serialization.load_der_public_key(VAULT_PUBKEY_FILE.read_bytes())

    dek = bytearray(secrets.token_bytes(32))
    try:
        iv = secrets.token_bytes(12)
        aad = CREDENTIAL_AAD_PREFIX + fp.encode("ascii")
        enc_secret = AESGCM(bytes(dek)).encrypt(iv, secret_bytes, aad)

        # 与 Android 11 Keystore OAEPWithSHA-256AndMGF1Padding 精确对齐
        wrapped_dek = vault_pub.encrypt(
            bytes(dek),
            padding.OAEP(
                mgf=padding.MGF1(algorithm=hashes.SHA1()),
                algorithm=hashes.SHA256(),
                label=None,
            ),
        )
    finally:
        _wipe_bytearray(dek)

    envelope = {
        "version": 1,
        "identity_fingerprint": fp,
        "iv_b64": base64.b64encode(iv).decode("ascii"),
        "ciphertext_b64": base64.b64encode(enc_secret).decode("ascii"),
        "watch_wrapped_dek_b64": base64.b64encode(wrapped_dek).decode("ascii"),
    }
    protected_blob = _dpapi_protect(
        json.dumps(envelope, separators=(",", ":")).encode("utf-8")
    )
    vault_path.parent.mkdir(parents=True, exist_ok=True)
    vault_path.write_bytes(protected_blob)
    print(f"[成功] 已生成信封加密保险库：{vault_path}（{len(protected_blob)} 字节，明文 DEK 未落盘）")


def unwrap_secret_with_watch(
    vault_path: Path,
    max_rtt_ms: int = 1200,
    transport: str = "rfcomm",
    rfcomm_client: RfcommDaemonClient | None = None,
) -> tuple[bytearray, int | None]:
    registered_key, identity_pub = load_registered_public_key()
    fp = calculate_fingerprint(registered_key)

    envelope = json.loads(_dpapi_unprotect(vault_path.read_bytes()).decode("utf-8"))
    if envelope.get("identity_fingerprint") != fp:
        raise RuntimeError("保险库绑定的设备指纹与当前注册公钥不一致")

    iv = base64.b64decode(envelope["iv_b64"])
    ciphertext = base64.b64decode(envelope["ciphertext_b64"])
    wrapped_dek = base64.b64decode(envelope["watch_wrapped_dek_b64"])
    if len(wrapped_dek) != 256:
        raise RuntimeError(f"WrappedDEK 长度异常：{len(wrapped_dek)}")

    # 生成一次性临时 ECDH P-256 密钥对（纯内存）
    eph_priv = ec.generate_private_key(ec.SECP256R1())
    pc_eph_pub = eph_priv.public_key().public_bytes(
        encoding=serialization.Encoding.X962,
        format=serialization.PublicFormat.UncompressedPoint,
    )
    nonce = secrets.token_bytes(16)
    payload = nonce + pc_eph_pub + wrapped_dek

    resp, rtt_ms = _exchange_vault(
        0x01,
        payload,
        max_rtt_ms=max_rtt_ms if max_rtt_ms > 0 else None,
        transport=transport,
        rfcomm_client=rfcomm_client,
    )

    # [ver(1B)=0x01][watchEphPub(65B)][gcmIv(12B)][ctAndTag(48B)][sigLen(1B)][ecdsaDerSig]
    if len(resp) < 1 + 65 + 12 + 48 + 2 or resp[0] != 0x01:
        raise RuntimeError(f"无效的 UNWRAP 响应头（len={len(resp)}）")

    envelope_blob = resp[1 : 1 + 65 + 12 + 48]
    sig_len = resp[1 + 65 + 12 + 48]
    sig = resp[2 + 65 + 12 + 48 : 2 + 65 + 12 + 48 + sig_len]

    sign_input = (
        VAULT_UNWRAP_SIGN_DOMAIN
        + nonce
        + hashlib.sha256(pc_eph_pub).digest()
        + hashlib.sha256(envelope_blob).digest()
    )
    if not verify_signature(identity_pub, sig, sign_input):
        raise RuntimeError("手表解包响应的 ECDSA 身份签名验证失败！")

    watch_eph_pub_bytes = envelope_blob[0:65]
    rewrap_iv = envelope_blob[65:77]
    rewrap_ct = envelope_blob[77:125]

    watch_eph_pub = ec.EllipticCurvePublicKey.from_encoded_point(
        ec.SECP256R1(),
        watch_eph_pub_bytes,
    )
    shared_secret = bytearray(eph_priv.exchange(ec.ECDH(), watch_eph_pub))
    wrap_key = bytearray()
    dek = bytearray()
    try:
        wrap_key = bytearray(
            HKDF(
                algorithm=hashes.SHA256(),
                length=32,
                salt=nonce,
                info=REWRAP_INFO,
            ).derive(bytes(shared_secret))
        )
        dek = bytearray(
            AESGCM(bytes(wrap_key)).decrypt(
                rewrap_iv,
                rewrap_ct,
                REWRAP_INFO + nonce,
            )
        )
        aad = CREDENTIAL_AAD_PREFIX + fp.encode("ascii")
        plaintext = bytearray(AESGCM(bytes(dek)).decrypt(iv, ciphertext, aad))
        return plaintext, rtt_ms
    finally:
        _wipe_bytearray(shared_secret)
        _wipe_bytearray(wrap_key)
        _wipe_bytearray(dek)


def main() -> int:
    parser = argparse.ArgumentParser(
        description="WatchKey 信封加密密码保险库（手表参与解包 DEK）"
    )
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_enroll = sub.add_parser("enroll-vault-key", help="从手表获取经身份签名的 RSA-2048 保险库公钥")
    p_enroll.add_argument("--max-rtt-ms", type=int, default=2000)

    p_seal = sub.add_parser("seal-test", help="使用测试载荷生成信封加密 vault.bin")
    p_seal.add_argument("--vault", type=Path, default=_default_vault_path())
    p_seal.add_argument("--test-secret", type=str, default=None, help="仅用于无敏感测试的占位明文")

    p_unwrap = sub.add_parser("unwrap-test", help="通过手表解包 DEK 并验证内存瞬时解密")
    p_unwrap.add_argument("--vault", type=Path, default=_default_vault_path())
    p_unwrap.add_argument("--expect", type=str, default=None, help="期望匹配的测试占位明文")
    p_unwrap.add_argument("--max-rtt-ms", type=int, default=1200)

    args = parser.parse_args()

    if args.cmd == "enroll-vault-key":
        enroll_vault_pubkey(max_rtt_ms=args.max_rtt_ms)
        return 0

    if args.cmd == "seal-test":
        if args.test_secret is not None:
            secret = args.test_secret.encode("utf-8")
        else:
            secret = getpass.getpass("请输入测试载荷（不回显）: ").encode("utf-8")
        seal_secret(secret, args.vault)
        return 0

    if args.cmd == "unwrap-test":
        plaintext, rtt_ms = unwrap_secret_with_watch(
            args.vault,
            max_rtt_ms=args.max_rtt_ms,
        )
        try:
            length = len(plaintext)
            matched = (
                args.expect is None
                or bytes(plaintext) == args.expect.encode("utf-8")
            )
            print(
                f"[成功] 手表解包 DEK 并在内存中完成解密！明文长度={length} 字节，"
                f"校验匹配={matched}，纯 GATT RTT={rtt_ms} ms"
            )
            return 0 if matched else 1
        finally:
            _wipe_bytearray(plaintext)

    return 2


if __name__ == "__main__":
    raise SystemExit(main())
