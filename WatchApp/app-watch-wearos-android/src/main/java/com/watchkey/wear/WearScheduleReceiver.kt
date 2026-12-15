package com.watchkey.wear

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import androidx.core.content.ContextCompat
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
                } catch (_: Exception) {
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
            Intent.ACTION_TIME_CHANGED,
            Intent.ACTION_TIMEZONE_CHANGED -> {
                WatchKeyScheduleManager.syncAlarms(context, WearScheduleReceiver::class.java)
            }
        }
    }
}
