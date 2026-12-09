package com.watchkey.app

import android.app.Activity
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

/**
 * 协调后台 BLE 线程与前台 [WatchKeyConfirmActivity] 的一次性解锁确认结果。
 */
object WatchKeyConfirmCoordinator {
    private const val TAG = "WatchKeyConfirm"
    private const val CONFIRM_TIMEOUT_MS = 12_000L

    private val lock = Any()
    private var activeLatch: CountDownLatch? = null
    private var activeResult = AtomicBoolean(false)
    private var activeResolved = AtomicBoolean(false)

    /**
     * 阻塞当前工作线程等待用户在手表上点按确认（最多 12 秒）。
     */
    fun requestUserConfirmation(context: Context): Boolean {
        val latch = CountDownLatch(1)
        synchronized(lock) {
            // 若已有未决弹窗先拒绝旧请求
            activeLatch?.countDown()
            activeLatch = latch
            activeResult = AtomicBoolean(false)
            activeResolved = AtomicBoolean(false)
        }

        vibratePrompt(context)

        val intent = Intent(context, WatchKeyConfirmActivity::class.java).apply {
            addFlags(
                Intent.FLAG_ACTIVITY_NEW_TASK or
                    Intent.FLAG_ACTIVITY_SINGLE_TOP or
                    Intent.FLAG_ACTIVITY_CLEAR_TOP
            )
        }

        try {
            context.startActivity(intent)
        } catch (e: Exception) {
            Log.e(TAG, "无法拉起解锁确认弹窗", e)
            resolve(false)
            return false
        }

        val completed = try {
            latch.await(CONFIRM_TIMEOUT_MS, TimeUnit.MILLISECONDS)
        } catch (_: InterruptedException) {
            false
        }

        if (!completed) {
            Log.w(TAG, "手表解锁确认超时（${CONFIRM_TIMEOUT_MS}ms），自动拒绝")
            resolve(false)
            return false
        }

        val approved = activeResult.get()
        Log.i(TAG, "手表解锁确认结果：approved=$approved")
        return approved
    }

    fun resolve(approved: Boolean) {
        synchronized(lock) {
            if (activeResolved.compareAndSet(false, true)) {
                activeResult.set(approved)
                activeLatch?.countDown()
            }
        }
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
 * 使用 OPPO 官方 [HeyDialog] 实现的圆屏解锁确认弹窗。
 */
class WatchKeyConfirmActivity : Activity() {

    private val handler = Handler(Looper.getMainLooper())
    private val autoDismissRunnable = Runnable {
        finishWithDecision(false)
    }
    private val decided = AtomicBoolean(false)
    private var dialog: HeyDialog? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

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
            .setMessage("Windows 正在请求解包凭据，点击 ✓ 确认放行")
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

        handler.postDelayed(autoDismissRunnable, 12_000L)
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent?): Boolean {
        // 兼容标准硬件确认按键事件（若系统手势映射为确认键时自动生效）
        if (keyCode == KeyEvent.KEYCODE_ENTER || keyCode == KeyEvent.KEYCODE_DPAD_CENTER) {
            finishWithDecision(true)
            return true
        }
        return super.onKeyDown(keyCode, event)
    }

    override fun onDestroy() {
        handler.removeCallbacks(autoDismissRunnable)
        dialog?.dismiss()
        dialog = null
        if (decided.compareAndSet(false, true)) {
            WatchKeyConfirmCoordinator.resolve(false)
        }
        super.onDestroy()
    }

    private fun finishWithDecision(approved: Boolean) {
        if (!decided.compareAndSet(false, true)) return
        handler.removeCallbacks(autoDismissRunnable)
        WatchKeyConfirmCoordinator.resolve(approved)
        dialog?.dismiss()
        dialog = null
        finish()
    }
}
