package com.watchkey.wear

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import androidx.core.content.ContextCompat
import com.watchkey.core.WatchKeyNotifications
import com.watchkey.core.WatchKeyScheduleManager

class WearScheduleReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent?) {
        val action = intent?.action ?: return
        when (action) {
            WatchKeyScheduleManager.ACTION_ALARM_START -> {
                try {
                    ContextCompat.startForegroundService(
                        context,
                        Intent(context, WearWatchKeyService::class.java).setAction(WearWatchKeyService.ACTION_START)
                    )
                } catch (e: Exception) {
                    WatchKeyNotifications.showStartFailure(
                        context = context,
                        smallIconRes = android.R.drawable.stat_sys_data_bluetooth,
                        launchActivityClass = WearMainActivity::class.java,
                        title = "定时启动失败",
                        detail = e.message ?: "系统禁止后台拉起服务，请检查电池优化与权限"
                    )
                }
                WatchKeyScheduleManager.syncAlarms(context, WearScheduleReceiver::class.java)
            }

            WatchKeyScheduleManager.ACTION_ALARM_STOP -> {
                try {
                    if (WearWatchKeyService.runtimeRunning) {
                        context.startService(
                            Intent(context, WearWatchKeyService::class.java).setAction(WearWatchKeyService.ACTION_STOP)
                        )
                    }
                } catch (_: Exception) {
                }
                WatchKeyScheduleManager.syncAlarms(context, WearScheduleReceiver::class.java)
            }

            Intent.ACTION_BOOT_COMPLETED,
            Intent.ACTION_MY_PACKAGE_REPLACED,
            Intent.ACTION_TIME_CHANGED,
            Intent.ACTION_TIMEZONE_CHANGED -> {
                WatchKeyScheduleManager.syncAlarms(context, WearScheduleReceiver::class.java)
            }
        }
    }
}
