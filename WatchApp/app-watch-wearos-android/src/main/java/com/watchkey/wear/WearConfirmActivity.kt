package com.watchkey.wear

import android.app.AlertDialog
import android.content.Context
import android.content.Intent
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.VibrationEffect
import android.os.Vibrator
import android.view.WindowManager
import androidx.appcompat.app.AppCompatActivity
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean

object WearConfirmCoordinator {
    private const val CONFIRM_TIMEOUT_MS = 12_000L
    private val lock = Any()
    private var activeLatch: CountDownLatch? = null
    private var activeResult = AtomicBoolean(false)
    private var activeResolved = AtomicBoolean(false)

    fun requestUserConfirmation(context: Context): Boolean {
        val latch = CountDownLatch(1)
        synchronized(lock) {
            activeLatch?.countDown()
            activeLatch = latch
            activeResult = AtomicBoolean(false)
            activeResolved = AtomicBoolean(false)
        }
        vibrate(context)
        val intent = Intent(context, WearConfirmActivity::class.java).apply {
            addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_SINGLE_TOP or Intent.FLAG_ACTIVITY_CLEAR_TOP)
        }
        try {
            context.startActivity(intent)
        } catch (_: Exception) {
            resolve(false)
            return false
        }
        val completed = try {
            latch.await(CONFIRM_TIMEOUT_MS, TimeUnit.MILLISECONDS)
        } catch (_: InterruptedException) {
            false
        }
        if (!completed) {
            resolve(false)
            return false
        }
        return activeResult.get()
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
    private var dialog: AlertDialog? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O_MR1) {
            setShowWhenLocked(false)
            setTurnScreenOn(true)
        }
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)

        dialog = AlertDialog.Builder(this)
            .setTitle("解锁电脑")
            .setMessage("确认使用当前手表解锁 Windows 电脑？")
            .setPositiveButton("确认") { _, _ -> finishWith(true) }
            .setNegativeButton("拒绝") { _, _ -> finishWith(false) }
            .setOnCancelListener { finishWith(false) }
            .create()
        dialog?.show()
        handler.postDelayed(timeoutRunnable, 12_000L)
    }

    private fun finishWith(approved: Boolean) {
        if (decided.compareAndSet(false, true)) {
            handler.removeCallbacks(timeoutRunnable)
            WearConfirmCoordinator.resolve(approved)
            dialog?.dismiss()
            finish()
        }
    }

    override fun onDestroy() {
        handler.removeCallbacks(timeoutRunnable)
        if (decided.compareAndSet(false, true)) {
            WearConfirmCoordinator.resolve(false)
        }
        super.onDestroy()
    }
}
