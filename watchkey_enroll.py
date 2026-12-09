
import asyncio
import hashlib
from pathlib import Path

from bleak import BleakClient, BleakScanner


SERVICE_UUID = "7d2a0001-8f3b-4c91-a2d0-123456789abc"
PUBLIC_KEY_UUID = "7d2a0003-8f3b-4c91-a2d0-123456789abc"

FINGERPRINT_PREFIX = b"WatchKey enrollment fingerprint v1\x00"

OUTPUT_FILE = Path(__file__).resolve().parent / "watchkey_public_key.der"


def calculate_fingerprint(public_key: bytes) -> str:
    digest = hashlib.sha256(
        FINGERPRINT_PREFIX + public_key
    ).digest()[:16]

    hex_string = digest.hex().upper()

    return "-".join(
        hex_string[i:i + 4]
        for i in range(0, len(hex_string), 4)
    )


async def main():
    print("=" * 50)
    print("          WatchKey 首次可信注册")
    print("=" * 50)

    print("\n正在搜索附近的 BLE 设备，请确保手表已开启广播……")

    devices = await BleakScanner.discover(
        timeout=10,
        return_adv=True
    )

    device_list = []

    for address, (device, advertisement) in devices.items():
        rssi = advertisement.rssi

        name = (
                advertisement.local_name
                or device.name
                or "未广播名称"
        )

        service_uuids = [
            uuid.lower()
            for uuid in (advertisement.service_uuids or [])
        ]

        is_watchkey = SERVICE_UUID.lower() in service_uuids

        device_list.append({
            "device": device,
            "name": name,
            "rssi": rssi,
            "is_watchkey": is_watchkey
        })

    # 按 RSSI 从强到弱排序
    device_list.sort(
        key=lambda item: item["rssi"]
        if item["rssi"] is not None else -999,
        reverse=True
    )

    print("\n发现以下 BLE 设备：\n")

    for index, item in enumerate(device_list):
        device = item["device"]

        tag = "[WatchKey服务]" if item["is_watchkey"] else ""

        print(
            f"[{index}] {tag}"
            f"{item['name']} | "
            f"RSSI: {item['rssi']} dBm | "
            f"地址: {device.address}"
        )

    if not device_list:
        print("\n没有发现 BLE 设备，请检查手表广播和 Windows 蓝牙。")
        return

    print("\n请输入手表对应的设备编号。")

    try:
        index = int(input("设备编号："))
        device = device_list[index]["device"]
    except (ValueError, IndexError):
        print("设备编号无效。")
        return

    print(f"\n正在连接：{device.address}")

    try:
        async with BleakClient(device, timeout=20) as client:

            print("BLE 连接成功！")
            print("正在检查 GATT 服务……")

            service = client.services.get_service(SERVICE_UUID)

            if service is None:
                print("错误：没有找到 WatchKey GATT 服务。")
                return

            print("WatchKey GATT 服务验证成功！")
            print("正在读取设备公钥……")

            public_key = await client.read_gatt_char(
                PUBLIC_KEY_UUID
            )

            print(f"公钥读取成功，长度：{len(public_key)} 字节")

            if len(public_key) != 91:
                print("错误：公钥长度与预期不符，取消注册。")
                return

            fingerprint = calculate_fingerprint(public_key)

            print("\n" + "=" * 50)
            print("Windows 计算出的设备身份指纹：")
            print()
            print(fingerprint)
            print("=" * 50)

            print("\n请核对手表屏幕上的指纹。")
            print("两端必须完全一致，才能继续注册。")

            confirmation = input(
                "\n确认指纹完全一致？请输入 YES："
            ).strip()

            if confirmation != "YES":
                print("\n用户取消注册，未保存公钥。")
                return

            OUTPUT_FILE.write_bytes(public_key)

            print("\n" + "=" * 50)
            print("         WatchKey 注册成功！")
            print("=" * 50)
            print(f"公钥文件：{OUTPUT_FILE}")
            print(f"公钥长度：{len(public_key)} 字节")
            print(f"设备指纹：{fingerprint}")
            print("\n请妥善保管生成的公钥文件。")

    except Exception as e:
        print(f"\n注册失败：{type(e).__name__}: {e}")


if __name__ == "__main__":
    asyncio.run(main())
