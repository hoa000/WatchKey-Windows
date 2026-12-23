package com.watchkey.app

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.util.Log
import androidx.core.content.ContextCompat
import com.watchkey.core.WatchKeyNotifications
import com.watchkey.core.WatchKeyScheduleManager

class WatchKeyScheduleReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent?) {
        val action = intent?.action ?: return
        Log.i("WatchKeySchedule", "收到定时/系统广播：$action")
        when (action) {
            WatchKeyScheduleManager.ACTION_ALARM_START -> {
                try {
                    val svc = Intent(context, WatchKeyService::class.java).apply {
                        this.action = WatchKeyService.ACTION_START
                    }
                    ContextCompat.startForegroundService(context, svc)
                } catch (e: Exception) {
                    Log.e("WatchKeySchedule", "定时启动服务失败：${e.message}", e)
                    WatchKeyNotifications.showStartFailure(
                        context = context,
                        smallIconRes = R.drawable.ic_indicator_watchkey,
                        launchActivityClass = MainActivity::class.java,
                        title = "定时启动失败",
                        detail = e.message ?: "系统禁止后台拉起服务，请检查电池优化与权限"
                    )
                }
                WatchKeyScheduleManager.syncAlarms(context, WatchKeyScheduleReceiver::class.java)
            }

            WatchKeyScheduleManager.ACTION_ALARM_STOP -> {
                try {
                    if (WatchKeyService.runtimeServiceActive) {
                        val svc = Intent(context, WatchKeyService::class.java).apply {
                            this.action = WatchKeyService.ACTION_STOP
                        }
                        context.startService(svc)
                    }
                } catch (e: Exception) {
                    Log.e("WatchKeySchedule", "定时关闭服务失败：${e.message}", e)
                }
                WatchKeyScheduleManager.syncAlarms(context, WatchKeyScheduleReceiver::class.java)
            }

            Intent.ACTION_BOOT_COMPLETED,
            Intent.ACTION_MY_PACKAGE_REPLACED,
            Intent.ACTION_TIME_CHANGED,
            Intent.ACTION_TIMEZONE_CHANGED -> {
                WatchKeyScheduleManager.syncAlarms(context, WatchKeyScheduleReceiver::class.java)
            }
        }
    }
}
