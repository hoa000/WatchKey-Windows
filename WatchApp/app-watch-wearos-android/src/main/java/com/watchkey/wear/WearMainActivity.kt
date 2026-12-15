package com.watchkey.wear

import android.Manifest
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.PowerManager
import android.provider.Settings
import android.text.TextUtils
import android.util.TypedValue
import android.view.Gravity
import android.view.View
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextClock
import android.widget.TextView
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.ContextCompat
import com.watchkey.core.WatchKeyScheduleManager
import com.watchkey.core.WatchKeyScheduleStore
import com.watchkey.core.WatchKeyVaultKeyManager

class WearMainActivity : AppCompatActivity() {

    private lateinit var dotView: View
    private lateinit var mainStatusText: TextView
    private lateinit var subStatusText: TextView
    private lateinit var actionBtn: TextView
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

        window.statusBarColor = WearCapsuleTheme.BG_BLACK
        window.navigationBarColor = WearCapsuleTheme.BG_BLACK

        val dp = { v: Float -> WearCapsuleTheme.dp(this, v) }
        val screenH = resources.displayMetrics.heightPixels
        val contentW = WearCapsuleTheme.contentWidthPx(this)

        val scroll = ScrollView(this).apply {
            setBackgroundColor(WearCapsuleTheme.BG_BLACK)
            isFillViewport = true
            isVerticalScrollBarEnabled = false
        }
        val container = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
        }

        // 第一屏：占满完整表盘高度，圆屏安全区居中排布
        val primaryPage = FrameLayout(this).apply {
            layoutParams = LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, screenH)
        }

        val topZone = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER_HORIZONTAL
            setPadding(dp(24f), dp(14f), dp(24f), 0)
        }

        val clockView = TextClock(this).apply {
            format24Hour = "HH:mm"
            format12Hour = "HH:mm"
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f)
            setTextColor(WearCapsuleTheme.TEXT_HINT)
            gravity = Gravity.CENTER
            includeFontPadding = false
        }

        val title = TextView(this).apply {
            text = "WatchKey"
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 13.5f)
            typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            setTextColor(Color.parseColor("#C8C8CC"))
            gravity = Gravity.CENTER
            includeFontPadding = false
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply { topMargin = dp(2f) }
        }

        val statusRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT,
                dp(24f)
            ).apply { topMargin = dp(10f) }
        }
        dotView = View(this).apply {
            layoutParams = LinearLayout.LayoutParams(dp(8f), dp(8f)).apply { rightMargin = dp(6f) }
            background = GradientDrawable().apply {
                shape = GradientDrawable.OVAL
                setColor(WearWatchKeyService.COLOR_GRAY)
            }
        }
        mainStatusText = TextView(this).apply {
            text = "已关闭"
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 16f)
            typeface = Typeface.DEFAULT_BOLD
            setTextColor(WearCapsuleTheme.TEXT_PRIMARY)
            includeFontPadding = false
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
        }
        statusRow.addView(dotView)
        statusRow.addView(mainStatusText)

        subStatusText = TextView(this).apply {
            text = defaultSub()
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f)
            setTextColor(WearCapsuleTheme.TEXT_SECONDARY)
            gravity = Gravity.CENTER
            includeFontPadding = false
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                dp(18f)
            ).apply { topMargin = dp(3f) }
        }

        topZone.addView(clockView)
        topZone.addView(title)
        topZone.addView(statusRow)
        topZone.addView(subStatusText)
        primaryPage.addView(
            topZone,
            FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.TOP
            )
        )

        // 首屏视觉中心：自绘胶囊主按钮（对标 OPPO HeyShapeButton）
        val mainBtnWidth = (contentW - dp(12f)).coerceAtLeast(dp(140f))
        actionBtn = WearCapsuleViews.createCapsuleButton(
            context = this,
            text = "开启",
            fillColor = WearCapsuleTheme.ACCENT_BLUE,
            textSizeSp = 14.5f
        ).apply {
            setOnClickListener {
                if (running) {
                    startService(
                        Intent(this@WearMainActivity, WearWatchKeyService::class.java)
                            .setAction(WearWatchKeyService.ACTION_STOP)
                    )
                } else {
                    pendingEmergencyAfterPerm = false
                    requestPermsAndStart()
                }
            }
        }
        primaryPage.addView(
            actionBtn,
            FrameLayout.LayoutParams(mainBtnWidth, dp(46f), Gravity.CENTER).apply {
                topMargin = dp(24f)
            }
        )

        val hint = TextView(this).apply {
            text = "下滑更多"
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.5f)
            setTextColor(WearCapsuleTheme.TEXT_HINT)
            setPadding(dp(12f), dp(4f), dp(12f), dp(4f))
            setOnClickListener { scroll.smoothScrollTo(0, screenH) }
        }
        primaryPage.addView(
            hint,
            FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.WRAP_CONTENT,
                FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL
            ).apply { bottomMargin = dp(12f) }
        )
        container.addView(primaryPage)

        // 第二屏：OPPO 风格深灰圆角胶囊卡片列表 + 警戒红胶囊按钮
        val secondaryPage = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER_HORIZONTAL
            minimumHeight = screenH
            setPadding(dp(18f), dp(26f), dp(18f), dp(44f))
        }

        val prefs = getSharedPreferences(WatchKeyVaultKeyManager.PREFS_NAME, MODE_PRIVATE)

        // 1. 解锁确认开关卡片
        val (confirmCard, _) = WearCapsuleViews.createSwitchCard(
            context = this,
            title = "解锁确认",
            initialChecked = prefs.getBoolean(WearWatchKeyService.KEY_CONFIRM_POPUP, false)
        ) { checked ->
            prefs.edit().putBoolean(WearWatchKeyService.KEY_CONFIRM_POPUP, checked).apply()
        }
        secondaryPage.addView(confirmCard)

        // 2. 后台保活开关卡片
        val (keepAliveCard, _) = WearCapsuleViews.createSwitchCard(
            context = this,
            title = "后台保活",
            subtitle = "防系统杀后台 · 强保活",
            initialChecked = WatchKeyScheduleStore.isKeepAliveEnabled(this)
        ) { checked ->
            WatchKeyScheduleStore.setKeepAliveEnabled(this, checked)
            if (checked) {
                val pm = getSystemService(POWER_SERVICE) as? PowerManager
                if (pm != null && !pm.isIgnoringBatteryOptimizations(packageName)) {
                    try {
                        startActivity(Intent(Settings.ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS).apply {
                            data = Uri.parse("package:$packageName")
                        })
                    } catch (_: Exception) {
                    }
                }
            }
            if (WearWatchKeyService.runtimeRunning) {
                startService(
                    Intent(this, WearWatchKeyService::class.java)
                        .setAction(WearWatchKeyService.ACTION_REFRESH_KEEP_ALIVE)
                )
            }
        }
        (keepAliveCard.layoutParams as LinearLayout.LayoutParams).topMargin = dp(10f)
        secondaryPage.addView(keepAliveCard)

        // 3. 定时运行开关卡片 + 4. 运行时段卡片
        val initSch = WatchKeyScheduleStore.loadSchedule(this)
        lateinit var rangeValueText: TextView

        val (scheduleCard, schSw) = WearCapsuleViews.createSwitchCard(
            context = this,
            title = "定时运行",
            initialChecked = initSch.enabled
        ) { checked ->
            val updated = WatchKeyScheduleStore.loadSchedule(this).copy(enabled = checked)
            WatchKeyScheduleStore.saveSchedule(this, updated)
            WatchKeyScheduleManager.syncAlarms(this, WearScheduleReceiver::class.java)
            rangeValueText.text = updated.formatRange()
        }
        (scheduleCard.layoutParams as LinearLayout.LayoutParams).topMargin = dp(10f)
        secondaryPage.addView(scheduleCard)

        val (rangeCard, rangeVal) = WearCapsuleViews.createValueCard(
            context = this,
            title = "运行时段",
            valueText = initSch.formatRange()
        ) {
            showWearScheduleDialog { newRange ->
                schSw.setChecked(true, animate = true, notify = false)
                rangeValueText.text = newRange
            }
        }
        rangeValueText = rangeVal
        (rangeCard.layoutParams as LinearLayout.LayoutParams).topMargin = dp(8f)
        secondaryPage.addView(rangeCard)

        // 5. 警戒红胶囊按钮：紧急解除 PC
        val emergencyBtn = WearCapsuleViews.createCapsuleButton(
            context = this,
            text = "紧急解除 PC",
            fillColor = WearCapsuleTheme.DANGER_RED,
            textSizeSp = 13.5f
        ).apply {
            layoutParams = LinearLayout.LayoutParams(contentW, dp(44f)).apply {
                topMargin = dp(14f)
            }
            setOnClickListener { showEmergencyDisableDialog() }
        }
        secondaryPage.addView(emergencyBtn)

        container.addView(secondaryPage)
        scroll.addView(container)
        setContentView(scroll)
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
        if (isRunning) {
            actionBtn.text = "关闭"
            WearCapsuleViews.updateCapsuleButtonStyle(
                button = actionBtn,
                fillColor = WearCapsuleTheme.NEUTRAL_BTN,
                strokeColor = WearCapsuleTheme.STROKE_SUBTLE,
                strokeWidthDp = 1f
            )
        } else {
            actionBtn.text = "开启"
            WearCapsuleViews.updateCapsuleButtonStyle(
                button = actionBtn,
                fillColor = WearCapsuleTheme.ACCENT_BLUE
            )
        }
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
        WearCapsuleViews.showCircleConfirmDialog(
            context = this,
            title = "紧急解除 PC 锁屏？",
            message = "将向电脑发送签名指令，移除锁屏组件并暂停自动锁屏，之后可在电脑控制面板恢复。",
            positiveColor = WearCapsuleTheme.DANGER_RED,
            onConfirm = {
                pendingEmergencyAfterPerm = true
                requestPermsAndStart()
            }
        )
    }

    private fun showWearScheduleDialog(onSaved: (String) -> Unit) {
        val current = WatchKeyScheduleStore.loadSchedule(this)
        WearCapsuleViews.showScheduleTimePickerDialog(
            context = this,
            initStartHour = current.startHour,
            initStartMinute = current.startMinute,
            initEndHour = current.endHour,
            initEndMinute = current.endMinute
        ) { startH, startM, endH, endM ->
            val updated = WatchKeyScheduleStore.loadSchedule(this).copy(
                enabled = true,
                startHour = startH,
                startMinute = startM,
                endHour = endH,
                endMinute = endM
            )
            WatchKeyScheduleStore.saveSchedule(this, updated)
            WatchKeyScheduleManager.syncAlarms(this, WearScheduleReceiver::class.java)
            onSaved(updated.formatRange())
        }
    }
}
