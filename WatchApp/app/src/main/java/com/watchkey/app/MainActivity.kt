
package com.watchkey.app

import android.Manifest
import android.app.Activity
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.os.Build
import android.os.Bundle
import android.util.TypedValue
import android.widget.TextView
import com.heytap.wearable.support.widget.HeyMainTitleBar
import com.heytap.wearable.support.widget.HeyShapeButton
import com.heytap.wearable.support.widget.HeySwitch
import androidx.core.content.ContextCompat

class MainActivity : Activity() {

    private lateinit var statusText: TextView
    private lateinit var startButton: HeyShapeButton
    private lateinit var confirmPopupSwitch: HeySwitch

    private var receiverRegistered = false
    private var isBroadcastRunning = false

    private val statusReceiver = object : BroadcastReceiver() {

        override fun onReceive(
            context: Context?,
            intent: Intent?
        ) {
            if (intent?.action != WatchKeyService.ACTION_STATUS) return

            val status = intent.getStringExtra(
                WatchKeyService.EXTRA_STATUS
            ) ?: "状态未知"

            val running = intent.getBooleanExtra(
                WatchKeyService.EXTRA_RUNNING,
                false
            )

            renderStatus(status, running)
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

        statusText = findViewById(R.id.tv_status)
        startButton = findViewById(R.id.btn_start)
        confirmPopupSwitch = findViewById(R.id.switch_confirm_popup)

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
                requestPermissionsAndStart()
            }
        }

        renderStatus("读取广播状态…", false, true)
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
    }

    override fun onStop() {
        if (receiverRegistered) {
            unregisterReceiver(statusReceiver)
            receiverRegistered = false
        }

        super.onStop()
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
            startWatchKeyService()
        } else {
            renderStatus(
                "请授予附近设备/蓝牙权限后再开始广播",
                false
            )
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

            renderStatus(
                "正在启动 BLE 广播…",
                false,
                true
            )

        } catch (e: Exception) {
            renderStatus(
                "无法启动后台服务：${e.message ?: "未知错误"}",
                false
            )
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

            renderStatus(
                "正在停止广播…",
                true,
                true
            )

        } catch (e: Exception) {
            renderStatus(
                "停止服务失败：${e.message ?: "未知错误"}",
                true
            )
        }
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
                WatchKeyService.runtimeRunning
            )
        } else {
            renderStatus(
                "尚未开始广播",
                false
            )
        }
    }

    private fun renderStatus(
        status: String,
        running: Boolean,
        busy: Boolean = false
    ) {
        statusText.text = status

        isBroadcastRunning = running

        startButton.setText(
            if (running) "停止广播" else "开始广播"
        )

        startButton.isEnabled = !busy
    }

    companion object {
        private const val REQUEST_PERMISSIONS = 1001
    }
}
