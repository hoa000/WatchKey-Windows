package com.watchkey.wear

import android.Manifest
import android.app.AlertDialog
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.os.Build
import android.os.Bundle
import android.text.TextUtils
import android.view.Gravity
import android.view.View
import android.widget.Button
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.Switch
import android.widget.TextView
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.ContextCompat
import com.watchkey.core.WatchKeyVaultKeyManager

class WearMainActivity : AppCompatActivity() {

    private lateinit var dotView: View
    private lateinit var mainStatusText: TextView
    private lateinit var subStatusText: TextView
    private lateinit var actionBtn: Button
    private var running = false
    private var receiverRegistered = false
    private var pendingEmergencyAfterPerm = false

    private val statusReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context?, intent: Intent?) {
            if (intent?.action != WearWatchKeyService.ACTION_STATUS) return
            render(
                status = intent.getStringExtra(WearWatchKeyService.EXTRA_STATUS) ?: "已关闭",
                sub = intent.getStringExtra(WearWatchKeyService.EXTRA_SUB_STATUS) ?: "",
                isRunning = intent.getBooleanExtra(WearWatchKeyService.EXTRA_RUNNING, false),
                color = intent.getIntExtra(WearWatchKeyService.EXTRA_DOT_COLOR, WearWatchKeyService.COLOR_GRAY)
            )
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        val dp = resources.displayMetrics.density
        fun Int.dp() = (this * dp).toInt()

        val root = FrameLayout(this).apply {
            setBackgroundColor(Color.BLACK)
        }

        // Fixed top title + 2-line fixed-height status zone (never shifts button)
        val topZone = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER_HORIZONTAL
            setPadding(24.dp(), 18.dp(), 24.dp(), 0)
        }
        val title = TextView(this).apply {
            text = "WatchKey"
            textSize = 13f
            setTextColor(Color.parseColor("#B0B0B0"))
            gravity = Gravity.CENTER
        }
        val statusRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, 22.dp()
            ).apply { topMargin = 8.dp() }
        }
        dotView = View(this).apply {
            layoutParams = LinearLayout.LayoutParams(8.dp(), 8.dp()).apply { rightMargin = 6.dp() }
            background = GradientDrawable().apply {
                shape = GradientDrawable.OVAL
                setColor(WearWatchKeyService.COLOR_GRAY)
            }
        }
        mainStatusText = TextView(this).apply {
            text = "已关闭"
            textSize = 15f
            typeface = Typeface.DEFAULT_BOLD
            setTextColor(Color.WHITE)
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
        }
        statusRow.addView(dotView)
        statusRow.addView(mainStatusText)

        subStatusText = TextView(this).apply {
            text = defaultSub()
            textSize = 11.5f
            setTextColor(Color.parseColor("#9A9A9A"))
            gravity = Gravity.CENTER
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, 18.dp()
            ).apply { topMargin = 2.dp() }
        }
        topZone.addView(title)
        topZone.addView(statusRow)
        topZone.addView(subStatusText)
        root.addView(topZone, FrameLayout.LayoutParams(
            FrameLayout.LayoutParams.MATCH_PARENT,
            FrameLayout.LayoutParams.WRAP_CONTENT,
            Gravity.TOP
        ))

        // Center anchored fixed-position button
        actionBtn = Button(this).apply {
            text = "开启"
            isAllCaps = false
            setOnClickListener {
                if (running) {
                    startService(Intent(this@WearMainActivity, WearWatchKeyService::class.java).setAction(WearWatchKeyService.ACTION_STOP))
                } else {
                    pendingEmergencyAfterPerm = false
                    requestPermsAndStart()
                }
            }
        }
        root.addView(actionBtn, FrameLayout.LayoutParams(128.dp(), 42.dp(), Gravity.CENTER).apply {
            topMargin = 14.dp()
        })

        // Fixed bottom safe-zone switch + emergency disarm link
        val prefs = getSharedPreferences(WatchKeyVaultKeyManager.PREFS_NAME, MODE_PRIVATE)
        val bottomZone = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER_HORIZONTAL
        }
        val bottomRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
        }
        val swLabel = TextView(this).apply {
            text = "解锁确认"
            textSize = 12f
            setTextColor(Color.parseColor("#CCCCCC"))
            setPadding(0, 0, 8.dp(), 0)
        }
        val sw = Switch(this).apply {
            isChecked = prefs.getBoolean(WearWatchKeyService.KEY_CONFIRM_POPUP, false)
            setOnCheckedChangeListener { _, checked ->
                prefs.edit().putBoolean(WearWatchKeyService.KEY_CONFIRM_POPUP, checked).apply()
            }
        }
        bottomRow.addView(swLabel)
        bottomRow.addView(sw)

        val emergencyBtn = TextView(this).apply {
            text = "紧急解除 PC"
            textSize = 11.5f
            setTextColor(Color.parseColor("#FF7A6B"))
            setPadding(12.dp(), 4.dp(), 12.dp(), 4.dp())
            setOnClickListener { showEmergencyDisableDialog() }
        }
        bottomZone.addView(bottomRow)
        bottomZone.addView(emergencyBtn)
        root.addView(bottomZone, FrameLayout.LayoutParams(
            FrameLayout.LayoutParams.WRAP_CONTENT,
            FrameLayout.LayoutParams.WRAP_CONTENT,
            Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL
        ).apply { bottomMargin = 10.dp() })

        setContentView(root)
    }

    override fun onStart() {
        super.onStart()
        ContextCompat.registerReceiver(
            this, statusReceiver, IntentFilter(WearWatchKeyService.ACTION_STATUS),
            ContextCompat.RECEIVER_NOT_EXPORTED
        )
        receiverRegistered = true
        render(
            WearWatchKeyService.runtimeStatus,
            if (WearWatchKeyService.runtimeRunning) WearWatchKeyService.runtimeSubStatus else defaultSub(),
            WearWatchKeyService.runtimeRunning,
            WearWatchKeyService.runtimeDotColor
        )
    }

    override fun onStop() {
        if (receiverRegistered) {
            unregisterReceiver(statusReceiver)
            receiverRegistered = false
        }
        super.onStop()
    }

    private fun defaultSub(): String {
        val paired = WatchKeyVaultKeyManager.getBoundPcPublicKey(this) != null
        return if (paired) "手表待机 · 已配对" else "手表待机 · 未配对"
    }

    private fun render(status: String, sub: String, isRunning: Boolean, color: Int) {
        running = isRunning
        mainStatusText.text = status
        subStatusText.text = sub
        (dotView.background as? GradientDrawable)?.setColor(color)
        actionBtn.text = if (isRunning) "关闭" else "开启"
    }

    private fun requestPermsAndStart() {
        val perms = mutableListOf<String>()
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            if (checkSelfPermission(Manifest.permission.BLUETOOTH_ADVERTISE) != PackageManager.PERMISSION_GRANTED) {
                perms.add(Manifest.permission.BLUETOOTH_ADVERTISE)
            }
            if (checkSelfPermission(Manifest.permission.BLUETOOTH_CONNECT) != PackageManager.PERMISSION_GRANTED) {
                perms.add(Manifest.permission.BLUETOOTH_CONNECT)
            }
        }
        if (perms.isNotEmpty()) {
            requestPermissions(perms.toTypedArray(), 101)
            return
        }
        val targetAction = if (pendingEmergencyAfterPerm) {
            pendingEmergencyAfterPerm = false
            WearWatchKeyService.ACTION_EMERGENCY_DISABLE
        } else {
            WearWatchKeyService.ACTION_START
        }
        ContextCompat.startForegroundService(
            this,
            Intent(this, WearWatchKeyService::class.java).setAction(targetAction)
        )
    }

    override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<out String>, grantResults: IntArray) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults)
        if (requestCode != 101) return
        if (grantResults.isNotEmpty() && grantResults.all { it == PackageManager.PERMISSION_GRANTED }) {
            requestPermsAndStart()
        } else {
            pendingEmergencyAfterPerm = false
            render("无权限", "请授予蓝牙权限", false, WearWatchKeyService.COLOR_RED)
        }
    }

    private fun showEmergencyDisableDialog() {
        AlertDialog.Builder(this)
            .setTitle("紧急解除 PC 锁屏组件？")
            .setMessage("将向电脑发送签名指令，移除 Windows 锁屏组件并暂停自动锁屏。之后可在电脑 WatchKey 控制面板一键恢复。")
            .setPositiveButton("确认解除") { _, _ ->
                pendingEmergencyAfterPerm = true
                requestPermsAndStart()
            }
            .setNegativeButton("取消", null)
            .show()
    }
}
