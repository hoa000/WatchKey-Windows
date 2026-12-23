package com.watchkey.core

import android.app.AlarmManager
import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.os.Build
import android.util.Log
import java.util.Calendar

/**
 * 基于 AlarmManager 的每日定时启停调度器（兼容 Android 11+ 与 Doze 休眠）。
 */
object WatchKeyScheduleManager {
    private const val TAG = "WatchKeySchedule"
    private const val REQ_CODE_START = 7201
    private const val REQ_CODE_STOP = 7202

    const val ACTION_ALARM_START = "com.watchkey.core.action.SCHEDULE_ALARM_START"
    const val ACTION_ALARM_STOP = "com.watchkey.core.action.SCHEDULE_ALARM_STOP"

    fun syncAlarms(context: Context, receiverClass: Class<out BroadcastReceiver>) {
        val cfg = WatchKeyScheduleStore.loadSchedule(context)
        if (!cfg.enabled) {
            cancelAlarms(context, receiverClass)
            return
        }
        scheduleDaily(context, receiverClass, ACTION_ALARM_START, REQ_CODE_START, cfg.startHour, cfg.startMinute)
        scheduleDaily(context, receiverClass, ACTION_ALARM_STOP, REQ_CODE_STOP, cfg.endHour, cfg.endMinute)
        Log.i(TAG, "已同步每日定时闹钟：${cfg.formatRange()}")
    }

    fun cancelAlarms(context: Context, receiverClass: Class<out BroadcastReceiver>) {
        val am = context.getSystemService(Context.ALARM_SERVICE) as? AlarmManager ?: return
        am.cancel(buildPendingIntent(context, receiverClass, ACTION_ALARM_START, REQ_CODE_START))
        am.cancel(buildPendingIntent(context, receiverClass, ACTION_ALARM_STOP, REQ_CODE_STOP))
        Log.i(TAG, "已取消所有定时闹钟")
    }

    private fun scheduleDaily(
        context: Context,
        receiverClass: Class<out BroadcastReceiver>,
        action: String,
        reqCode: Int,
        hour: Int,
        minute: Int
    ) {
        val am = context.getSystemService(Context.ALARM_SERVICE) as? AlarmManager ?: return
        val cal = Calendar.getInstance().apply {
            set(Calendar.HOUR_OF_DAY, hour)
            set(Calendar.MINUTE, minute)
            set(Calendar.SECOND, 0)
            set(Calendar.MILLISECOND, 0)
            // 若今天时间已过（含 10 秒缓冲防止重复触发），顺延到明天
            if (timeInMillis <= System.currentTimeMillis() + 10_000L) {
                add(Calendar.DAY_OF_YEAR, 1)
            }
        }
        val pi = buildPendingIntent(context, receiverClass, action, reqCode)
        try {
            val canExact = Build.VERSION.SDK_INT < Build.VERSION_CODES.S || am.canScheduleExactAlarms()
            if (canExact) {
                am.setExactAndAllowWhileIdle(AlarmManager.RTC_WAKEUP, cal.timeInMillis, pi)
            } else {
                Log.w(TAG, "精确闹钟无权限（canScheduleExactAlarms=false），降级为 setAndAllowWhileIdle")
                am.setAndAllowWhileIdle(AlarmManager.RTC_WAKEUP, cal.timeInMillis, pi)
            }
            Log.i(TAG, "已注册闹钟 action=$action triggerAt=${cal.time} canExact=$canExact")
        } catch (e: SecurityException) {
            Log.w(TAG, "精确闹钟无权限，降级为 setAndAllowWhileIdle: ${e.message}")
            am.setAndAllowWhileIdle(AlarmManager.RTC_WAKEUP, cal.timeInMillis, pi)
        }
    }

    private fun buildPendingIntent(
        context: Context,
        receiverClass: Class<out BroadcastReceiver>,
        action: String,
        reqCode: Int
    ): PendingIntent {
        val intent = Intent(context, receiverClass).apply {
            this.action = action
        }
        val flags = PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
        return PendingIntent.getBroadcast(context, reqCode, intent, flags)
    }
}
