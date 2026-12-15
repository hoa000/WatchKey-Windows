package com.watchkey.core

import android.content.Context

data class WatchKeyScheduleConfig(
    val enabled: Boolean,
    val startHour: Int,
    val startMinute: Int,
    val endHour: Int,
    val endMinute: Int
) {
    fun formatStart(): String = String.format("%02d:%02d", startHour, startMinute)
    fun formatEnd(): String = String.format("%02d:%02d", endHour, endMinute)
    fun formatRange(): String = "${formatStart()} - ${formatEnd()}"
}

/**
 * 跨手表形态共享的定时运行与后台保活配置存储。
 */
object WatchKeyScheduleStore {
    private const val PREFS_NAME = "watchkey_schedule_prefs"
    private const val KEY_SCHEDULE_ENABLED = "schedule_enabled"
    private const val KEY_START_HOUR = "schedule_start_hour"
    private const val KEY_START_MINUTE = "schedule_start_minute"
    private const val KEY_END_HOUR = "schedule_end_hour"
    private const val KEY_END_MINUTE = "schedule_end_minute"
    private const val KEY_KEEP_ALIVE = "keep_alive_enabled"

    fun loadSchedule(context: Context): WatchKeyScheduleConfig {
        val prefs = context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
        return WatchKeyScheduleConfig(
            enabled = prefs.getBoolean(KEY_SCHEDULE_ENABLED, false),
            startHour = prefs.getInt(KEY_START_HOUR, 8).coerceIn(0, 23),
            startMinute = prefs.getInt(KEY_START_MINUTE, 30).coerceIn(0, 59),
            endHour = prefs.getInt(KEY_END_HOUR, 23).coerceIn(0, 23),
            endMinute = prefs.getInt(KEY_END_MINUTE, 0).coerceIn(0, 59)
        )
    }

    fun saveSchedule(context: Context, config: WatchKeyScheduleConfig) {
        context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
            .edit()
            .putBoolean(KEY_SCHEDULE_ENABLED, config.enabled)
            .putInt(KEY_START_HOUR, config.startHour.coerceIn(0, 23))
            .putInt(KEY_START_MINUTE, config.startMinute.coerceIn(0, 59))
            .putInt(KEY_END_HOUR, config.endHour.coerceIn(0, 23))
            .putInt(KEY_END_MINUTE, config.endMinute.coerceIn(0, 59))
            .apply()
    }

    fun isKeepAliveEnabled(context: Context): Boolean {
        return context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
            .getBoolean(KEY_KEEP_ALIVE, true)
    }

    fun setKeepAliveEnabled(context: Context, enabled: Boolean) {
        context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
            .edit()
            .putBoolean(KEY_KEEP_ALIVE, enabled)
            .apply()
    }
}
