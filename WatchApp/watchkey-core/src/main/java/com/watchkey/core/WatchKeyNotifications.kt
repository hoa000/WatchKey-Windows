package com.watchkey.core

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import android.graphics.BitmapFactory
import android.os.Build
import android.os.Bundle
import android.util.Log

/**
 * 跨手表形态共享的服务启动失败通知工具。
 * 使用独立渠道与通知 ID，确保 stopForeground(STOP_FOREGROUND_REMOVE) 不会把失败原因清掉。
 */
object WatchKeyNotifications {
    private const val TAG = "WatchKeyNotify"
    private const val ERROR_CHANNEL_ID = "watchkey_start_error_v2"
    private const val ERROR_NOTIFICATION_ID = 7099

    fun showStartFailure(
        context: Context,
        smallIconRes: Int,
        launchActivityClass: Class<*>,
        title: String,
        detail: String
    ) {
        val manager = context.getSystemService(Context.NOTIFICATION_SERVICE) as? NotificationManager
            ?: return
        try {
            ensureErrorChannel(manager)
            val openAppIntent = Intent(context, launchActivityClass).apply {
                addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_SINGLE_TOP)
            }
            val contentPendingIntent = PendingIntent.getActivity(
                context,
                ERROR_NOTIFICATION_ID,
                openAppIntent,
                PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
            )

            @Suppress("DEPRECATION")
            val builder = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                Notification.Builder(context, ERROR_CHANNEL_ID)
            } else {
                Notification.Builder(context)
            }

            val oppoExtras = Bundle().apply {
                // OPPO SystemUI 会丢弃不在 RUS 白名单内应用的普通通知，需携带此标记
                putString("key_extra_platform", "android")
            }

            val notificationBuilder = builder
                .setSmallIcon(smallIconRes)
                .setContentTitle(if (title.startsWith("WatchKey")) title else "WatchKey $title")
                .setContentText(detail)
                .setStyle(Notification.BigTextStyle().bigText(detail))
                .setCategory(Notification.CATEGORY_MESSAGE)
                .setVibrate(longArrayOf(0L, 120L))
                .addExtras(oppoExtras)
                .setVisibility(Notification.VISIBILITY_PUBLIC)
                .setAutoCancel(true)
                .setOnlyAlertOnce(false)
                .setShowWhen(true)
                .setContentIntent(contentPendingIntent)

            try {
                val largeIcon = BitmapFactory.decodeResource(context.resources, smallIconRes)
                if (largeIcon != null) {
                    notificationBuilder.setLargeIcon(largeIcon)
                }
            } catch (_: Exception) {
            }

            val notification = notificationBuilder.build()

            manager.notify(ERROR_NOTIFICATION_ID, notification)
        } catch (e: SecurityException) {
            Log.w(TAG, "发送启动失败通知被拒绝（缺少通知权限）：${e.message}")
        } catch (e: Exception) {
            Log.e(TAG, "发送启动失败通知异常：${e.message}", e)
        }
    }

    fun cancelStartFailure(context: Context) {
        val manager = context.getSystemService(Context.NOTIFICATION_SERVICE) as? NotificationManager
            ?: return
        try {
            manager.cancel(ERROR_NOTIFICATION_ID)
        } catch (_: Exception) {
        }
    }

    private fun ensureErrorChannel(manager: NotificationManager) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            val channel = NotificationChannel(
                ERROR_CHANNEL_ID,
                "WatchKey 启动异常",
                NotificationManager.IMPORTANCE_HIGH
            ).apply {
                description = "当 WatchKey 手动或定时启动服务失败时提醒原因"
                enableVibration(true)
                vibrationPattern = longArrayOf(0L, 80L)
                lockscreenVisibility = Notification.VISIBILITY_PUBLIC
                setShowBadge(true)
            }
            manager.createNotificationChannel(channel)
        }
    }
}
