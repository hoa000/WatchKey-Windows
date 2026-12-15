package com.watchkey.app

import android.app.Activity
import android.os.Bundle
import android.widget.TextView
import android.widget.Toast
import com.heytap.wearable.support.widget.HeyShapeButton
import com.heytap.wearable.support.widget.HeyTimePicker
import com.heytap.wearable.support.widget.HeyToast
import com.watchkey.core.WatchKeyScheduleManager
import com.watchkey.core.WatchKeyScheduleStore

/**
 * 复用 OPPO 手表闹钟同款 HeyTimePicker 的两步全屏定时设置页：
 * 第 1 步：选择每日自动开启时间
 * 第 2 步：选择每日自动关闭时间
 */
class ScheduleTimeActivity : Activity() {

    private lateinit var titleText: TextView
    private lateinit var timePicker: HeyTimePicker
    private lateinit var nextButton: HeyShapeButton

    private var step = STEP_START
    private var startHour = 8
    private var startMinute = 30
    private var endHour = 23
    private var endMinute = 0

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_schedule_time)

        titleText = findViewById(R.id.tv_schedule_title)
        timePicker = findViewById(R.id.hey_time_picker)
        nextButton = findViewById(R.id.btn_schedule_next)

        val cur = WatchKeyScheduleStore.loadSchedule(this)
        startHour = cur.startHour
        startMinute = cur.startMinute
        endHour = cur.endHour
        endMinute = cur.endMinute

        showStep(STEP_START)

        nextButton.setOnClickListener {
            if (step == STEP_START) {
                startHour = timePicker.currentHour ?: startHour
                startMinute = timePicker.currentMinute ?: startMinute
                showStep(STEP_END)
            } else {
                endHour = timePicker.currentHour ?: endHour
                endMinute = timePicker.currentMinute ?: endMinute
                val updated = WatchKeyScheduleStore.loadSchedule(this).copy(
                    enabled = true,
                    startHour = startHour,
                    startMinute = startMinute,
                    endHour = endHour,
                    endMinute = endMinute
                )
                WatchKeyScheduleStore.saveSchedule(this, updated)
                WatchKeyScheduleManager.syncAlarms(this, WatchKeyScheduleReceiver::class.java)
                HeyToast.showToast(
                    applicationContext,
                    "已设定时 ${updated.formatRange()}",
                    Toast.LENGTH_SHORT
                )
                finish()
            }
        }
    }

    @Deprecated("使用系统返回键回调，兼容当前 Activity 写法")
    override fun onBackPressed() {
        if (step == STEP_END) {
            endHour = timePicker.currentHour ?: endHour
            endMinute = timePicker.currentMinute ?: endMinute
            showStep(STEP_START)
        } else {
            super.onBackPressed()
        }
    }

    private fun showStep(targetStep: Int) {
        step = targetStep
        if (step == STEP_START) {
            titleText.text = "开启时间"
            nextButton.setText("下一步")
            timePicker.setInitValue(startHour, startMinute)
        } else {
            titleText.text = "关闭时间"
            nextButton.setText("完成")
            timePicker.setInitValue(endHour, endMinute)
        }
        timePicker.requestFocus()
    }

    companion object {
        private const val STEP_START = 0
        private const val STEP_END = 1
    }
}
