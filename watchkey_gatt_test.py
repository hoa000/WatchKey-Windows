import logging

logging.basicConfig(
    level=logging.DEBUG,
    format="%(asctime)s [%(levelname)s] %(name)s: %(message)s"
)
import asyncio
from bleak import BleakScanner, BleakClient

# 必须与 WatchKeyService.kt 中的 UUID 一致
SERVICE_UUID = "7d2a0001-8f3b-4c91-a2d0-123456789abc"
HANDSHAKE_UUID = "7d2a0002-8f3b-4c91-a2d0-123456789abc"

SCAN_TIMEOUT = 25


async def main():
    print("=" * 45)
    print("       WatchKey GATT 连接测试")
    print("=" * 45)
    print("\n正在搜索 WatchKey 手表广播……")

    found_event = asyncio.Event()
    target_device = None

    def detection_callback(device, advertisement_data):
        nonlocal target_device

        service_uuids = advertisement_data.service_uuids or []

        if any(
            uuid.lower() == SERVICE_UUID.lower()
            for uuid in service_uuids
        ):
            if target_device is None:
                target_device = device
                print(f"\n发现 WatchKey：{device.address}")
                print(f"设备名称：{device.name or '未命名'}")
                found_event.set()

    try:
        async with BleakScanner(
            detection_callback=detection_callback
        ):
            try:
                await asyncio.wait_for(
                    found_event.wait(),
                    timeout=SCAN_TIMEOUT
                )
            except asyncio.TimeoutError:
                print("\n搜索超时！")
                print("请检查手表是否正在广播，以及 Windows 蓝牙是否开启。")
                return

        print("\n正在连接手表……")

        async with BleakClient(
            target_device,
            timeout=60
        ) as client:

            if not client.is_connected:
                print("连接失败！")
                return

            print("GATT 连接成功！")

            # 检查目标服务是否存在
            services = client.services
            service = services.get_service(SERVICE_UUID)

            if service is None:
                print("未找到 WatchKey GATT 服务！")
                return

            print("已找到 WatchKey GATT 服务。")

            characteristic = service.get_characteristic(
                HANDSHAKE_UUID
            )

            if characteristic is None:
                print("未找到握手特征！")
                return

            print("已找到握手特征。")

            # 发送握手命令
            print("\n正在发送 HELLO_WATCHKEY……")

            await client.write_gatt_char(
                HANDSHAKE_UUID,
                b"HELLO_WATCHKEY",
                response=True
            )

            print("握手命令发送成功。")

            # 读取手表返回的数据
            print("正在读取手表响应……")

            response = await client.read_gatt_char(
                HANDSHAKE_UUID
            )

            result = response.decode(
                "utf-8",
                errors="replace"
            )

            print("\n" + "=" * 45)
            print(f"手表响应：{result}")
            print("=" * 45)

            if result == "WATCHKEY_READY":
                print("\n测试通过！")
                print("Windows 与 WatchKey 已完成 GATT 握手。")
            else:
                print("\n已建立连接，但握手响应不符合预期。")


    except Exception as e:

        print(f"\n测试发生异常：{type(e).__name__}: {e}")

        logging.exception("WatchKey GATT 测试异常详情")


if __name__ == "__main__":
    asyncio.run(main())
