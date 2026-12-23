
package com.watchkey.app

import android.Manifest
import android.app.Activity
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.graphics.drawable.GradientDrawable
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.PowerManager
import android.provider.Settings
import android.util.TypedValue
import android.view.View
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import com.heytap.wearable.support.widget.HeyDialog
import com.heytap.wearable.support.widget.HeyMainTitleBar
import com.heytap.wearable.support.widget.HeyShapeButton
import com.heytap.wearable.support.widget.HeySwitch
import com.heytap.wearable.support.widget.HeyToast
import com.watchkey.core.WatchKeyKeyManager
import com.watchkey.core.WatchKeyScheduleConfig
import com.watchkey.core.WatchKeyScheduleManager
import com.watchkey.core.WatchKeyScheduleStore
import com.watchkey.core.WatchKeyVaultKeyManager
import androidx.core.content.ContextCompat

class MainActivity : Activity() {

    private lateinit var statusDot: View
    private lateinit var statusText: TextView
    private lateinit var subStatusText: TextView
    private lateinit var startButton: HeyShapeButton
    private lateinit var confirmPopupSwitch: HeySwitch
    private lateinit var keepAliveSwitch: HeySwitch
    private lateinit var keepAliveSubText: TextView
    private lateinit var scheduleSwitch: HeySwitch
    private lateinit var scheduleRangeText: TextView
    private lateinit var emergencyDisableButton: HeyShapeButton

    private var emergencyDialog: HeyDialog? = null
    private var receiverRegistered = false
    private var isBroadcastRunning = false
    private var pendingEmergencyAfterPerm = false
    private var suppressScheduleListener = false

    private val statusReceiver = object : BroadcastReceiver() {

        override fun onReceive(
            context: Context?,
            intent: Intent?
        ) {
            if (intent?.action != WatchKeyService.ACTION_STATUS) return

            val status = intent.getStringExtra(WatchKeyService.EXTRA_STATUS) ?: "状态未知"
            val subStatus = intent.getStringExtra(WatchKeyService.EXTRA_SUB_STATUS) ?: ""
            val running = intent.getBooleanExtra(WatchKeyService.EXTRA_RUNNING, false)
            val dotColor = intent.getIntExtra(
                WatchKeyService.EXTRA_DOT_COLOR,
                if (running) WatchKeyService.COLOR_GREEN else WatchKeyService.COLOR_GRAY
            )

            renderStatus(status, subStatus, running, dotColor)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        setContentView(R.layout.activity_main)

        findViewById<HeyMainTitleBar>(R.id.title_bar)
            .titleTextView
            .setTextSize(
                TypedValue.COMPLEX_UNIT_SP,
                14f
            )

        statusDot = findViewById(R.id.view_status_dot)
        statusText = findViewById(R.id.tv_status)
        subStatusText = findViewById(R.id.tv_sub_status)
        startButton = findViewById(R.id.btn_start)
        confirmPopupSwitch = findViewById(R.id.switch_confirm_popup)
        keepAliveSwitch = findViewById(R.id.switch_keep_alive)
        keepAliveSubText = findViewById(R.id.tv_keep_alive_sub)
        scheduleSwitch = findViewById(R.id.switch_schedule)
        scheduleRangeText = findViewById(R.id.tv_schedule_range)
        emergencyDisableButton = findViewById(R.id.btn_emergency_disable)

        // 按实机表盘高度精确锁定首屏与次屏，保证未下滑时不露出下方卡片
        val screenHeightPx = resources.displayMetrics.heightPixels
        findViewById<View>(R.id.page_primary).layoutParams =
            findViewById<View>(R.id.page_primary).layoutParams.apply { height = screenHeightPx }
        findViewById<View>(R.id.page_secondary).minimumHeight = screenHeightPx

        // 支持旋转表冠滚动主页面
        val mainScroll = findViewById<ScrollView>(R.id.main_scroll)
        mainScroll.requestFocus()
        findViewById<View>(R.id.tv_scroll_hint).setOnClickListener {
            mainScroll.smoothScrollTo(0, screenHeightPx)
        }

        // 整行卡片点击也可切换解锁确认开关
        findViewById<View>(R.id.row_confirm_popup).setOnClickListener {
            confirmPopupSwitch.isChecked = !confirmPopupSwitch.isChecked
        }

        // 后台保活开关
        keepAliveSwitch.isChecked = WatchKeyScheduleStore.isKeepAliveEnabled(this)
        updateKeepAliveUi()
        findViewById<View>(R.id.row_keep_alive).setOnClickListener {
            keepAliveSwitch.isChecked = !keepAliveSwitch.isChecked
        }
        keepAliveSwitch.setOnCheckedChangeListener { _, isChecked ->
            WatchKeyScheduleStore.setKeepAliveEnabled(this, isChecked)
            updateKeepAliveUi()
            if (isChecked) {
                requestIgnoreBatteryOptimizationsIfNeeded()
            }
            if (WatchKeyService.runtimeServiceActive) {
                try {
                    startService(
                        Intent(this, WatchKeyService::class.java).apply {
                            action = WatchKeyService.ACTION_REFRESH_KEEP_ALIVE
                        }
                    )
                } catch (_: Exception) {
                }
            }
        }

        // 定时运行总开关与时段设置
        val initSchedule = WatchKeyScheduleStore.loadSchedule(this)
        scheduleSwitch.isChecked = initSchedule.enabled
        renderScheduleUi(initSchedule)
        if (initSchedule.enabled) {
            // 防止覆盖安装或系统异常清除闹钟后，打开 App 仍处于无闹钟状态
            WatchKeyScheduleManager.syncAlarms(this, WatchKeyScheduleReceiver::class.java)
        }
        findViewById<View>(R.id.row_schedule_toggle).setOnClickListener {
            scheduleSwitch.isChecked = !scheduleSwitch.isChecked
        }
        scheduleSwitch.setOnCheckedChangeListener { _, isChecked ->
            if (suppressScheduleListener) return@setOnCheckedChangeListener
            val updated = WatchKeyScheduleStore.loadSchedule(this).copy(enabled = isChecked)
            WatchKeyScheduleStore.saveSchedule(this, updated)
            WatchKeyScheduleManager.syncAlarms(this, WatchKeyScheduleReceiver::class.java)
            renderScheduleUi(updated)
            if (isChecked) {
                requestIgnoreBatteryOptimizationsIfNeeded()
            }
            HeyToast.showToast(
                applicationContext,
                if (isChecked) "定时已开启 ${updated.formatRange()}" else "定时运行已关闭",
                Toast.LENGTH_SHORT
            )
        }
        findViewById<View>(R.id.row_schedule_time).setOnClickListener {
            startActivity(Intent(this, ScheduleTimeActivity::class.java))
        }

        val prefs = getSharedPreferences(WatchKeyService.PREFS_NAME, MODE_PRIVATE)
        confirmPopupSwitch.isChecked = prefs.getBoolean(
            WatchKeyService.KEY_CONFIRM_UNLOCK_POPUP,
            false
        )
        confirmPopupSwitch.setOnCheckedChangeListener { _, isChecked ->
            prefs.edit()
                .putBoolean(WatchKeyService.KEY_CONFIRM_UNLOCK_POPUP, isChecked)
                .apply()
            android.util.Log.i("WatchKeyConfirm", "解锁确认弹窗开关已更新：$isChecked")
        }

        initDeviceIdentity()

        // 一个按钮完成广播启动和停止
        startButton.setOnClickListener {
            if (isBroadcastRunning) {
                requestStop()
            } else {
                pendingEmergencyAfterPerm = false
                requestPermissionsAndStart()
            }
        }

        emergencyDisableButton.setOnClickListener {
            showEmergencyDisableConfirmDialog()
        }

        renderStatus("已关闭", defaultSubStatus(), false, WatchKeyService.COLOR_GRAY)

        if (intent?.getBooleanExtra("open_schedule", false) == true) {
            startActivity(Intent(this, ScheduleTimeActivity::class.java))
        }
    }

    override fun onStart() {
        super.onStart()

        val filter = IntentFilter(
            WatchKeyService.ACTION_STATUS
        )

        ContextCompat.registerReceiver(
            this,
            statusReceiver,
            filter,
            ContextCompat.RECEIVER_NOT_EXPORTED
        )

        receiverRegistered = true

        restoreStatus()
        updateKeepAliveUi()
        val latestSchedule = WatchKeyScheduleStore.loadSchedule(this)
        suppressScheduleListener = true
        scheduleSwitch.isChecked = latestSchedule.enabled
        suppressScheduleListener = false
        renderScheduleUi(latestSchedule)
    }

    override fun onStop() {
        if (receiverRegistered) {
            unregisterReceiver(statusReceiver)
            receiverRegistered = false
        }

        super.onStop()
    }

    override fun onDestroy() {
        emergencyDialog?.dismiss()
        emergencyDialog = null
        super.onDestroy()
    }

    private fun requestPermissionsAndStart() {
        val permissions = mutableListOf<String>()

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {

            if (
                checkSelfPermission(
                    Manifest.permission.BLUETOOTH_ADVERTISE
                ) != PackageManager.PERMISSION_GRANTED
            ) {
                permissions.add(
                    Manifest.permission.BLUETOOTH_ADVERTISE
                )
            }

            if (
                checkSelfPermission(
                    Manifest.permission.BLUETOOTH_CONNECT
                ) != PackageManager.PERMISSION_GRANTED
            ) {
                permissions.add(
                    Manifest.permission.BLUETOOTH_CONNECT
                )
            }

            if (
                checkSelfPermission(
                    Manifest.permission.BLUETOOTH_SCAN
                ) != PackageManager.PERMISSION_GRANTED
            ) {
                permissions.add(
                    Manifest.permission.BLUETOOTH_SCAN
                )
            }
        } else if (
            checkSelfPermission(
                Manifest.permission.ACCESS_FINE_LOCATION
            ) != PackageManager.PERMISSION_GRANTED
        ) {
            permissions.add(
                Manifest.permission.ACCESS_FINE_LOCATION
            )
        }

        if (
            Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU &&
            checkSelfPermission(
                Manifest.permission.POST_NOTIFICATIONS
            ) != PackageManager.PERMISSION_GRANTED
        ) {
            permissions.add(
                Manifest.permission.POST_NOTIFICATIONS
            )
        }

        if (permissions.isNotEmpty()) {
            requestPermissions(
                permissions.toTypedArray(),
                REQUEST_PERMISSIONS
            )
        } else if (pendingEmergencyAfterPerm) {
            pendingEmergencyAfterPerm = false
            triggerEmergencyDisableService()
        } else {
            startWatchKeyService()
        }
    }

    @Deprecated("使用系统权限回调，兼容当前 Activity 写法")
    override fun onRequestPermissionsResult(
        requestCode: Int,
        permissions: Array<out String>,
        grantResults: IntArray
    ) {
        super.onRequestPermissionsResult(
            requestCode,
            permissions,
            grantResults
        )

        if (requestCode != REQUEST_PERMISSIONS) return

        if (hasBluetoothPermissions()) {
            if (pendingEmergencyAfterPerm) {
                pendingEmergencyAfterPerm = false
                triggerEmergencyDisableService()
            } else {
                startWatchKeyService()
            }
        } else {
            pendingEmergencyAfterPerm = false
            renderStatus("无权限", "请授予蓝牙权限", false, WatchKeyService.COLOR_RED)
        }
    }

    private fun hasBluetoothPermissions(): Boolean {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.S) {
            return checkSelfPermission(
                Manifest.permission.ACCESS_FINE_LOCATION
            ) == PackageManager.PERMISSION_GRANTED
        }

        val advertiseGranted =
            checkSelfPermission(
                Manifest.permission.BLUETOOTH_ADVERTISE
            ) == PackageManager.PERMISSION_GRANTED

        val connectGranted =
            checkSelfPermission(
                Manifest.permission.BLUETOOTH_CONNECT
            ) == PackageManager.PERMISSION_GRANTED

        val scanGranted =
            checkSelfPermission(
                Manifest.permission.BLUETOOTH_SCAN
            ) == PackageManager.PERMISSION_GRANTED

        return advertiseGranted && connectGranted && scanGranted
    }

    private fun startWatchKeyService() {
        val intent = Intent(
            this,
            WatchKeyService::class.java
        ).apply {
            action = WatchKeyService.ACTION_START
        }

        try {
            ContextCompat.startForegroundService(
                this,
                intent
            )

            renderStatus("启动中…", defaultSubStatus(), false, WatchKeyService.COLOR_BLUE, true)

        } catch (e: Exception) {
            renderStatus("启动失败", e.message ?: "请重试", false, WatchKeyService.COLOR_RED)
        }
    }

    private fun requestStop() {
        val intent = Intent(
            this,
            WatchKeyService::class.java
        ).apply {
            action = WatchKeyService.ACTION_STOP
        }

        try {
            startService(intent)
            renderStatus("关闭中…", defaultSubStatus(), true, WatchKeyService.COLOR_GRAY, true)
        } catch (e: Exception) {
            renderStatus("关闭失败", e.message ?: "请重试", true, WatchKeyService.COLOR_RED)
        }
    }

    private fun showEmergencyDisableConfirmDialog() {
        emergencyDialog?.dismiss()
        val built = HeyDialog.HeyBuilder(this)
            .setContentViewStyle(HeyDialog.STYLE_TITLE_CONTENT)
            .setTitle("紧急解除 PC？")
            .setMessage("将移除电脑锁屏组件并暂停自动锁屏，之后可在电脑控制面板一键恢复")
            .setButtonOrientation(LinearLayout.HORIZONTAL)
            .setIsRound(resources.configuration.isScreenRound)
            .setSwipeEnable(true)
            .setImageNegativeButton(null) {
                emergencyDialog?.dismiss()
                emergencyDialog = null
            }
            .setImagePositiveButton(null) {
                emergencyDialog?.dismiss()
                emergencyDialog = null
                pendingEmergencyAfterPerm = true
                requestPermissionsAndStart()
            }
            .create()
        emergencyDialog = built
        built.show()
    }

    private fun isIgnoringBatteryOpt(): Boolean {
        val pm = getSystemService(POWER_SERVICE) as? PowerManager ?: return false
        return pm.isIgnoringBatteryOptimizations(packageName)
    }

    private fun updateKeepAliveUi() {
        val enabled = WatchKeyScheduleStore.isKeepAliveEnabled(this)
        keepAliveSubText.text = when {
            !enabled -> "轻量模式 · 更省电"
            isIgnoringBatteryOpt() -> "强保活 · 已忽略优化"
            else -> "表盘指示器 · 强保活"
        }
    }

    private fun requestIgnoreBatteryOptimizationsIfNeeded() {
        if (isIgnoringBatteryOpt()) return
        try {
            val intent = Intent(Settings.ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS).apply {
                data = Uri.parse("package:$packageName")
            }
            startActivity(intent)
        } catch (_: Exception) {
            try {
                startActivity(Intent(Settings.ACTION_IGNORE_BATTERY_OPTIMIZATION_SETTINGS))
            } catch (_: Exception) {
            }
        }
    }

    private fun renderScheduleUi(cfg: WatchKeyScheduleConfig) {
        scheduleRangeText.text = cfg.formatRange()
    }

    private fun triggerEmergencyDisableService() {
        val intent = Intent(
            this,
            WatchKeyService::class.java
        ).apply {
            action = WatchKeyService.ACTION_EMERGENCY_DISABLE
        }
        try {
            ContextCompat.startForegroundService(this, intent)
            renderStatus("紧急解除中", "请靠近电脑等待确认", true, WatchKeyService.COLOR_RED)
        } catch (e: Exception) {
            renderStatus("指令失败", e.message ?: "请重试", isBroadcastRunning, WatchKeyService.COLOR_RED)
        }
    }

    private fun defaultSubStatus(): String {
        val paired = WatchKeyVaultKeyManager.getBoundPcPublicKey(this) != null
        return if (paired) "手表待机 · 已配对" else "手表待机 · 未配对"
    }

    /**
     * 静默初始化本机身份密钥并在日志中记录设备指纹（不在手表界面显示）。
     */
    private fun initDeviceIdentity() {
        try {
            val fingerprint = WatchKeyKeyManager.getFingerprint()
            android.util.Log.i(
                "WatchKeyIdentity",
                "设备身份指纹：$fingerprint"
            )
        } catch (e: Exception) {
            android.util.Log.e(
                "WatchKeyIdentity",
                "身份密钥初始化失败",
                e
            )
        }
    }

    private fun restoreStatus() {
        if (WatchKeyService.runtimeServiceActive) {
            renderStatus(
                WatchKeyService.runtimeStatus,
                WatchKeyService.runtimeSubStatus,
                WatchKeyService.runtimeRunning,
                WatchKeyService.runtimeDotColor
            )
        } else {
            renderStatus("已关闭", defaultSubStatus(), false, WatchKeyService.COLOR_GRAY)
        }
    }

    private fun renderStatus(
        status: String,
        subStatus: String,
        running: Boolean,
        dotColor: Int,
        busy: Boolean = false
    ) {
        statusText.text = status
        subStatusText.text = subStatus
        (statusDot.background?.mutate() as? GradientDrawable)?.setColor(dotColor)

        isBroadcastRunning = running
        startButton.setText(if (running) "关闭" else "开启")
        startButton.isEnabled = !busy
    }

    companion object {
        private const val REQUEST_PERMISSIONS = 1001
    }
}
