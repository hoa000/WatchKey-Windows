import argparse
import secrets

from watchkey_bridge import (
    _send_bridge_command,
    calculate_fingerprint,
    load_registered_public_key,
    request_signature_with_rtt,
    verify_signature,
)


AUTH_SIGNING_DOMAIN = b"WatchKey authentication v1\x00"
NONCE_SIZE = 16


def main() -> int:
    parser = argparse.ArgumentParser(
        description="WatchKey MSIX BLE Bridge 身份认证测试"
    )
    parser.add_argument(
        "--iterations",
        type=int,
        default=1,
        help="连续认证次数，默认 1"
    )
    parser.add_argument(
        "--max-rtt-ms",
        type=int,
        default=1500,
        help="允许的最大纯 GATT 往返 RTT（毫秒），0 表示不限制，默认 1500"
    )
    args = parser.parse_args()

    if args.iterations < 1:
        print("认证次数必须至少为 1")
        return 2

    print("=" * 54)
    print("       WatchKey Challenge-Response 认证")
    print("=" * 54)

    try:
        registered_key, public_key = load_registered_public_key()

        print(
            "注册公钥指纹："
            + calculate_fingerprint(registered_key)
        )

        nonces = set()

        for iteration in range(1, args.iterations + 1):
            while True:
                nonce = secrets.token_bytes(NONCE_SIZE)
                if nonce not in nonces:
                    nonces.add(nonce)
                    break

            signing_data = AUTH_SIGNING_DOMAIN + nonce

            print(f"\n第 {iteration} 次认证")

            signature, gatt_rtt_ms = request_signature_with_rtt(
                nonce,
                max_rtt_ms=args.max_rtt_ms if args.max_rtt_ms > 0 else None
            )
            print(f"签名长度：{len(signature)} 字节，纯 GATT RTT：{gatt_rtt_ms} ms")

            if iteration == 1:
                unauth_resp = _send_bridge_command(
                    f"AUTH {'00' * 32} {nonce.hex().upper()}\n"
                )
                if unauth_resp != "ERROR unauthorized":
                    print(f"[自检失败] 错误令牌未被拒绝：{unauth_resp}")
                    return 1
                print("错误令牌拦截：已拒绝（ERROR unauthorized），符合预期")

            if not signature:
                print("[认证失败] 桥接返回了空签名")
                return 1

            if not verify_signature(
                public_key,
                signature,
                signing_data
            ):
                print("[认证失败] 设备身份验证未通过")
                return 1

            tampered_nonce = bytearray(signing_data)
            tampered_nonce[-1] ^= 0x01

            if verify_signature(
                public_key,
                signature,
                bytes(tampered_nonce)
            ):
                print("[自检失败] 修改 nonce 后签名仍然通过")
                return 1

            tampered_signature = bytearray(signature)
            tampered_signature[-1] ^= 0x01

            if verify_signature(
                public_key,
                bytes(tampered_signature),
                signing_data
            ):
                print("[自检失败] 修改签名后仍然通过")
                return 1

            print("篡改 nonce：验证失败，符合预期")
            print("篡改签名：验证失败，符合预期")
            print("[认证成功] WatchKey 身份验证通过")

        print(f"\n连续 {args.iterations} 次认证全部通过。")
        return 0

    except Exception as error:
        print(f"[认证失败] {type(error).__name__}: {error}")
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
