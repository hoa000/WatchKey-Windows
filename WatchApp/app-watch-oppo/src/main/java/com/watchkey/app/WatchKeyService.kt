package com.watchkey.app

import android.app.KeyguardManager
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothManager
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
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.util.Log
import com.watchkey.core.ConfirmationResult
import com.watchkey.core.GateDecision
import com.watchkey.core.PresenceGate
import com.watchkey.core.RfcommPeerEvent
import com.watchkey.core.WatchKeyBleAdvertiser
import com.watchkey.core.WatchKeyKeyManager
import com.watchkey.core.WatchKeyNotifications
import com.watchkey.core.WatchKeyRfcommServer
import com.watchkey.core.WatchKeyScheduleStore
import com.watchkey.core.WatchKeyVaultKeyManager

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
    private val bleBeacon = WatchKeyBleAdvertiser(WatchKeyBleAdvertiser.DEVICE_TYPE_WATCH)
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

    @Volatile
    private var isPcConnected = false

    @Volatile
    private var lastUnlockedAtMs = 0L

    @Volatile
    private var emergencyDisableUntilMs = 0L

    @Volatile
    private var lastEmergencyCompletedAtMs = 0L

    private val uiHandler = Handler(Looper.getMainLooper())
    private val refreshAfterUnlockRunnable = Runnable {
        if (isServiceActive) publishCurrentUiState()
    }
    private val emergencyTimeoutRunnable = Runnable {
        if (emergencyDisableUntilMs > 0L && System.currentTimeMillis() >= emergencyDisableUntilMs) {
            emergencyDisableUntilMs = 0L
            Log.i("WatchKeyEmergency", "紧急解除广播窗口已超时，恢复常规广播")
            if (isServiceActive) {
                restartAdvertisingWithCurrentFlags()
                publishCurrentUiState()
            }
        }
    }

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
                    publishCurrentUiState()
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
                    }
                    publishCurrentUiState()
                }
            } else if (changed && isServiceActive) {
                resumeAdvertisingIfNeeded()
                if (isSigningAllowed()) {
                    startRfcommServer()
                }
                publishCurrentUiState()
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
            publishState(false, "已关闭", buildSubStatus(false), COLOR_GRAY)
            stopForeground(STOP_FOREGROUND_REMOVE)
            stopSelf(startId)
            return START_NOT_STICKY
        }

        if (intent?.action == ACTION_REFRESH_KEEP_ALIVE) {
            if (isServiceActive) {
                promoteToForeground()
                publishCurrentUiState()
            }
            return if (WatchKeyScheduleStore.isKeepAliveEnabled(this)) START_STICKY else START_NOT_STICKY
        }

        if (intent?.action == ACTION_EMERGENCY_DISABLE) {
            if (!promoteToForeground()) {
                failWithoutForeground("启动失败", "前台服务通知创建失败，请检查通知权限")
                stopSelf(startId)
                return START_NOT_STICKY
            }
            activateEmergencyDisableWindow()
            return if (WatchKeyScheduleStore.isKeepAliveEnabled(this)) START_STICKY else START_NOT_STICKY
        }

        if (intent?.action != null && intent.action != ACTION_START) {
            stopSelf(startId)
            return START_NOT_STICKY
        }

        if (!promoteToForeground()) {
            failWithoutForeground("启动失败", "前台服务通知创建失败，请检查通知权限")
            stopSelf(startId)
            return START_NOT_STICKY
        }

        publishState(true, "启动中…", buildSubStatus(true), COLOR_BLUE)
        startBeaconAndRfcomm()
        return if (WatchKeyScheduleStore.isKeepAliveEnabled(this)) START_STICKY else START_NOT_STICKY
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
        } catch (e: Exception) {
            Log.e("WatchKeyService", "startForeground 失败：${e.message}", e)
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
        if (isAdvertising) return

        val currentAdvertiser = advertiser
        if (currentAdvertiser == null) {
            failAndStop("BLE 广播器不可用")
            return
        }

        try {
            bleBeacon.start(
                bleAdvertiser = currentAdvertiser,
                isCharging = !isOnWrist && isCharging(),
                isOnDemand = false,
                isEmergencyDisable = isEmergencyDisablePending(),
                onSuccess = {
                    isAdvertising = true
                    isStarting = false
                    isServiceActive = true
                    isPausedForOffWrist = false
                    WatchKeyNotifications.cancelStartFailure(this)

                    startPresenceGating()
                    startRfcommServer()
                    publishCurrentUiState()
                },
                onFailure = { errorCode ->
                    failAndStop("广播失败", "错误码 $errorCode")
                }
            )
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

    private fun failWithoutForeground(title: String, detail: String) {
        Log.e("WatchKeyService", "服务启动失败（未进入前台）：$title - $detail")
        publishState(false, title, detail, COLOR_RED)
        WatchKeyNotifications.showStartFailure(
            context = this,
            smallIconRes = R.drawable.ic_indicator_watchkey,
            launchActivityClass = MainActivity::class.java,
            title = "服务启动失败",
            detail = "$title：$detail"
        )
    }

    private fun failAndStop(title: String, detail: String = "请检查蓝牙与权限") {
        Log.e("WatchKeyService", "服务启动失败并停止：$title - $detail")
        WatchKeyNotifications.showStartFailure(
            context = this,
            smallIconRes = R.drawable.ic_indicator_watchkey,
            launchActivityClass = MainActivity::class.java,
            title = "服务启动失败",
            detail = if (detail.isBlank()) title else "$title（$detail）"
        )
        stopAllInternal()
        publishState(false, title, detail, COLOR_RED)
        stopForeground(STOP_FOREGROUND_REMOVE)
        stopSelf()
    }

    private fun stopAllInternal() {
        uiHandler.removeCallbacks(emergencyTimeoutRunnable)
        emergencyDisableUntilMs = 0L
        bleBeacon.stop()
        advertiser = null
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
        bleBeacon.stop()
        isAdvertising = false
        isPausedForOffWrist = true
    }

    private fun resumeAdvertisingIfNeeded() {
        if (!isServiceActive || isAdvertising || isStarting) return
        isPausedForOffWrist = false
        startAdvertisingInternal()
    }

    private fun isEmergencyDisablePending(): Boolean {
        return emergencyDisableUntilMs > System.currentTimeMillis()
    }

    private fun restartAdvertisingWithCurrentFlags() {
        if (!isServiceActive) return
        val currentAdvertiser = advertiser ?: return
        isAdvertising = false
        isStarting = false
        try {
            bleBeacon.start(
                bleAdvertiser = currentAdvertiser,
                isCharging = !isOnWrist && isCharging(),
                isOnDemand = false,
                isEmergencyDisable = isEmergencyDisablePending(),
                onSuccess = {
                    isAdvertising = true
                    isPausedForOffWrist = false
                    publishCurrentUiState()
                },
                onFailure = { errorCode ->
                    Log.e("WatchKeyEmergency", "切换广播标志失败：code=$errorCode")
                }
            )
        } catch (e: Exception) {
            Log.e("WatchKeyEmergency", "重启广播异常：${e.message}", e)
        }
    }

    private fun activateEmergencyDisableWindow() {
        emergencyDisableUntilMs = System.currentTimeMillis() + EMERGENCY_WINDOW_MS
        uiHandler.removeCallbacks(emergencyTimeoutRunnable)
        uiHandler.postDelayed(emergencyTimeoutRunnable, EMERGENCY_WINDOW_MS + 200L)
        Log.i("WatchKeyEmergency", "已开启紧急解除广播窗口（${EMERGENCY_WINDOW_MS}ms）")

        if (isServiceActive && advertiser != null) {
            startRfcommServer()
            restartAdvertisingWithCurrentFlags()
            publishCurrentUiState()
        } else {
            publishState(true, "紧急解除中", "正在靠近通知电脑…", COLOR_RED)
            startBeaconAndRfcomm()
        }
    }

    private fun startRfcommServer() {
        if (rfcommServer != null) return
        val gate = object : PresenceGate {
            override fun canSignBase(): Boolean = isSigningAllowed()

            override fun evaluateUnwrap(): GateDecision {
                if (!isSigningAllowed()) return GateDecision.DENY
                val needConfirm = getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
                    .getBoolean(KEY_CONFIRM_UNLOCK_POPUP, false)
                // If hardware lacks LLOB sensor, degrade safely to mandatory tap confirmation.
                return if (needConfirm || !offBodyRegistered) {
                    GateDecision.REQUIRE_USER_CONFIRM
                } else {
                    GateDecision.ALLOW_SILENT
                }
            }

            override fun requestConfirmation(decision: GateDecision, timeoutMs: Long): ConfirmationResult {
                val approved = WatchKeyConfirmCoordinator.requestUserConfirmation(this@WatchKeyService, timeoutMs)
                return ConfirmationResult(
                    approved = approved,
                    responseFlags = if (approved) WatchKeyVaultKeyManager.FLAG_USER_CONFIRMED else 0x00
                )
            }
        }
        val server = WatchKeyRfcommServer(
            context = this,
            gate = gate,
            isEmergencyDisablePending = { isEmergencyDisablePending() },
            onEmergencyDisableConsumed = {
                emergencyDisableUntilMs = 0L
                lastEmergencyCompletedAtMs = System.currentTimeMillis()
                uiHandler.post {
                    uiHandler.removeCallbacks(emergencyTimeoutRunnable)
                    restartAdvertisingWithCurrentFlags()
                    publishCurrentUiState()
                    uiHandler.removeCallbacks(refreshAfterUnlockRunnable)
                    uiHandler.postDelayed(refreshAfterUnlockRunnable, 8_000L)
                }
            },
            onPeerEvent = { ev ->
                when (ev) {
                    RfcommPeerEvent.CONNECTED -> {
                        isPcConnected = true
                        publishCurrentUiState()
                    }
                    RfcommPeerEvent.UNLOCKED -> {
                        lastUnlockedAtMs = System.currentTimeMillis()
                        publishCurrentUiState()
                        uiHandler.removeCallbacks(refreshAfterUnlockRunnable)
                        uiHandler.postDelayed(refreshAfterUnlockRunnable, 8_000L)
                    }
                    RfcommPeerEvent.EMERGENCY_DISABLED -> {
                        lastEmergencyCompletedAtMs = System.currentTimeMillis()
                        publishCurrentUiState()
                    }
                    RfcommPeerEvent.ENROLLED -> {
                        publishCurrentUiState()
                    }
                    RfcommPeerEvent.DISCONNECTED -> {
                        isPcConnected = false
                        publishCurrentUiState()
                    }
                }
            }
        )
        rfcommServer = server
        server.start()
    }

    private fun buildSubStatus(running: Boolean): String {
        val paired = WatchKeyVaultKeyManager.getBoundPcPublicKey(this) != null
        val pcText = if (paired) "已配对" else "未配对"
        if (!running) return "手表待机 · $pcText"
        val watchText = when {
            !isOnWrist && isCharging() -> "离腕充电"
            !isOnWrist -> "离腕省电"
            else -> "在腕"
        }
        return "$watchText · $pcText"
    }

    private fun publishCurrentUiState() {
        if (!isServiceActive) {
            publishState(false, "已关闭", buildSubStatus(false), COLOR_GRAY)
            return
        }
        val recentlyUnlocked = (System.currentTimeMillis() - lastUnlockedAtMs) in 0..8_000L
        val recentlyEmergencyDone = (System.currentTimeMillis() - lastEmergencyCompletedAtMs) in 0..8_000L
        val (title, color) = when {
            isEmergencyDisablePending() -> "紧急解除中" to COLOR_RED
            recentlyEmergencyDone -> "PC已解除" to COLOR_YELLOW
            !isOnWrist && isCharging() -> "充电暂停" to COLOR_BLUE
            !isOnWrist -> "已离腕" to COLOR_YELLOW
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
        updateNotification("$title · $sub")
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
        status: String,
        subStatus: String = buildSubStatus(running),
        dotColor: Int = if (running) COLOR_GREEN else COLOR_GRAY
    ) {
        runtimeRunning = running
        runtimeStatus = status
        runtimeSubStatus = subStatus
        runtimeDotColor = dotColor

        getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
            .edit()
            .putBoolean(KEY_RUNNING, running)
            .putString(KEY_STATUS, status)
            .apply()

        val intent = Intent(ACTION_STATUS).apply {
            setPackage(packageName)
            putExtra(EXTRA_RUNNING, running)
            putExtra(EXTRA_STATUS, status)
            putExtra(EXTRA_SUB_STATUS, subStatus)
            putExtra(EXTRA_DOT_COLOR, dotColor)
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

        return builder
            .setSmallIcon(R.drawable.ic_indicator_watchkey)
            .setContentTitle("WatchKey")
            .setContentText(message)
            .setCategory(Notification.CATEGORY_SERVICE)
            .setPriority(Notification.PRIORITY_LOW)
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
        uiHandler.removeCallbacks(refreshAfterUnlockRunnable)
        stopAllInternal()
        runtimeServiceActive = false
        publishState(false, "已关闭", buildSubStatus(false), COLOR_GRAY)
        super.onDestroy()
    }

    companion object {
        const val COLOR_GREEN = 0xFF33B054.toInt()
        const val COLOR_BLUE = 0xFF1F8AFD.toInt()
        const val COLOR_YELLOW = 0xFFFAC637.toInt()
        const val COLOR_RED = 0xFFED4735.toInt()
        const val COLOR_GRAY = 0xFF888888.toInt()

        @Volatile
        var runtimeServiceActive = false

        @Volatile
        var runtimeRunning = false

        @Volatile
        var runtimeStatus = "已关闭"

        @Volatile
        var runtimeSubStatus = "未运行"

        @Volatile
        var runtimeDotColor = COLOR_GRAY

        const val ACTION_START = "com.watchkey.app.action.START_BROADCAST"
        const val ACTION_STOP = "com.watchkey.app.action.STOP_BROADCAST"
        const val ACTION_EMERGENCY_DISABLE = "com.watchkey.app.action.EMERGENCY_DISABLE"
        const val ACTION_REFRESH_KEEP_ALIVE = "com.watchkey.app.action.REFRESH_KEEP_ALIVE"
        const val ACTION_STATUS = "com.watchkey.app.action.BROADCAST_STATUS"
        private const val EMERGENCY_WINDOW_MS = 60_000L

        const val EXTRA_RUNNING = "extra_running"
        const val EXTRA_STATUS = "extra_status"
        const val EXTRA_SUB_STATUS = "extra_sub_status"
        const val EXTRA_DOT_COLOR = "extra_dot_color"

        const val PREFS_NAME = "watchkey_service_state"
        const val KEY_RUNNING = "key_running"
        const val KEY_STATUS = "key_status"
        const val KEY_CONFIRM_UNLOCK_POPUP = "key_confirm_unlock_popup"

        const val GATT_SERVICE_UUID = "7d2a0001-8f3b-4c91-a2d0-123456789abc"

        private const val CHANNEL_ID = "watchkey_ble_service"
        private const val NOTIFICATION_ID = 7001
    }
}
