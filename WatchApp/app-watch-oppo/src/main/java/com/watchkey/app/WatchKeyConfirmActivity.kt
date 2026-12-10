package com.watchkey.app

import android.app.Activity
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.VibrationEffect
import android.os.Vibrator
import android.util.Log
import android.view.KeyEvent
import android.view.WindowManager
import android.widget.LinearLayout
import com.heytap.wearable.support.widget.HeyDialog
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong

/**
 * 接收解锁确认通知上的「同意 / 拒绝 / 划掉」操作回调。
 */
class WatchKeyConfirmReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent?) {
        val action = intent?.action ?: return
        val reqId = intent.getLongExtra(WatchKeyConfirmCoordinator.EXTRA_REQUEST_ID, -1L)
        when (action) {
            WatchKeyConfirmCoordinator.ACTION_APPROVE -> {
                WatchKeyConfirmCoordinator.resolve(reqId, true)
                WatchKeyConfirmCoordinator.cancelNotification(context)
            }
            WatchKeyConfirmCoordinator.ACTION_DENY,
            WatchKeyConfirmCoordinator.ACTION_DISMISS -> {
                WatchKeyConfirmCoordinator.resolve(reqId, false)
                WatchKeyConfirmCoordinator.cancelNotification(context)
            }
        }
    }
}

/**
 * 协调后台 RFCOMM 线程与手表解锁确认通知（带「同意 / 拒绝」按钮）的一次性确认结果。
 */
object WatchKeyConfirmCoordinator {
    private const val TAG = "WatchKeyConfirm"
    const val CONFIRM_TIMEOUT_MS = 12_000L

    private const val CONFIRM_CHANNEL_ID = "watchkey_unlock_confirm_v1"
    private const val CONFIRM_NOTIFICATION_ID = 7002

    const val ACTION_APPROVE = "com.watchkey.app.action.CONFIRM_UNLOCK_APPROVE"
    const val ACTION_DENY = "com.watchkey.app.action.CONFIRM_UNLOCK_DENY"
    const val ACTION_DISMISS = "com.watchkey.app.action.CONFIRM_UNLOCK_DISMISS"
    const val EXTRA_REQUEST_ID = "extra_confirm_request_id"

    private val requestSeq = AtomicLong(0L)
    private val lock = Any()
    private var activeRequestId: Long = -1L
    private var activeLatch: CountDownLatch? = null
    private var activeResult = AtomicBoolean(false)
    private var activeResolved = AtomicBoolean(false)

    /**
     * 阻塞当前工作线程等待用户在手表通知上点击「同意 / 拒绝」（最多 12 秒）。
     */
    fun requestUserConfirmation(context: Context): Boolean {
        val appCtx = context.applicationContext
        val reqId = requestSeq.incrementAndGet()
        val latch = CountDownLatch(1)
        synchronized(lock) {
            // 若已有未决请求先拒绝旧请求
            activeLatch?.countDown()
            activeRequestId = reqId
            activeLatch = latch
            activeResult = AtomicBoolean(false)
            activeResolved = AtomicBoolean(false)
        }

        try {
            ensureConfirmChannel(appCtx)
            vibratePrompt(appCtx)
            postConfirmNotification(appCtx, reqId)
        } catch (e: Exception) {
            Log.e(TAG, "无法发送解锁确认通知", e)
            resolve(reqId, false)
            return false
        }

        return try {
            val completed = try {
                latch.await(CONFIRM_TIMEOUT_MS, TimeUnit.MILLISECONDS)
            } catch (_: InterruptedException) {
                false
            }

            if (!completed) {
                Log.w(TAG, "手表解锁确认超时（${CONFIRM_TIMEOUT_MS}ms），自动拒绝")
                resolve(reqId, false)
                false
            } else {
                val approved = activeResult.get()
                Log.i(TAG, "手表解锁确认结果：reqId=$reqId approved=$approved")
                approved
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

        val approveIntent = Intent(context, WatchKeyConfirmReceiver::class.java).apply {
            action = ACTION_APPROVE
            putExtra(EXTRA_REQUEST_ID, reqId)
        }
        val denyIntent = Intent(context, WatchKeyConfirmReceiver::class.java).apply {
            action = ACTION_DENY
            putExtra(EXTRA_REQUEST_ID, reqId)
        }
        val dismissIntent = Intent(context, WatchKeyConfirmReceiver::class.java).apply {
            action = ACTION_DISMISS
            putExtra(EXTRA_REQUEST_ID, reqId)
        }
        val fallbackActivityIntent = Intent(context, WatchKeyConfirmActivity::class.java).apply {
            addFlags(
                Intent.FLAG_ACTIVITY_NEW_TASK or
                    Intent.FLAG_ACTIVITY_SINGLE_TOP or
                    Intent.FLAG_ACTIVITY_CLEAR_TOP
            )
            putExtra(EXTRA_REQUEST_ID, reqId)
        }

        val piFlags = PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
        val approvePi = PendingIntent.getBroadcast(context, 7101, approveIntent, piFlags)
        val denyPi = PendingIntent.getBroadcast(context, 7102, denyIntent, piFlags)
        val dismissPi = PendingIntent.getBroadcast(context, 7103, dismissIntent, piFlags)
        val contentPi = PendingIntent.getActivity(context, 7104, fallbackActivityIntent, piFlags)

        val builder = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            Notification.Builder(context, CONFIRM_CHANNEL_ID)
        } else {
            Notification.Builder(context)
                .setPriority(Notification.PRIORITY_HIGH)
        }

        val approveAction = Notification.Action.Builder(null, "同意", approvePi).build()
        val denyAction = Notification.Action.Builder(null, "拒绝", denyPi).build()

        builder
            .setSmallIcon(R.drawable.ic_indicator_watchkey)
            .setContentTitle("解锁电脑？")
            .setContentText("Windows 正在请求解锁，请确认")
            .setCategory(Notification.CATEGORY_MESSAGE)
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
    private fun vibratePrompt(context: Context) {
        try {
            val vibrator = context.getSystemService(Context.VIBRATOR_SERVICE) as? Vibrator ?: return
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                vibrator.vibrate(
                    VibrationEffect.createOneShot(80L, VibrationEffect.DEFAULT_AMPLITUDE)
                )
            } else {
                vibrator.vibrate(80L)
            }
        } catch (_: Exception) {
        }
    }
}

/**
 * 兜底解锁确认弹窗：仅当用户点击通知正文（而非直接点通知上的「同意/拒绝」按钮）时打开。
 */
class WatchKeyConfirmActivity : Activity() {

    private val handler = Handler(Looper.getMainLooper())
    private val autoDismissRunnable = Runnable {
        finishWithDecision(false)
    }
    private val decided = AtomicBoolean(false)
    private var dialog: HeyDialog? = null
    private var requestId: Long = -1L

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        requestId = intent?.getLongExtra(WatchKeyConfirmCoordinator.EXTRA_REQUEST_ID, -1L) ?: -1L

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O_MR1) {
            setShowWhenLocked(true)
            setTurnScreenOn(true)
        } else {
            @Suppress("DEPRECATION")
            window.addFlags(
                WindowManager.LayoutParams.FLAG_SHOW_WHEN_LOCKED or
                    WindowManager.LayoutParams.FLAG_TURN_SCREEN_ON
            )
        }

        val built = HeyDialog.HeyBuilder(this)
            .setContentViewStyle(HeyDialog.STYLE_TITLE_CONTENT)
            .setTitle("解锁电脑？")
            .setMessage("Windows 正在请求解锁，点击 ✓ 同意放行")
            .setButtonOrientation(LinearLayout.HORIZONTAL)
            .setIsRound(resources.configuration.isScreenRound)
            .setImageNegativeButton(null) {
                finishWithDecision(false)
            }
            .setImagePositiveButton(null) {
                finishWithDecision(true)
            }
            .create()

        built.setCancelable(false)
        dialog = built
        built.show()

        handler.postDelayed(autoDismissRunnable, WatchKeyConfirmCoordinator.CONFIRM_TIMEOUT_MS)
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent?): Boolean {
        if (keyCode == KeyEvent.KEYCODE_BACK) {
            finishWithDecision(false)
            return true
        }
        return super.onKeyDown(keyCode, event)
    }

    override fun onDestroy() {
        handler.removeCallbacks(autoDismissRunnable)
        dialog?.dismiss()
        dialog = null
        if (decided.compareAndSet(false, true)) {
            WatchKeyConfirmCoordinator.resolve(requestId, false)
            WatchKeyConfirmCoordinator.cancelNotification(this)
        }
        super.onDestroy()
    }

    private fun finishWithDecision(approved: Boolean) {
        if (decided.compareAndSet(false, true)) {
            handler.removeCallbacks(autoDismissRunnable)
            WatchKeyConfirmCoordinator.resolve(requestId, approved)
            WatchKeyConfirmCoordinator.cancelNotification(this)
            dialog?.dismiss()
            dialog = null
            finish()
        }
    }
}
