
import asyncio
import os
import time

from bleak import BleakScanner
from winrt.windows.devices.radios import (
    Radio,
    RadioKind,
    RadioState
)

# ==========================================
# WatchKey BLE Radar 3.0
# Windows 11 + Python 3.13
# ==========================================

TARGET_ADDRESS = "04:24:05:2A:E6:AC"

RSSI_THRESHOLD = -80
DEVICE_TIMEOUT = 8
REFRESH_INTERVAL = 1

devices = {}

scanner = None
scanning = False
radio_status = "UNKNOWN"
scan_error = None


# ==========================================
# 接收 BLE 广播
# ==========================================

def detection_callback(device, advertisement_data):

    address = device.address.upper()

    if address != TARGET_ADDRESS.upper():
        return

    devices[address] = {
        "name": (
            device.name
            or advertisement_data.local_name
            or "Unknown"
        ),
        "rssi": advertisement_data.rssi,
        "last_seen": time.monotonic()
    }


# ==========================================
# 获取 Windows 蓝牙状态
# ==========================================

async def get_bluetooth_state():

    radios = await Radio.get_radios_async()

    for radio in radios:

        if radio.kind == RadioKind.BLUETOOTH:
            return radio.state

    return None


# ==========================================
# 启动 BLE 扫描
# ==========================================

async def start_scanning():

    global scanner, scanning, scan_error

    try:

        scanner = BleakScanner(
            detection_callback=detection_callback
        )

        await scanner.start()

        scanning = True
        scan_error = None

        return True

    except Exception as e:

        scanner = None
        scanning = False
        scan_error = str(e)

        return False


# ==========================================
# 停止 BLE 扫描
# ==========================================

async def stop_scanning():

    global scanner, scanning

    if scanner is not None:

        try:
            await scanner.stop()

        except Exception:
            pass

    scanner = None
    scanning = False


# ==========================================
# 清理超时设备
# ==========================================

def clean_devices():

    now = time.monotonic()

    expired = []

    for address, info in devices.items():

        if now - info["last_seen"] > DEVICE_TIMEOUT:
            expired.append(address)

    for address in expired:
        del devices[address]


# ==========================================
# 显示雷达界面
# ==========================================

def show_radar():

    os.system("cls" if os.name == "nt" else "clear")

    print("=" * 58)
    print("                 WatchKey BLE Radar 3.0")
    print("=" * 58)

    print("目标手表：OPPO Watch X3")
    print("MAC 地址：", TARGET_ADDRESS)
    print("RSSI 阈值：", RSSI_THRESHOLD, "dBm")
    print("离线时间：", DEVICE_TIMEOUT, "秒")

    print("-" * 58)

    if radio_status == "ON":

        print("Windows 蓝牙状态：已开启")

        if scanning:
            print("BLE 扫描状态：正在扫描")
        else:
            print("BLE 扫描状态：未启动")

    elif radio_status == "OFF":

        print("Windows 蓝牙状态：已关闭")
        print("BLE 扫描状态：不可用")

    elif radio_status == "DISABLED":

        print("Windows 蓝牙状态：已禁用")
        print("BLE 扫描状态：不可用")

    else:

        print("Windows 蓝牙状态：未知")
        print("BLE 扫描状态：不可用")

    print("-" * 58)

    if radio_status != "ON":

        print("请开启 Windows 蓝牙")
        print("等待蓝牙恢复...")

    elif scan_error:

        print("扫描启动失败：")
        print(scan_error)

    else:

        clean_devices()

        visible_devices = [
            (address, info)
            for address, info in devices.items()
            if info["rssi"] >= RSSI_THRESHOLD
        ]

        if visible_devices:

            for address, info in visible_devices:

                elapsed = (
                    time.monotonic() - info["last_seen"]
                )

                print("设备名称：", info["name"])
                print("设备地址：", address)
                print("RSSI：", info["rssi"], "dBm")
                print("最近广播：", f"{elapsed:.1f} 秒前")
                print("状态：在线")
                print("-" * 58)

        else:

            print("未发现符合条件的手表")
            print("等待手表 BLE 广播...")

    print("\n按 Ctrl+C 停止程序")


# ==========================================
# 主程序
# ==========================================

async def main():

    global radio_status

    print("WatchKey Radar 3.0 正在启动...")

    try:

        while True:

            # 1. 获取 Windows 蓝牙状态

            try:

                state = await get_bluetooth_state()

                if state == RadioState.ON:
                    new_status = "ON"

                elif state == RadioState.OFF:
                    new_status = "OFF"

                elif state == RadioState.DISABLED:
                    new_status = "DISABLED"

                else:
                    new_status = "UNKNOWN"

            except Exception as e:

                new_status = "UNKNOWN"
                scan_error = str(e)

            # 2. 根据蓝牙状态控制扫描

            if new_status == "ON":

                if not scanning:
                    await start_scanning()

            else:

                if scanning:
                    await stop_scanning()

                # 蓝牙关闭时清除在线设备
                devices.clear()

            radio_status = new_status

            # 3. 更新界面

            show_radar()

            # 4. 等待下一轮检测

            await asyncio.sleep(REFRESH_INTERVAL)

    finally:

        await stop_scanning()

        print("\nWatchKey BLE Radar 已停止。")


if __name__ == "__main__":

    try:
        asyncio.run(main())

    except KeyboardInterrupt:
        print("\n程序已退出。")
