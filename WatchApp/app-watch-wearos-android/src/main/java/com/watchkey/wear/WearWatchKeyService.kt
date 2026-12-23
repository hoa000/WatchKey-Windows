package com.watchkey.wear

import android.app.KeyguardManager
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.Service
import android.bluetooth.BluetoothManager
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.ServiceInfo
import android.hardware.Sensor
import android.hardware.SensorEvent
import android.hardware.SensorEventListener
import android.hardware.SensorManager
import android.os.BatteryManager
import android.os.Build
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import com.watchkey.core.ConfirmationResult
import com.watchkey.core.GateDecision
import com.watchkey.core.PresenceGate
import com.watchkey.core.RfcommPeerEvent
import com.watchkey.core.WatchKeyBleAdvertiser
import com.watchkey.core.WatchKeyNotifications
import com.watchkey.core.WatchKeyRfcommServer
import com.watchkey.core.WatchKeyScheduleStore
import com.watchkey.core.WatchKeyVaultKeyManager

/**
 * 通用 Android / Wear OS 手表前台服务（零厂商依赖）。
 * 自动探测 LLOB 离腕传感器；无传感器机型自动降级为「Keyguard 未锁屏 + 强制轻触确认」。
 */
class WearWatchKeyService : Service() {

    private val bleBeacon = WatchKeyBleAdvertiser(WatchKeyBleAdvertiser.DEVICE_TYPE_WATCH)
    private var rfcommServer: WatchKeyRfcommServer? = null
    private var sensorManager: SensorManager? = null
    private var offBodyRegistered = false

    @Volatile
    private var isOnWrist = true

    @Volatile
    private var isRunning = false

    @Volatile
    private var isPcConnected = false

    @Volatile
    private var lastUnlockedAtMs = 0L

    @Volatile
    private var emergencyDisableUntilMs = 0L

    @Volatile
    private var lastEmergencyCompletedAtMs = 0L

    private val uiHandler = Handler(Looper.getMainLooper())
    private val refreshAfterUnlock = Runnable { if (isRunning) publishCurrentState() }
    private val emergencyTimeoutRunnable = Runnable {
        if (emergencyDisableUntilMs > 0L && System.currentTimeMillis() >= emergencyDisableUntilMs) {
            emergencyDisableUntilMs = 0L
            if (isRunning) {
                restartBleWithCurrentFlags()
                publishCurrentState()
            }
        }
    }

    private val offBodyListener = object : SensorEventListener {
        override fun onSensorChanged(event: SensorEvent) {
            if (event.sensor.type == Sensor.TYPE_LOW_LATENCY_OFFBODY_DETECT && event.values.isNotEmpty()) {
                isOnWrist = event.values[0] != 0.0f
                if (isRunning) publishCurrentState()
            }
        }
        override fun onAccuracyChanged(sensor: Sensor?, accuracy: Int) {}
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        if (intent?.action == ACTION_STOP) {
            stopAll()
            publishState(false, "已关闭", buildSubStatus(false), COLOR_GRAY)
            stopForeground(STOP_FOREGROUND_REMOVE)
            stopSelf(startId)
            return START_NOT_STICKY
        }

        if (intent?.action == ACTION_REFRESH_KEEP_ALIVE) {
            return if (WatchKeyScheduleStore.isKeepAliveEnabled(this)) START_STICKY else START_NOT_STICKY
        }

        ensureChannel()
        val keepAlive = WatchKeyScheduleStore.isKeepAliveEnabled(this)
        val notif = Notification.Builder(this, CHANNEL_ID)
            .setSmallIcon(android.R.drawable.stat_sys_data_bluetooth)
            .setContentTitle("WatchKey")
            .setContentText(if (keepAlive) "强力后台保活运行中" else "已就绪")
            .setCategory(Notification.CATEGORY_SERVICE)
            .setPriority(Notification.PRIORITY_LOW)
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setShowWhen(false)
            .build()

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            startForeground(NOTIF_ID, notif, ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE)
        } else {
            startForeground(NOTIF_ID, notif)
        }

        if (intent?.action == ACTION_EMERGENCY_DISABLE) {
            emergencyDisableUntilMs = System.currentTimeMillis() + EMERGENCY_WINDOW_MS
            uiHandler.removeCallbacks(emergencyTimeoutRunnable)
            uiHandler.postDelayed(emergencyTimeoutRunnable, EMERGENCY_WINDOW_MS + 200L)
        }

        startSensorAndBle()
        return if (keepAlive) START_STICKY else START_NOT_STICKY
    }

    private fun isChargingNow(): Boolean {
        return try {
            val bs = registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED))
            (bs?.getIntExtra(BatteryManager.EXTRA_PLUGGED, 0) ?: 0) != 0
        } catch (_: Exception) {
            false
        }
    }

    private fun startSensorAndBle() {
        val sm = getSystemService(SENSOR_SERVICE) as? SensorManager
        sensorManager = sm
        val sensor = sm?.getDefaultSensor(Sensor.TYPE_LOW_LATENCY_OFFBODY_DETECT, true)
            ?: sm?.getDefaultSensor(Sensor.TYPE_LOW_LATENCY_OFFBODY_DETECT, false)
        if (sm != null && sensor != null) {
            offBodyRegistered = sm.registerListener(offBodyListener, sensor, SensorManager.SENSOR_DELAY_NORMAL)
        }

        val btMgr = getSystemService(BLUETOOTH_SERVICE) as? BluetoothManager
        val adapter = btMgr?.adapter
        if (adapter == null || !adapter.isEnabled) {
            val reason = "请先打开手表蓝牙"
            android.util.Log.e("WearWatchKeyService", "服务启动失败：$reason")
            WatchKeyNotifications.showStartFailure(
                context = this,
                smallIconRes = android.R.drawable.stat_sys_data_bluetooth,
                launchActivityClass = WearMainActivity::class.java,
                title = "服务启动失败",
                detail = reason
            )
            publishState(false, "蓝牙未开", reason, COLOR_RED)
            stopForeground(STOP_FOREGROUND_REMOVE)
            stopSelf()
            return
        }
        val adv = adapter.bluetoothLeAdvertiser
        if (adv == null) {
            val reason = "当前设备不支持 BLE 广播"
            android.util.Log.e("WearWatchKeyService", "服务启动失败：$reason")
            WatchKeyNotifications.showStartFailure(
                context = this,
                smallIconRes = android.R.drawable.stat_sys_data_bluetooth,
                launchActivityClass = WearMainActivity::class.java,
                title = "服务启动失败",
                detail = reason
            )
            publishState(false, "启动失败", reason, COLOR_RED)
            stopForeground(STOP_FOREGROUND_REMOVE)
            stopSelf()
            return
        }

        bleBeacon.start(
            bleAdvertiser = adv,
            isCharging = !isOnWrist && isChargingNow(),
            isEmergencyDisable = isEmergencyDisablePending(),
            onSuccess = {
                isRunning = true
                WatchKeyNotifications.cancelStartFailure(this)
                startRfcomm()
                publishCurrentState()
            },
            onFailure = { code ->
                val detail = "BLE 广播失败，错误码 $code"
                android.util.Log.e("WearWatchKeyService", detail)
                WatchKeyNotifications.showStartFailure(
                    context = this,
                    smallIconRes = android.R.drawable.stat_sys_data_bluetooth,
                    launchActivityClass = WearMainActivity::class.java,
                    title = "服务启动失败",
                    detail = detail
                )
                publishState(false, "广播失败", "错误码 $code", COLOR_RED)
                stopForeground(STOP_FOREGROUND_REMOVE)
                stopSelf()
            }
        )
    }

    private fun isEmergencyDisablePending(): Boolean = emergencyDisableUntilMs > System.currentTimeMillis()

    private fun restartBleWithCurrentFlags() {
        val btMgr = getSystemService(BLUETOOTH_SERVICE) as? BluetoothManager
        val adv = btMgr?.adapter?.bluetoothLeAdvertiser ?: return
        bleBeacon.start(
            bleAdvertiser = adv,
            isCharging = !isOnWrist && isChargingNow(),
            isEmergencyDisable = isEmergencyDisablePending(),
            onSuccess = { publishCurrentState() },
            onFailure = {}
        )
    }

    private fun startRfcomm() {
        if (rfcommServer != null) return
        val gate = object : PresenceGate {
            override fun canSignBase(): Boolean {
                if (offBodyRegistered && !isOnWrist) return false
                val kg = getSystemService(KEYGUARD_SERVICE) as? KeyguardManager
                return kg == null || !kg.isDeviceLocked
            }

            override fun evaluateUnwrap(): GateDecision {
                if (!canSignBase()) return GateDecision.DENY
                val needConfirm = getSharedPreferences(WatchKeyVaultKeyManager.PREFS_NAME, MODE_PRIVATE)
                    .getBoolean(KEY_CONFIRM_POPUP, false)
                return if (!offBodyRegistered || needConfirm) {
                    GateDecision.REQUIRE_USER_CONFIRM
                } else {
                    GateDecision.ALLOW_SILENT
                }
            }

            override fun requestConfirmation(decision: GateDecision, timeoutMs: Long): ConfirmationResult {
                val ok = WearConfirmCoordinator.requestUserConfirmation(this@WearWatchKeyService, timeoutMs)
                return ConfirmationResult(ok, if (ok) WatchKeyVaultKeyManager.FLAG_USER_CONFIRMED else 0x00)
            }
        }
        val srv = WatchKeyRfcommServer(
            context = this,
            gate = gate,
            isEmergencyDisablePending = { isEmergencyDisablePending() },
            onEmergencyDisableConsumed = {
                emergencyDisableUntilMs = 0L
                lastEmergencyCompletedAtMs = System.currentTimeMillis()
                uiHandler.post {
                    uiHandler.removeCallbacks(emergencyTimeoutRunnable)
                    restartBleWithCurrentFlags()
                    publishCurrentState()
                    uiHandler.removeCallbacks(refreshAfterUnlock)
                    uiHandler.postDelayed(refreshAfterUnlock, 8_000L)
                }
            },
            onPeerEvent = { ev ->
                when (ev) {
                    RfcommPeerEvent.CONNECTED -> {
                        isPcConnected = true
                        publishCurrentState()
                    }
                    RfcommPeerEvent.UNLOCKED -> {
                        lastUnlockedAtMs = System.currentTimeMillis()
                        publishCurrentState()
                        uiHandler.removeCallbacks(refreshAfterUnlock)
                        uiHandler.postDelayed(refreshAfterUnlock, 8_000L)
                    }
                    RfcommPeerEvent.EMERGENCY_DISABLED -> {
                        lastEmergencyCompletedAtMs = System.currentTimeMillis()
                        publishCurrentState()
                    }
                    RfcommPeerEvent.ENROLLED -> publishCurrentState()
                    RfcommPeerEvent.DISCONNECTED -> {
                        isPcConnected = false
                        publishCurrentState()
                    }
                }
            }
        )
        rfcommServer = srv
        srv.start()
    }

    private fun buildSubStatus(running: Boolean): String {
        val paired = WatchKeyVaultKeyManager.getBoundPcPublicKey(this) != null
        val pcText = if (paired) "已配对" else "未配对"
        if (!running) return "手表待机 · $pcText"
        val watchText = when {
            offBodyRegistered && !isOnWrist && isChargingNow() -> "离腕充电"
            offBodyRegistered && !isOnWrist -> "已离腕"
            !offBodyRegistered -> "需轻触"
            else -> "在腕"
        }
        return "$watchText · $pcText"
    }

    private fun publishCurrentState() {
        val recentlyUnlocked = (System.currentTimeMillis() - lastUnlockedAtMs) in 0..8_000L
        val recentlyEmergencyDone = (System.currentTimeMillis() - lastEmergencyCompletedAtMs) in 0..8_000L
        val (title, color) = when {
            isEmergencyDisablePending() -> "紧急解除中" to COLOR_RED
            recentlyEmergencyDone -> "PC已解除" to COLOR_YELLOW
            offBodyRegistered && !isOnWrist && isChargingNow() -> "充电暂停" to COLOR_BLUE
            offBodyRegistered && !isOnWrist -> "已离腕" to COLOR_YELLOW
            recentlyUnlocked -> "刚刚解锁" to COLOR_GREEN
            isPcConnected -> "电脑已连" to COLOR_BLUE
            else -> "已就绪" to COLOR_GREEN
        }
        val sub = when {
            isEmergencyDisablePending() -> "请靠近电脑等待生效"
            recentlyEmergencyDone -> "可在电脑控制面板恢复"
            else -> buildSubStatus(true)
        }
        publishState(true, title, sub, color)
    }

    private fun publishState(running: Boolean, status: String, sub: String, color: Int) {
        runtimeRunning = running
        runtimeStatus = status
        runtimeSubStatus = sub
        runtimeDotColor = color
        sendBroadcast(Intent(ACTION_STATUS).apply {
            setPackage(packageName)
            putExtra(EXTRA_RUNNING, running)
            putExtra(EXTRA_STATUS, status)
            putExtra(EXTRA_SUB_STATUS, sub)
            putExtra(EXTRA_DOT_COLOR, color)
        })
    }

    private fun stopAll() {
        uiHandler.removeCallbacks(refreshAfterUnlock)
        uiHandler.removeCallbacks(emergencyTimeoutRunnable)
        emergencyDisableUntilMs = 0L
        isRunning = false
        isPcConnected = false
        bleBeacon.stop()
        rfcommServer?.stop()
        rfcommServer = null
        if (offBodyRegistered) {
            sensorManager?.unregisterListener(offBodyListener)
            offBodyRegistered = false
        }
    }

    private fun ensureChannel() {
        val ch = NotificationChannel(CHANNEL_ID, "WatchKey", NotificationManager.IMPORTANCE_LOW)
        getSystemService(NotificationManager::class.java).createNotificationChannel(ch)
    }

    override fun onDestroy() {
        stopAll()
        super.onDestroy()
    }

    companion object {
        const val COLOR_GREEN = 0xFF33B054.toInt()
        const val COLOR_BLUE = 0xFF1F8AFD.toInt()
        const val COLOR_YELLOW = 0xFFFAC637.toInt()
        const val COLOR_RED = 0xFFED4735.toInt()
        const val COLOR_GRAY = 0xFF888888.toInt()

        @Volatile var runtimeRunning = false
        @Volatile var runtimeStatus = "已关闭"
        @Volatile var runtimeSubStatus = "未运行"
        @Volatile var runtimeDotColor = COLOR_GRAY

        const val ACTION_START = "com.watchkey.wear.START"
        const val ACTION_STOP = "com.watchkey.wear.STOP"
        const val ACTION_EMERGENCY_DISABLE = "com.watchkey.wear.EMERGENCY_DISABLE"
        const val ACTION_REFRESH_KEEP_ALIVE = "com.watchkey.wear.REFRESH_KEEP_ALIVE"
        const val ACTION_STATUS = "com.watchkey.wear.STATUS"
        private const val EMERGENCY_WINDOW_MS = 60_000L
        const val EXTRA_RUNNING = "extra_running"
        const val EXTRA_STATUS = "extra_status"
        const val EXTRA_SUB_STATUS = "extra_sub_status"
        const val EXTRA_DOT_COLOR = "extra_dot_color"
        const val KEY_CONFIRM_POPUP = "key_confirm_unlock_popup"
        private const val CHANNEL_ID = "watchkey_wear_channel"
        private const val NOTIF_ID = 7002
    }
}
