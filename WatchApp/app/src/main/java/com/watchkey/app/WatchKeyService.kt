package com.watchkey.app

import android.app.KeyguardManager
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothManager
import android.bluetooth.le.AdvertiseCallback
import android.bluetooth.le.AdvertiseData
import android.bluetooth.le.AdvertiseSettings
import android.bluetooth.le.BluetoothLeAdvertiser
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.content.pm.ServiceInfo
import android.hardware.Sensor
import android.hardware.SensorEvent
import android.hardware.SensorEventListener
import android.hardware.SensorManager
import android.os.BatteryManager
import android.os.Build
import android.os.IBinder
import android.os.ParcelUuid
import android.util.Log
import java.util.UUID

/**
 * WatchKey 后台前台服务。
 *
 * 架构：
 * 1. BLE 100ms 低延迟广播（Service UUID `7d2a0001-...`），专职为 Windows 提供实时 RSSI 测距。
 * 2. 经典蓝牙 RFCOMM 按需服务端（[WatchKeyRfcommServer]），专职处理身份鉴权与保险库 DEK 解包。
 * 3. 在腕传感器（LLOB, type 34）与系统锁屏（Keyguard）门禁，离腕或锁屏时拒绝签名/解包。
 * 4. OPPO ColorOS Watch 前台通知与表盘顶部常驻指示器（Indicator）。
 */
class WatchKeyService : Service() {

    private var advertiser: BluetoothLeAdvertiser? = null
    private var advertiseCallback: AdvertiseCallback? = null
    private var isAdvertising = false
    private var isStarting = false
    private var isServiceActive = false
    private var isPausedForOffWrist = false

    private var rfcommServer: WatchKeyRfcommServer? = null

    private var sensorManager: SensorManager? = null
    private var offBodySensor: Sensor? = null
    private var offBodyRegistered = false

    @Volatile
    private var isOnWrist = true

    private val serviceUuid = UUID.fromString(GATT_SERVICE_UUID)

    private var unlockReceiverRegistered = false
    private val unlockReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context?, intent: Intent?) {
            val action = intent?.action ?: return
            if (action == Intent.ACTION_USER_PRESENT || action == Intent.ACTION_SCREEN_ON) {
                if (!isOnWrist && offBodyRegistered) {
                    Log.i("WatchKeyGate", "收到 $action，重新注册 LLOB 传感器以刷新在腕状态")
                    refreshOffBodySensor()
                }
                if (isServiceActive && isSigningAllowed()) {
                    Log.i("WatchKeyGate", "收到 $action，确保广播与 RFCOMM 监听就绪")
                    resumeAdvertisingIfNeeded()
                    startRfcommServer()
                }
            } else if (action == Intent.ACTION_POWER_CONNECTED || action == Intent.ACTION_POWER_DISCONNECTED) {
                if (isServiceActive && !isOnWrist) {
                    if (isCharging()) {
                        Log.i("WatchKeyGate", "离腕接入充电，保持 BLE 广播")
                        resumeAdvertisingIfNeeded()
                    } else {
                        Log.i("WatchKeyGate", "离腕且未充电，暂停 BLE 广播省电")
                        pauseAdvertisingForOffWrist()
                    }
                }
            }
        }
    }

    private val offBodySensorListener = object : SensorEventListener {
        override fun onSensorChanged(event: SensorEvent) {
            if (event.sensor.type != Sensor.TYPE_LOW_LATENCY_OFFBODY_DETECT ||
                event.values.isEmpty()
            ) {
                return
            }

            val onBodyNow = event.values[0] != 0.0f
            val changed = (onBodyNow != isOnWrist)
            isOnWrist = onBodyNow

            if (changed) {
                Log.i(
                    "WatchKeyGate",
                    "LLOB 在腕状态变化：isOnWrist=$isOnWrist (raw=${event.values[0]})"
                )
            }

            if (!onBodyNow) {
                if (isServiceActive) {
                    if (!isCharging()) {
                        pauseAdvertisingForOffWrist()
                        publishState(true, "手表已离腕\n已暂停广播省电")
                        updateNotification("手表已离腕，已暂停广播省电")
                    } else {
                        publishState(true, "手表离腕充电中\n已暂停解锁授权")
                        updateNotification("手表离腕充电中，已暂停解锁授权")
                    }
                }
            } else if (changed && isServiceActive) {
                resumeAdvertisingIfNeeded()
                if (isSigningAllowed()) {
                    publishState(true, "手表已佩戴\nRFCOMM 极速就绪")
                    updateNotification("手表已佩戴，RFCOMM 极速就绪")
                    startRfcommServer()
                }
            }
        }

        override fun onAccuracyChanged(sensor: Sensor?, accuracy: Int) {
        }
    }

    override fun onCreate() {
        super.onCreate()
        runtimeServiceActive = true
        runtimeRunning = false
        runtimeStatus = "正在初始化服务…"
        createNotificationChannel()
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(
        intent: Intent?,
        flags: Int,
        startId: Int
    ): Int {
        if (intent?.action == ACTION_STOP) {
            stopAllInternal()
            publishState(false, "广播已停止")
            stopForeground(STOP_FOREGROUND_REMOVE)
            stopSelf(startId)
            return START_NOT_STICKY
        }

        if (intent?.action != null && intent.action != ACTION_START) {
            stopSelf(startId)
            return START_NOT_STICKY
        }

        if (!promoteToForeground()) {
            publishState(false, "无法创建前台服务通知，请检查系统通知设置")
            stopSelf(startId)
            return START_NOT_STICKY
        }

        publishState(true, "正在启动广播与 RFCOMM…")
        startBeaconAndRfcomm()
        return START_STICKY
    }

    private fun promoteToForeground(): Boolean {
        return try {
            val notification = buildNotification("正在启动广播与 RFCOMM…")
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                val fgsType = if (Build.VERSION.SDK_INT <= Build.VERSION_CODES.R) {
                    ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE or
                        ServiceInfo.FOREGROUND_SERVICE_TYPE_LOCATION
                } else {
                    ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE
                }
                startForeground(NOTIFICATION_ID, notification, fgsType)
            } else {
                startForeground(NOTIFICATION_ID, notification)
            }
            true
        } catch (_: Exception) {
            false
        }
    }

    private fun startBeaconAndRfcomm() {
        if (isStarting || isAdvertising) return
        isStarting = true

        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S && !hasBluetoothPermissions()) {
                failAndStop("蓝牙权限不足，请重新授权")
                return
            }

            if (!packageManager.hasSystemFeature(PackageManager.FEATURE_BLUETOOTH_LE)) {
                failAndStop("当前设备不支持 BLE")
                return
            }

            val manager = getSystemService(BLUETOOTH_SERVICE) as? BluetoothManager
            val adapter: BluetoothAdapter? = manager?.adapter
            if (adapter == null) {
                failAndStop("当前设备不支持蓝牙")
                return
            }
            if (!adapter.isEnabled) {
                failAndStop("请先打开手表蓝牙")
                return
            }

            val currentAdvertiser = adapter.bluetoothLeAdvertiser
            if (currentAdvertiser == null) {
                failAndStop("当前设备不支持 BLE 广播")
                return
            }
            advertiser = currentAdvertiser

            Log.i(
                "WatchKeyIdentity",
                "服务启动，身份指纹=${WatchKeyKeyManager.getFingerprint()}"
            )

            startAdvertisingInternal()
        } catch (e: SecurityException) {
            failAndStop("蓝牙权限不足：${e.message ?: "请重新授权"}")
        } catch (e: Exception) {
            failAndStop("服务启动失败：${e.message ?: "未知错误"}")
        }
    }

    private fun startAdvertisingInternal() {
        if (isAdvertising || advertiseCallback != null) return

        val currentAdvertiser = advertiser
        if (currentAdvertiser == null) {
            failAndStop("BLE 广播器不可用")
            return
        }

        try {
            val settings = AdvertiseSettings.Builder()
                .setAdvertiseMode(AdvertiseSettings.ADVERTISE_MODE_LOW_LATENCY)
                .setTxPowerLevel(AdvertiseSettings.ADVERTISE_TX_POWER_HIGH)
                .setConnectable(false)
                .build()

            val data = AdvertiseData.Builder()
                .addServiceUuid(ParcelUuid(serviceUuid))
                .setIncludeDeviceName(false)
                .build()

            val callback = object : AdvertiseCallback() {
                override fun onStartSuccess(settingsInEffect: AdvertiseSettings) {
                    isAdvertising = true
                    isStarting = false
                    isServiceActive = true
                    isPausedForOffWrist = false

                    publishState(true, "广播运行中\nRFCOMM 极速就绪")
                    updateNotification("正在广播（RFCOMM 极速就绪）…")
                    startPresenceGating()
                    startRfcommServer()
                }

                override fun onStartFailure(errorCode: Int) {
                    failAndStop("BLE 广播启动失败，错误代码：$errorCode")
                }
            }

            advertiseCallback = callback
            currentAdvertiser.startAdvertising(settings, data, callback)
        } catch (e: SecurityException) {
            failAndStop("蓝牙权限不足：${e.message ?: "请重新授权"}")
        } catch (e: Exception) {
            failAndStop("启动 BLE 广播失败：${e.message ?: "未知错误"}")
        }
    }

    private fun hasBluetoothPermissions(): Boolean {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.S) {
            return checkSelfPermission(
                android.Manifest.permission.ACCESS_FINE_LOCATION
            ) == PackageManager.PERMISSION_GRANTED
        }

        val advertiseGranted = checkSelfPermission(
            android.Manifest.permission.BLUETOOTH_ADVERTISE
        ) == PackageManager.PERMISSION_GRANTED
        val connectGranted = checkSelfPermission(
            android.Manifest.permission.BLUETOOTH_CONNECT
        ) == PackageManager.PERMISSION_GRANTED
        return advertiseGranted && connectGranted
    }

    private fun failAndStop(message: String) {
        stopAllInternal()
        publishState(false, message)
        stopForeground(STOP_FOREGROUND_REMOVE)
        stopSelf()
    }

    private fun stopAllInternal() {
        val currentAdvertiser = advertiser
        val currentCallback = advertiseCallback
        if (currentAdvertiser != null && currentCallback != null) {
            try {
                currentAdvertiser.stopAdvertising(currentCallback)
            } catch (_: Exception) {
            }
        }
        advertiser = null
        advertiseCallback = null
        isAdvertising = false
        isStarting = false
        isServiceActive = false
        isPausedForOffWrist = false

        stopRfcommServer()
        stopPresenceGating()
    }

    private fun isCharging(): Boolean {
        return try {
            val batteryStatus = registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED))
            val plugged = batteryStatus?.getIntExtra(BatteryManager.EXTRA_PLUGGED, 0) ?: 0
            plugged != 0
        } catch (_: Exception) {
            false
        }
    }

    private fun pauseAdvertisingForOffWrist() {
        val currentAdvertiser = advertiser
        val currentCallback = advertiseCallback
        if (currentAdvertiser != null && currentCallback != null) {
            try {
                currentAdvertiser.stopAdvertising(currentCallback)
            } catch (_: Exception) {
            }
        }
        advertiseCallback = null
        isAdvertising = false
        isPausedForOffWrist = true
    }

    private fun resumeAdvertisingIfNeeded() {
        if (!isServiceActive || isAdvertising || isStarting) return
        isPausedForOffWrist = false
        startAdvertisingInternal()
    }

    private fun startRfcommServer() {
        if (rfcommServer != null) return
        val server = WatchKeyRfcommServer(this) { isSigningAllowed() }
        rfcommServer = server
        server.start()
    }

    private fun stopRfcommServer() {
        rfcommServer?.stop()
        rfcommServer = null
    }

    private fun startPresenceGating() {
        if (!offBodyRegistered) {
            val manager = getSystemService(SENSOR_SERVICE) as? SensorManager
            sensorManager = manager
            val sensor = manager?.getDefaultSensor(
                Sensor.TYPE_LOW_LATENCY_OFFBODY_DETECT,
                true
            ) ?: manager?.getDefaultSensor(
                Sensor.TYPE_LOW_LATENCY_OFFBODY_DETECT,
                false
            ) ?: manager?.getSensorList(
                Sensor.TYPE_LOW_LATENCY_OFFBODY_DETECT
            )?.firstOrNull()
            offBodySensor = sensor

            if (manager != null && sensor != null) {
                offBodyRegistered = manager.registerListener(
                    offBodySensorListener,
                    sensor,
                    SensorManager.SENSOR_DELAY_NORMAL
                )
                Log.i(
                    "WatchKeyGate",
                    "已注册 LLOB 离腕检测传感器：name=${sensor.name}, registered=$offBodyRegistered"
                )
            } else {
                Log.w("WatchKeyGate", "未检测到 LLOB 传感器，回退为仅 Keyguard 门禁")
            }
        }

        if (!unlockReceiverRegistered) {
            try {
                val filter = IntentFilter().apply {
                    addAction(Intent.ACTION_USER_PRESENT)
                    addAction(Intent.ACTION_SCREEN_ON)
                    addAction(Intent.ACTION_POWER_CONNECTED)
                    addAction(Intent.ACTION_POWER_DISCONNECTED)
                }
                registerReceiver(unlockReceiver, filter)
                unlockReceiverRegistered = true
            } catch (e: Exception) {
                Log.w("WatchKeyGate", "注册亮屏/解锁/充电广播监听失败：${e.message}")
            }
        }
    }

    private fun refreshOffBodySensor() {
        val manager = sensorManager ?: return
        val sensor = offBodySensor ?: return
        try {
            manager.unregisterListener(offBodySensorListener)
            offBodyRegistered = manager.registerListener(
                offBodySensorListener,
                sensor,
                SensorManager.SENSOR_DELAY_NORMAL
            )
        } catch (e: Exception) {
            Log.w("WatchKeyGate", "刷新 LLOB 传感器失败：${e.message}")
        }
    }

    private fun stopPresenceGating() {
        if (offBodyRegistered) {
            try {
                sensorManager?.unregisterListener(offBodySensorListener)
            } catch (_: Exception) {
            }
            offBodyRegistered = false
        }

        if (unlockReceiverRegistered) {
            try {
                unregisterReceiver(unlockReceiver)
            } catch (_: Exception) {
            }
            unlockReceiverRegistered = false
        }
    }

    private fun isSigningAllowed(): Boolean {
        if (!isOnWrist) {
            Log.w("WatchKeyGate", "门禁拒绝：手表处于离腕状态 (LLOB=0)")
            return false
        }

        val keyguard = getSystemService(KEYGUARD_SERVICE) as? KeyguardManager
        if (keyguard != null && keyguard.isDeviceLocked) {
            Log.w("WatchKeyGate", "门禁拒绝：手表处于锁屏锁定状态 (Keyguard locked)")
            return false
        }

        return true
    }

    private fun publishState(
        running: Boolean,
        status: String
    ) {
        runtimeRunning = running
        runtimeStatus = status

        getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
            .edit()
            .putBoolean(KEY_RUNNING, running)
            .putString(KEY_STATUS, status)
            .apply()

        val intent = Intent(ACTION_STATUS).apply {
            setPackage(packageName)
            putExtra(EXTRA_RUNNING, running)
            putExtra(EXTRA_STATUS, status)
        }
        sendBroadcast(intent)
    }

    private fun createNotificationChannel() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            val channel = NotificationChannel(
                CHANNEL_ID,
                "WatchKey 后台广播",
                NotificationManager.IMPORTANCE_LOW
            ).apply {
                description = "WatchKey 正在通过 BLE 与 RFCOMM 等待 Windows 解锁请求"
                setSound(null, null)
                enableVibration(false)
                setShowBadge(false)
            }
            getSystemService(NotificationManager::class.java)
                .createNotificationChannel(channel)
        }
    }

    @Suppress("DEPRECATION")
    private fun buildNotification(message: String): Notification {
        val openAppIntent = Intent(this, MainActivity::class.java).apply {
            addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP)
        }
        val contentPendingIntent = PendingIntent.getActivity(
            this,
            0,
            openAppIntent,
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
        )

        val builder = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            Notification.Builder(this, CHANNEL_ID)
        } else {
            Notification.Builder(this)
        }

        val extras = android.os.Bundle().apply {
            // OPPO ColorOS Watch 官方表盘顶部常驻指示器（Indicator）
            putBoolean("show_heytap_indicator", true)
        }

        return builder
            .setSmallIcon(R.mipmap.ic_launcher)
            .setContentTitle("WatchKey")
            .setContentText(message)
            .setCategory(Notification.CATEGORY_WORKOUT)
            .setExtras(extras)
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setShowWhen(false)
            .setContentIntent(contentPendingIntent)
            .build()
    }

    private fun updateNotification(message: String) {
        val manager = getSystemService(NotificationManager::class.java)
        manager.notify(NOTIFICATION_ID, buildNotification(message))
    }

    override fun onDestroy() {
        stopAllInternal()
        runtimeServiceActive = false
        publishState(false, "后台广播服务已结束")
        super.onDestroy()
    }

    companion object {
        @Volatile
        var runtimeServiceActive = false

        @Volatile
        var runtimeRunning = false

        @Volatile
        var runtimeStatus = "尚未开始广播"

        const val ACTION_START = "com.watchkey.app.action.START_BROADCAST"
        const val ACTION_STOP = "com.watchkey.app.action.STOP_BROADCAST"
        const val ACTION_STATUS = "com.watchkey.app.action.BROADCAST_STATUS"

        const val EXTRA_RUNNING = "extra_running"
        const val EXTRA_STATUS = "extra_status"

        const val PREFS_NAME = "watchkey_service_state"
        const val KEY_RUNNING = "key_running"
        const val KEY_STATUS = "key_status"
        const val KEY_CONFIRM_UNLOCK_POPUP = "key_confirm_unlock_popup"

        const val GATT_SERVICE_UUID = "7d2a0001-8f3b-4c91-a2d0-123456789abc"

        private const val CHANNEL_ID = "watchkey_ble_service"
        private const val NOTIFICATION_ID = 7001
    }
}
