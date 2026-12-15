package com.watchkey.wear

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.graphics.Typeface
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.VibrationEffect
import android.os.Vibrator
import android.util.TypedValue
import android.view.Gravity
import android.view.KeyEvent
import android.view.WindowManager
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.TextView
import androidx.appcompat.app.AppCompatActivity
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong

class WearConfirmReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent?) {
        val action = intent?.action ?: return
        val reqId = intent.getLongExtra(WearConfirmCoordinator.EXTRA_REQUEST_ID, -1L)
        when (action) {
            WearConfirmCoordinator.ACTION_APPROVE -> {
                WearConfirmCoordinator.resolve(reqId, true)
                WearConfirmCoordinator.cancelNotification(context)
            }
            WearConfirmCoordinator.ACTION_DENY,
            WearConfirmCoordinator.ACTION_DISMISS -> {
                WearConfirmCoordinator.resolve(reqId, false)
                WearConfirmCoordinator.cancelNotification(context)
            }
        }
    }
}

object WearConfirmCoordinator {
    const val CONFIRM_TIMEOUT_MS = 12_000L

    private const val CONFIRM_CHANNEL_ID = "watchkey_wear_unlock_confirm_v2"
    private const val CONFIRM_NOTIFICATION_ID = 7003

    const val ACTION_APPROVE = "com.watchkey.wear.action.CONFIRM_UNLOCK_APPROVE"
    const val ACTION_DENY = "com.watchkey.wear.action.CONFIRM_UNLOCK_DENY"
    const val ACTION_DISMISS = "com.watchkey.wear.action.CONFIRM_UNLOCK_DISMISS"
    const val EXTRA_REQUEST_ID = "extra_confirm_request_id"

    private val requestSeq = AtomicLong(0L)
    private val lock = Any()
    private var activeRequestId: Long = -1L
    private var activeLatch: CountDownLatch? = null
    private var activeResult = AtomicBoolean(false)
    private var activeResolved = AtomicBoolean(false)

    fun requestUserConfirmation(context: Context, timeoutMs: Long = CONFIRM_TIMEOUT_MS): Boolean {
        val effectiveTimeoutMs = timeoutMs.coerceIn(3_000L, 60_000L)
        val appCtx = context.applicationContext
        val reqId = requestSeq.incrementAndGet()
        val latch = CountDownLatch(1)
        synchronized(lock) {
            activeLatch?.countDown()
            activeRequestId = reqId
            activeLatch = latch
            activeResult = AtomicBoolean(false)
            activeResolved = AtomicBoolean(false)
        }

        try {
            ensureConfirmChannel(appCtx)
            vibrate(appCtx)
            postConfirmNotification(appCtx, reqId)
        } catch (_: Exception) {
            resolve(reqId, false)
            return false
        }

        return try {
            val completed = try {
                latch.await(effectiveTimeoutMs, TimeUnit.MILLISECONDS)
            } catch (_: InterruptedException) {
                false
            }
            if (!completed) {
                resolve(reqId, false)
                false
            } else {
                activeResult.get()
            }
        } finally {
            cancelNotification(appCtx)
        }
    }

    fun resolve(requestId: Long, approved: Boolean) {
        synchronized(lock) {
            if (requestId != -1L && requestId != activeRequestId) {
                return
            }
            if (activeResolved.compareAndSet(false, true)) {
                activeResult.set(approved)
                activeLatch?.countDown()
            }
        }
    }

    fun resolve(approved: Boolean) {
        resolve(-1L, approved)
    }

    fun cancelNotification(context: Context) {
        try {
            val nm = context.getSystemService(NotificationManager::class.java)
            nm?.cancel(CONFIRM_NOTIFICATION_ID)
        } catch (_: Exception) {
        }
    }

    private fun ensureConfirmChannel(context: Context) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            val nm = context.getSystemService(NotificationManager::class.java) ?: return
            val channel = NotificationChannel(
                CONFIRM_CHANNEL_ID,
                "电脑解锁确认",
                NotificationManager.IMPORTANCE_HIGH
            ).apply {
                description = "Windows 请求解锁时在手表弹出带同意/拒绝按钮的确认通知"
                enableVibration(true)
                vibrationPattern = longArrayOf(0L, 80L)
                lockscreenVisibility = Notification.VISIBILITY_PUBLIC
            }
            nm.createNotificationChannel(channel)
        }
    }

    @Suppress("DEPRECATION")
    private fun postConfirmNotification(context: Context, reqId: Long) {
        val nm = context.getSystemService(NotificationManager::class.java) ?: return

        val approveIntent = Intent(context, WearConfirmReceiver::class.java).apply {
            action = ACTION_APPROVE
            putExtra(EXTRA_REQUEST_ID, reqId)
        }
        val denyIntent = Intent(context, WearConfirmReceiver::class.java).apply {
            action = ACTION_DENY
            putExtra(EXTRA_REQUEST_ID, reqId)
        }
        val dismissIntent = Intent(context, WearConfirmReceiver::class.java).apply {
            action = ACTION_DISMISS
            putExtra(EXTRA_REQUEST_ID, reqId)
        }
        val fallbackActivityIntent = Intent(context, WearConfirmActivity::class.java).apply {
            addFlags(
                Intent.FLAG_ACTIVITY_NEW_TASK or
                    Intent.FLAG_ACTIVITY_SINGLE_TOP or
                    Intent.FLAG_ACTIVITY_CLEAR_TOP
            )
            putExtra(EXTRA_REQUEST_ID, reqId)
        }

        val piFlags = PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
        val approvePi = PendingIntent.getBroadcast(context, 7201, approveIntent, piFlags)
        val denyPi = PendingIntent.getBroadcast(context, 7202, denyIntent, piFlags)
        val dismissPi = PendingIntent.getBroadcast(context, 7203, dismissIntent, piFlags)
        val contentPi = PendingIntent.getActivity(context, 7204, fallbackActivityIntent, piFlags)

        val builder = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            Notification.Builder(context, CONFIRM_CHANNEL_ID)
        } else {
            Notification.Builder(context)
                .setPriority(Notification.PRIORITY_HIGH)
        }

        val approveAction = Notification.Action.Builder(null, "同意", approvePi).build()
        val denyAction = Notification.Action.Builder(null, "拒绝", denyPi).build()

        val oppoExtras = Bundle().apply {
            putString("key_extra_platform", "android")
        }

        builder
            .setSmallIcon(android.R.drawable.stat_sys_data_bluetooth)
            .setContentTitle("解锁电脑？")
            .setContentText("Windows 正在请求解锁，请确认")
            .setCategory(Notification.CATEGORY_MESSAGE)
            .setVibrate(longArrayOf(0L, 120L))
            .addExtras(oppoExtras)
            .setVisibility(Notification.VISIBILITY_PUBLIC)
            .setAutoCancel(true)
            .setOnlyAlertOnce(false)
            .setContentIntent(contentPi)
            .setDeleteIntent(dismissPi)
            .addAction(approveAction)
            .addAction(denyAction)

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            builder.setTimeoutAfter(CONFIRM_TIMEOUT_MS)
        }

        nm.notify(CONFIRM_NOTIFICATION_ID, builder.build())
    }

    @Suppress("DEPRECATION")
    private fun vibrate(context: Context) {
        try {
            val v = context.getSystemService(Context.VIBRATOR_SERVICE) as? Vibrator ?: return
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                v.vibrate(VibrationEffect.createOneShot(80L, VibrationEffect.DEFAULT_AMPLITUDE))
            } else {
                v.vibrate(80L)
            }
        } catch (_: Exception) {
        }
    }
}

class WearConfirmActivity : AppCompatActivity() {
    private val handler = Handler(Looper.getMainLooper())
    private val decided = AtomicBoolean(false)
    private val timeoutRunnable = Runnable { finishWith(false) }
    private var requestId: Long = -1L

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        requestId = intent?.getLongExtra(WearConfirmCoordinator.EXTRA_REQUEST_ID, -1L) ?: -1L
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O_MR1) {
            setShowWhenLocked(false)
            setTurnScreenOn(true)
        }
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        window.statusBarColor = WearCapsuleTheme.BG_BLACK
        window.navigationBarColor = WearCapsuleTheme.BG_BLACK

        val dp = { v: Float -> WearCapsuleTheme.dp(this, v) }

        val root = FrameLayout(this).apply {
            setBackgroundColor(WearCapsuleTheme.BG_BLACK)
        }

        val content = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER_HORIZONTAL
            setPadding(dp(24f), dp(22f), dp(24f), dp(20f))
            layoutParams = FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.CENTER
            )
        }

        val badge = TextView(this).apply {
            text = "WatchKey"
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.5f)
            setTextColor(WearCapsuleTheme.ACCENT_BLUE)
            typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            includeFontPadding = false
            setPadding(dp(10f), dp(3f), dp(10f), dp(3f))
            background = WearCapsuleTheme.capsuleDrawable(
                context = this@WearConfirmActivity,
                fillColor = 0xFF132A46.toInt()
            )
        }

        val titleView = TextView(this).apply {
            text = "解锁电脑？"
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 16f)
            setTextColor(WearCapsuleTheme.TEXT_PRIMARY)
            typeface = Typeface.DEFAULT_BOLD
            gravity = Gravity.CENTER
            includeFontPadding = false
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply { topMargin = dp(10f) }
        }

        val msgView = TextView(this).apply {
            text = "Windows 正在请求解锁\n点击 ✓ 确认放行"
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
            setTextColor(WearCapsuleTheme.TEXT_SECONDARY)
            gravity = Gravity.CENTER
            setLineSpacing(dp(2f).toFloat(), 1f)
            layoutParams = LinearLayout.LayoutParams(
                WearCapsuleTheme.contentWidthPx(this@WearConfirmActivity),
                LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply { topMargin = dp(6f) }
        }

        val btnRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply { topMargin = dp(18f) }
        }

        val btnSize = dp(50f)
        val denyBtn = CircleGlyphButton(this, isCheck = false, fillColor = WearCapsuleTheme.NEUTRAL_BTN).apply {
            contentDescription = "拒绝"
            layoutParams = LinearLayout.LayoutParams(btnSize, btnSize).apply {
                marginEnd = dp(22f)
            }
            setOnClickListener { finishWith(false) }
        }
        val approveBtn = CircleGlyphButton(this, isCheck = true, fillColor = WearCapsuleTheme.ACCENT_BLUE).apply {
            contentDescription = "同意"
            layoutParams = LinearLayout.LayoutParams(btnSize, btnSize)
            setOnClickListener { finishWith(true) }
        }

        btnRow.addView(denyBtn)
        btnRow.addView(approveBtn)
        content.addView(badge)
        content.addView(titleView)
        content.addView(msgView)
        content.addView(btnRow)
        root.addView(content)
        setContentView(root)

        handler.postDelayed(timeoutRunnable, WearConfirmCoordinator.CONFIRM_TIMEOUT_MS)
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent?): Boolean {
        if (keyCode == KeyEvent.KEYCODE_ENTER || keyCode == KeyEvent.KEYCODE_DPAD_CENTER) {
            finishWith(true)
            return true
        }
        return super.onKeyDown(keyCode, event)
    }

    private fun finishWith(approved: Boolean) {
        if (decided.compareAndSet(false, true)) {
            handler.removeCallbacks(timeoutRunnable)
            WearConfirmCoordinator.resolve(requestId, approved)
            WearConfirmCoordinator.cancelNotification(this)
            finish()
        }
    }

    override fun onDestroy() {
        handler.removeCallbacks(timeoutRunnable)
        if (decided.compareAndSet(false, true)) {
            WearConfirmCoordinator.resolve(requestId, false)
            WearConfirmCoordinator.cancelNotification(this)
        }
        super.onDestroy()
    }
}
