package com.watchkey.core

import android.annotation.SuppressLint
import android.bluetooth.le.AdvertiseCallback
import android.bluetooth.le.AdvertiseData
import android.bluetooth.le.AdvertiseSettings
import android.bluetooth.le.BluetoothLeAdvertiser
import android.os.ParcelUuid
import java.util.UUID

/**
 * WatchKey 通用 BLE 30 字节单包广播器（零厂商依赖）。
 *
 * 广播帧结构（严格 <= 31 字节，无需 Scan Response）：
 * - 18B: 128-bit Service UUID (7d2a0001-8f3b-4c91-a2d0-123456789abc)
 * - 12B: Manufacturer Data (CompanyId=0x7D2A) + [ver=0x01][flags(1B)][short_id(6B)]
 */
class WatchKeyBleAdvertiser(
    private val deviceTypeBits: Int = DEVICE_TYPE_WATCH
) {
    private var advertiser: BluetoothLeAdvertiser? = null
    private var callback: AdvertiseCallback? = null

    @SuppressLint("MissingPermission")
    fun start(
        bleAdvertiser: BluetoothLeAdvertiser,
        isCharging: Boolean = false,
        isOnDemand: Boolean = false,
        isEmergencyDisable: Boolean = false,
        onSuccess: () -> Unit,
        onFailure: (Int) -> Unit
    ) {
        stop()

        val settings = AdvertiseSettings.Builder()
            .setAdvertiseMode(AdvertiseSettings.ADVERTISE_MODE_LOW_LATENCY)
            .setTxPowerLevel(AdvertiseSettings.ADVERTISE_TX_POWER_HIGH)
            .setConnectable(false)
            .build()

        var flags = deviceTypeBits and 0x03
        if (isOnDemand) flags = flags or FLAG_ON_DEMAND
        if (isCharging) flags = flags or FLAG_CHARGING
        if (isEmergencyDisable) flags = flags or FLAG_EMERGENCY_DISABLE

        val shortId = WatchKeyKeyManager.getShortDeviceIdBytes()
        val mfgPayload = ByteArray(2 + shortId.size)
        mfgPayload[0] = MFG_VERSION
        mfgPayload[1] = flags.toByte()
        System.arraycopy(shortId, 0, mfgPayload, 2, shortId.size)

        val data = AdvertiseData.Builder()
            .addServiceUuid(ParcelUuid(BLE_SERVICE_UUID))
            .addManufacturerData(COMPANY_ID, mfgPayload)
            .setIncludeDeviceName(false)
            .build()

        val cb = object : AdvertiseCallback() {
            override fun onStartSuccess(settingsInEffect: AdvertiseSettings) {
                onSuccess()
            }

            override fun onStartFailure(errorCode: Int) {
                onFailure(errorCode)
            }
        }
        advertiser = bleAdvertiser
        callback = cb
        bleAdvertiser.startAdvertising(settings, data, cb)
    }

    @SuppressLint("MissingPermission")
    fun stop() {
        val adv = advertiser
        val cb = callback
        if (adv != null && cb != null) {
            try {
                adv.stopAdvertising(cb)
            } catch (_: Exception) {
            }
        }
        advertiser = null
        callback = null
    }

    companion object {
        val BLE_SERVICE_UUID: UUID = UUID.fromString("7d2a0001-8f3b-4c91-a2d0-123456789abc")
        const val COMPANY_ID = 0x7D2A
        const val MFG_VERSION: Byte = 0x01
        const val DEVICE_TYPE_WATCH = 0x00
        const val DEVICE_TYPE_PHONE = 0x01
        const val FLAG_ON_DEMAND = 0x04
        const val FLAG_CHARGING = 0x08
        const val FLAG_EMERGENCY_DISABLE = 0x10
    }
}
