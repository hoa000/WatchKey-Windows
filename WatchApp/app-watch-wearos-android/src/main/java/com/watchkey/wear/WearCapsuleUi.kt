package com.watchkey.wear

import android.animation.ValueAnimator
import android.app.Dialog
import android.content.Context
import android.content.res.ColorStateList
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.RectF
import android.graphics.Typeface
import android.graphics.drawable.Drawable
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.RippleDrawable
import android.text.TextUtils
import android.util.TypedValue
import android.view.Gravity
import android.view.MotionEvent
import android.view.VelocityTracker
import android.view.View
import android.view.ViewConfiguration
import android.view.ViewGroup
import android.view.Window
import android.view.animation.DecelerateInterpolator
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.OverScroller
import android.widget.ScrollView
import android.widget.TextView
import kotlin.math.abs
import kotlin.math.min
import kotlin.math.roundToInt

/**
 * 零厂商依赖的穿戴端自绘胶囊 UI 组件库。
 * 视觉语言对标 ColorOS Watch（纯黑底 + 深灰胶囊卡片 + 品牌蓝/警戒红胶囊按钮 + 平滑胶囊开关 + 圆形确认弹窗），
 * 兼容圆形/方形 Wear OS 手表与普通 Android 手机。
 */
internal object WearCapsuleTheme {
    const val BG_BLACK = 0xFF000000.toInt()
    const val SURFACE_CARD = 0xFF1E1E20.toInt()
    const val SURFACE_CARD_PRESSED = 0xFF2C2C30.toInt()
    const val SURFACE_DIALOG = 0xFF141416.toInt()
    const val STROKE_SUBTLE = 0xFF323236.toInt()

    const val ACCENT_BLUE = 0xFF1F8AFD.toInt()
    const val ACCENT_BLUE_PRESSED = 0xFF1573D9.toInt()
    const val DANGER_RED = 0xFFE53935.toInt()
    const val DANGER_RED_PRESSED = 0xFFC62828.toInt()
    const val NEUTRAL_BTN = 0xFF2C2C30.toInt()
    const val NEUTRAL_BTN_PRESSED = 0xFF3D3D42.toInt()

    const val SWITCH_OFF_TRACK = 0xFF3A3A3E.toInt()
    const val TEXT_PRIMARY = 0xFFFFFFFF.toInt()
    const val TEXT_SECONDARY = 0xFF9A9A9E.toInt()
    const val TEXT_HINT = 0xFF6E6E73.toInt()

    fun dp(context: Context, value: Float): Int =
        TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, value, context.resources.displayMetrics).toInt()

    fun dpF(context: Context, value: Float): Float =
        TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, value, context.resources.displayMetrics)

    /** 计算适配圆表安全区与手机大屏的卡片/按钮标准内容宽度。 */
    fun contentWidthPx(context: Context): Int {
        val dm = context.resources.displayMetrics
        val minSide = min(dm.widthPixels, dm.heightPixels)
        val margin = dp(context, 36f)
        val maxCap = dp(context, 280f)
        val minCap = dp(context, 152f)
        return (minSide - margin).coerceIn(minCap, maxCap)
    }

    fun capsuleDrawable(
        context: Context,
        fillColor: Int,
        rippleColor: Int = 0x33FFFFFF,
        cornerRadiusDp: Float = 999f,
        strokeColor: Int = Color.TRANSPARENT,
        strokeWidthDp: Float = 0f
    ): Drawable {
        val shape = GradientDrawable().apply {
            this.shape = GradientDrawable.RECTANGLE
            cornerRadius = dpF(context, cornerRadiusDp)
            setColor(fillColor)
            if (strokeWidthDp > 0f && strokeColor != Color.TRANSPARENT) {
                setStroke(dp(context, strokeWidthDp), strokeColor)
            }
        }
        val mask = GradientDrawable().apply {
            this.shape = GradientDrawable.RECTANGLE
            cornerRadius = dpF(context, cornerRadiusDp)
            setColor(Color.WHITE)
        }
        return RippleDrawable(ColorStateList.valueOf(rippleColor), shape, mask)
    }

    fun circleDrawable(
        context: Context,
        fillColor: Int,
        rippleColor: Int = 0x33FFFFFF,
        strokeColor: Int = Color.TRANSPARENT,
        strokeWidthDp: Float = 0f
    ): Drawable {
        val shape = GradientDrawable().apply {
            this.shape = GradientDrawable.OVAL
            setColor(fillColor)
            if (strokeWidthDp > 0f && strokeColor != Color.TRANSPARENT) {
                setStroke(dp(context, strokeWidthDp), strokeColor)
            }
        }
        val mask = GradientDrawable().apply {
            this.shape = GradientDrawable.OVAL
            setColor(Color.WHITE)
        }
        return RippleDrawable(ColorStateList.valueOf(rippleColor), shape, mask)
    }

    /** 绑定轻盈的按压缩放反馈（模拟 OPPO 穿戴控件的阻尼手感）。 */
    fun attachPressScale(view: View, pressedScale: Float = 0.95f) {
        view.setOnTouchListener { v, event ->
            when (event.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    v.animate().scaleX(pressedScale).scaleY(pressedScale).setDuration(90L).start()
                }
                MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                    v.animate().scaleX(1f).scaleY(1f).setDuration(130L).start()
                }
            }
            false
        }
    }
}

/**
 * 自绘圆润胶囊开关（复刻 OPPO HeySwitch 视觉与平滑滑块动画）。
 */
internal class CapsuleSwitch(context: Context) : View(context) {

    private var checked = false
    private var progress = 0f
    private var animator: ValueAnimator? = null
    private var onCheckedChanged: ((Boolean) -> Unit)? = null

    private val trackPaint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val thumbPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.WHITE
    }
    private val trackRect = RectF()

    private val defaultW = WearCapsuleTheme.dp(context, 42f)
    private val defaultH = WearCapsuleTheme.dp(context, 24f)
    private val thumbMargin = WearCapsuleTheme.dpF(context, 2.5f)

    init {
        isClickable = true
        isFocusable = true
        setOnClickListener {
            setChecked(!checked, animate = true, notify = true)
        }
    }

    var isChecked: Boolean
        get() = checked
        set(value) {
            setChecked(value, animate = isAttachedToWindow, notify = false)
        }

    fun setOnCheckedChangeListener(listener: (Boolean) -> Unit) {
        onCheckedChanged = listener
    }

    fun toggleUser() {
        setChecked(!checked, animate = true, notify = true)
    }

    fun setChecked(value: Boolean, animate: Boolean = true, notify: Boolean = false) {
        if (checked == value) {
            if (!animate) {
                progress = if (value) 1f else 0f
                invalidate()
            }
            return
        }
        checked = value
        val target = if (value) 1f else 0f
        animator?.cancel()
        if (animate && isAttachedToWindow) {
            animator = ValueAnimator.ofFloat(progress, target).apply {
                duration = 180L
                interpolator = DecelerateInterpolator()
                addUpdateListener {
                    progress = it.animatedValue as Float
                    invalidate()
                }
                start()
            }
        } else {
            progress = target
            invalidate()
        }
        if (notify) {
            onCheckedChanged?.invoke(checked)
        }
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val w = resolveSize(defaultW, widthMeasureSpec)
        val h = resolveSize(defaultH, heightMeasureSpec)
        setMeasuredDimension(w, h)
    }

    override fun onDraw(canvas: Canvas) {
        val w = width.toFloat()
        val h = height.toFloat()
        val radius = h / 2f

        trackRect.set(0f, 0f, w, h)
        trackPaint.color = blendColor(
            WearCapsuleTheme.SWITCH_OFF_TRACK,
            WearCapsuleTheme.ACCENT_BLUE,
            progress
        )
        canvas.drawRoundRect(trackRect, radius, radius, trackPaint)

        val thumbRadius = (h - thumbMargin * 2f) / 2f
        val startCx = thumbMargin + thumbRadius
        val endCx = w - thumbMargin - thumbRadius
        val cx = startCx + (endCx - startCx) * progress
        canvas.drawCircle(cx, h / 2f, thumbRadius, thumbPaint)
    }

    override fun onDetachedFromWindow() {
        animator?.cancel()
        animator = null
        super.onDetachedFromWindow()
    }

    private fun blendColor(from: Int, to: Int, ratio: Float): Int {
        val inv = 1f - ratio
        val r = (Color.red(from) * inv + Color.red(to) * ratio).toInt()
        val g = (Color.green(from) * inv + Color.green(to) * ratio).toInt()
        val b = (Color.blue(from) * inv + Color.blue(to) * ratio).toInt()
        return Color.rgb(r, g, b)
    }
}

/**
 * 圆形大图标按钮（用于解锁确认/紧急解除弹窗底部的 ✕ / ✓ 按钮）。
 */
internal class CircleGlyphButton(
    context: Context,
    private val isCheck: Boolean,
    fillColor: Int
) : View(context) {

    private val strokePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.WHITE
        style = Paint.Style.STROKE
        strokeCap = Paint.Cap.ROUND
        strokeJoin = Paint.Join.ROUND
        strokeWidth = WearCapsuleTheme.dpF(context, 2.6f)
    }

    init {
        isClickable = true
        isFocusable = true
        background = WearCapsuleTheme.circleDrawable(context, fillColor)
        WearCapsuleTheme.attachPressScale(this, 0.92f)
    }

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        val cx = width / 2f
        val cy = height / 2f
        val r = min(width, height) * 0.21f
        if (isCheck) {
            canvas.drawLine(cx - r * 0.95f, cy + r * 0.05f, cx - r * 0.22f, cy + r * 0.78f, strokePaint)
            canvas.drawLine(cx - r * 0.22f, cy + r * 0.78f, cx + r * 1.02f, cy - r * 0.65f, strokePaint)
        } else {
            canvas.drawLine(cx - r * 0.78f, cy - r * 0.78f, cx + r * 0.78f, cy + r * 0.78f, strokePaint)
            canvas.drawLine(cx + r * 0.78f, cy - r * 0.78f, cx - r * 0.78f, cy + r * 0.78f, strokePaint)
        }
    }
}

/**
 * 自绘无限循环数字滚轮（复刻 OPPO HeyTimePicker 闹钟滚轮质感）。
 * 支持触摸拖拽、惯性滚动、松手居中吸附与点击上下项步进。
 */
internal class CapsuleWheelPicker(
    context: Context,
    private val maxValue: Int
) : View(context) {

    private val count = maxValue + 1
    private var itemHeightPx = WearCapsuleTheme.dpF(context, 42f)
    private var scrollOffsetPx = 0f
    private var currentValue = 0

    private val scroller = OverScroller(context)
    private var velocityTracker: VelocityTracker? = null
    private val touchSlop = ViewConfiguration.get(context).scaledTouchSlop
    private val minFlingVelocity = ViewConfiguration.get(context).scaledMinimumFlingVelocity
    private val maxFlingVelocity = ViewConfiguration.get(context).scaledMaximumFlingVelocity

    private var downY = 0f
    private var lastY = 0f
    private var isDragging = false

    private val highlightPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = 0xFF1C1C1F.toInt()
    }
    private val textPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        textAlign = Paint.Align.CENTER
        typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
    }
    private val highlightRect = RectF()

    var value: Int
        get() = currentValue
        set(v) {
            val clamped = ((v % count) + count) % count
            scroller.abortAnimation()
            currentValue = clamped
            scrollOffsetPx = clamped * itemHeightPx
            invalidate()
        }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val w = resolveSize(WearCapsuleTheme.dp(context, 68f), widthMeasureSpec)
        val h = resolveSize(WearCapsuleTheme.dp(context, 136f), heightMeasureSpec)
        setMeasuredDimension(w, h)
        if (h > 0) {
            itemHeightPx = (h / 3.2f).coerceIn(
                WearCapsuleTheme.dpF(context, 34f),
                WearCapsuleTheme.dpF(context, 48f)
            )
            scrollOffsetPx = currentValue * itemHeightPx
        }
    }

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        val w = width.toFloat()
        val h = height.toFloat()
        val cy = h / 2f

        // 中心选中项圆角胶囊底色
        val padH = WearCapsuleTheme.dpF(context, 4f)
        highlightRect.set(padH, cy - itemHeightPx / 2f, w - padH, cy + itemHeightPx / 2f)
        val corner = WearCapsuleTheme.dpF(context, 14f)
        canvas.drawRoundRect(highlightRect, corner, corner, highlightPaint)

        val centerFloatIndex = scrollOffsetPx / itemHeightPx
        val centerIdx = centerFloatIndex.roundToInt()

        for (offset in -2..2) {
            val rawIdx = centerIdx + offset
            val itemCenterY = cy + (rawIdx - centerFloatIndex) * itemHeightPx
            val distRatio = (abs(itemCenterY - cy) / (itemHeightPx * 1.6f)).coerceIn(0f, 1f)

            val displayVal = ((rawIdx % count) + count) % count
            val label = String.format("%02d", displayVal)

            val maxSize = WearCapsuleTheme.dpF(context, 26f)
            val minSize = WearCapsuleTheme.dpF(context, 15f)
            textPaint.textSize = maxSize - (maxSize - minSize) * distRatio
            textPaint.typeface = if (distRatio < 0.25f) Typeface.DEFAULT_BOLD else Typeface.DEFAULT

            val alpha = (255 * (1f - distRatio * 0.78f)).toInt().coerceIn(35, 255)
            textPaint.color = if (distRatio < 0.25f) {
                Color.WHITE
            } else {
                Color.argb(alpha, 165, 165, 170)
            }

            val fm = textPaint.fontMetrics
            val baseline = itemCenterY - (fm.ascent + fm.descent) / 2f
            canvas.drawText(label, w / 2f, baseline, textPaint)
        }
    }

    override fun computeScroll() {
        if (scroller.computeScrollOffset()) {
            scrollOffsetPx = scroller.currY.toFloat()
            updateCurrentValueFromOffset()
            postInvalidateOnAnimation()
        }
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        if (velocityTracker == null) {
            velocityTracker = VelocityTracker.obtain()
        }
        velocityTracker?.addMovement(event)

        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                parent?.requestDisallowInterceptTouchEvent(true)
                scroller.abortAnimation()
                downY = event.y
                lastY = event.y
                isDragging = false
                return true
            }
            MotionEvent.ACTION_MOVE -> {
                val dy = event.y - lastY
                if (!isDragging && abs(event.y - downY) > touchSlop) {
                    isDragging = true
                }
                if (isDragging) {
                    scrollOffsetPx -= dy
                    updateCurrentValueFromOffset()
                    invalidate()
                }
                lastY = event.y
                return true
            }
            MotionEvent.ACTION_UP -> {
                parent?.requestDisallowInterceptTouchEvent(false)
                if (isDragging) {
                    val vt = velocityTracker
                    vt?.computeCurrentVelocity(1000, maxFlingVelocity.toFloat())
                    val vy = vt?.yVelocity ?: 0f
                    if (abs(vy) > minFlingVelocity) {
                        val startY = scrollOffsetPx.roundToInt()
                        val targetOffset = startY - (vy * 0.22f)
                        val snappedEnd = (targetOffset / itemHeightPx).roundToInt() * itemHeightPx.roundToInt()
                        scroller.startScroll(0, startY, 0, snappedEnd - startY, 320)
                        postInvalidateOnAnimation()
                    } else {
                        snapToNearest()
                    }
                } else {
                    // 点击上下区域步进一格
                    val cy = height / 2f
                    val step = when {
                        event.y < cy - itemHeightPx / 2f -> -1
                        event.y > cy + itemHeightPx / 2f -> 1
                        else -> 0
                    }
                    if (step != 0) {
                        val startY = scrollOffsetPx.roundToInt()
                        val targetY = ((scrollOffsetPx / itemHeightPx).roundToInt() + step) * itemHeightPx.roundToInt()
                        scroller.startScroll(0, startY, 0, targetY - startY, 180)
                        postInvalidateOnAnimation()
                    }
                }
                recycleVelocityTracker()
                return true
            }
            MotionEvent.ACTION_CANCEL -> {
                parent?.requestDisallowInterceptTouchEvent(false)
                snapToNearest()
                recycleVelocityTracker()
                return true
            }
        }
        return super.onTouchEvent(event)
    }

    private fun snapToNearest() {
        val startY = scrollOffsetPx.roundToInt()
        val targetY = (scrollOffsetPx / itemHeightPx).roundToInt() * itemHeightPx.roundToInt()
        if (targetY != startY) {
            scroller.startScroll(0, startY, 0, targetY - startY, 180)
            postInvalidateOnAnimation()
        } else {
            scrollOffsetPx = targetY.toFloat()
            updateCurrentValueFromOffset()
            invalidate()
        }
    }

    private fun updateCurrentValueFromOffset() {
        val idx = (scrollOffsetPx / itemHeightPx).roundToInt()
        currentValue = ((idx % count) + count) % count
    }

    private fun recycleVelocityTracker() {
        velocityTracker?.recycle()
        velocityTracker = null
    }
}

/**
 * 自绘胶囊 UI 工厂：主按钮、设置卡片、时段滚轮弹窗、圆形双钮确认弹窗。
 */
internal object WearCapsuleViews {

    fun createCapsuleButton(
        context: Context,
        text: String,
        fillColor: Int,
        textColor: Int = WearCapsuleTheme.TEXT_PRIMARY,
        strokeColor: Int = Color.TRANSPARENT,
        strokeWidthDp: Float = 0f,
        textSizeSp: Float = 14f
    ): TextView {
        return TextView(context).apply {
            this.text = text
            setTextColor(textColor)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, textSizeSp)
            typeface = Typeface.DEFAULT_BOLD
            gravity = Gravity.CENTER
            includeFontPadding = false
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            isClickable = true
            isFocusable = true
            background = WearCapsuleTheme.capsuleDrawable(
                context = context,
                fillColor = fillColor,
                strokeColor = strokeColor,
                strokeWidthDp = strokeWidthDp
            )
            WearCapsuleTheme.attachPressScale(this)
        }
    }

    fun updateCapsuleButtonStyle(
        button: TextView,
        fillColor: Int,
        textColor: Int = WearCapsuleTheme.TEXT_PRIMARY,
        strokeColor: Int = Color.TRANSPARENT,
        strokeWidthDp: Float = 0f
    ) {
        button.setTextColor(textColor)
        button.background = WearCapsuleTheme.capsuleDrawable(
            context = button.context,
            fillColor = fillColor,
            strokeColor = strokeColor,
            strokeWidthDp = strokeWidthDp
        )
    }

    /**
     * 创建 OPPO 风格的深灰圆角胶囊开关卡片（支持单行或双行副标题，整卡点击可切换）。
     */
    fun createSwitchCard(
        context: Context,
        title: String,
        subtitle: String? = null,
        initialChecked: Boolean,
        onChanged: (Boolean) -> Unit
    ): Pair<FrameLayout, CapsuleSwitch> {
        val dp = { v: Float -> WearCapsuleTheme.dp(context, v) }
        val cardHeight = if (subtitle != null) dp(56f) else dp(50f)

        val card = FrameLayout(context).apply {
            layoutParams = LinearLayout.LayoutParams(
                WearCapsuleTheme.contentWidthPx(context),
                cardHeight
            )
            background = WearCapsuleTheme.capsuleDrawable(
                context = context,
                fillColor = WearCapsuleTheme.SURFACE_CARD,
                cornerRadiusDp = 24f
            )
            isClickable = true
            isFocusable = true
            WearCapsuleTheme.attachPressScale(this, 0.97f)
        }

        val row = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(15f), 0, dp(12f), 0)
            layoutParams = FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT
            )
        }

        val textCol = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply {
                marginEnd = dp(8f)
            }
        }

        val titleView = TextView(context).apply {
            text = title
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f)
            setTextColor(WearCapsuleTheme.TEXT_PRIMARY)
            typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            includeFontPadding = false
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
        }
        textCol.addView(titleView)

        if (!subtitle.isNullOrEmpty()) {
            val subView = TextView(context).apply {
                text = subtitle
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.5f)
                setTextColor(WearCapsuleTheme.TEXT_SECONDARY)
                includeFontPadding = false
                maxLines = 1
                ellipsize = TextUtils.TruncateAt.END
                layoutParams = LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.WRAP_CONTENT,
                    LinearLayout.LayoutParams.WRAP_CONTENT
                ).apply { topMargin = dp(2f) }
            }
            textCol.addView(subView)
        }

        val sw = CapsuleSwitch(context).apply {
            setChecked(initialChecked, animate = false, notify = false)
            setOnCheckedChangeListener(onChanged)
        }

        row.addView(textCol)
        row.addView(sw)
        card.addView(row)
        card.setOnClickListener { sw.toggleUser() }

        return card to sw
    }

    /**
     * 创建深灰圆角胶囊键值卡片（如「运行时段」+ 右侧蓝色时段文本）。
     */
    fun createValueCard(
        context: Context,
        title: String,
        valueText: String,
        valueColor: Int = WearCapsuleTheme.ACCENT_BLUE,
        onClick: () -> Unit
    ): Pair<FrameLayout, TextView> {
        val dp = { v: Float -> WearCapsuleTheme.dp(context, v) }
        val card = FrameLayout(context).apply {
            layoutParams = LinearLayout.LayoutParams(
                WearCapsuleTheme.contentWidthPx(context),
                dp(48f)
            )
            background = WearCapsuleTheme.capsuleDrawable(
                context = context,
                fillColor = WearCapsuleTheme.SURFACE_CARD,
                cornerRadiusDp = 24f
            )
            isClickable = true
            isFocusable = true
            WearCapsuleTheme.attachPressScale(this, 0.97f)
            setOnClickListener { onClick() }
        }

        val row = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(15f), 0, dp(14f), 0)
            layoutParams = FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT
            )
        }

        val titleView = TextView(context).apply {
            text = title
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f)
            setTextColor(WearCapsuleTheme.TEXT_PRIMARY)
            typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            includeFontPadding = false
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
        }

        val valView = TextView(context).apply {
            text = valueText
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
            setTextColor(valueColor)
            typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            includeFontPadding = false
            maxLines = 1
        }

        row.addView(titleView)
        row.addView(valView)
        card.addView(row)
        return card to valView
    }

    /**
     * 自绘全屏纯黑圆屏友好确认弹窗（1:1 复刻 OPPO HeyDialog 左右 ✕ / ✓ 圆形大按钮）。
     */
    fun showCircleConfirmDialog(
        context: Context,
        title: String,
        message: String,
        positiveColor: Int = WearCapsuleTheme.ACCENT_BLUE,
        cancelable: Boolean = true,
        onConfirm: () -> Unit,
        onCancel: (() -> Unit)? = null
    ): Dialog {
        val dp = { v: Float -> WearCapsuleTheme.dp(context, v) }
        val dialog = Dialog(context, android.R.style.Theme_Black_NoTitleBar_Fullscreen)
        dialog.requestWindowFeature(Window.FEATURE_NO_TITLE)
        dialog.setCancelable(cancelable)
        dialog.setCanceledOnTouchOutside(cancelable)

        val root = FrameLayout(context).apply {
            setBackgroundColor(WearCapsuleTheme.BG_BLACK)
            layoutParams = ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }

        val content = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER_HORIZONTAL
            setPadding(dp(24f), dp(22f), dp(24f), dp(20f))
            layoutParams = FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.CENTER
            )
        }

        val titleView = TextView(context).apply {
            text = title
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 15.5f)
            setTextColor(WearCapsuleTheme.TEXT_PRIMARY)
            typeface = Typeface.DEFAULT_BOLD
            gravity = Gravity.CENTER
            includeFontPadding = false
        }

        val msgView = TextView(context).apply {
            text = message
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
            setTextColor(WearCapsuleTheme.TEXT_SECONDARY)
            gravity = Gravity.CENTER
            setLineSpacing(dp(2f).toFloat(), 1f)
            layoutParams = LinearLayout.LayoutParams(
                WearCapsuleTheme.contentWidthPx(context),
                LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply { topMargin = dp(8f) }
        }

        val btnRow = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply { topMargin = dp(18f) }
        }

        val btnSize = dp(48f)
        val cancelBtn = CircleGlyphButton(context, isCheck = false, fillColor = WearCapsuleTheme.NEUTRAL_BTN).apply {
            contentDescription = "取消"
            layoutParams = LinearLayout.LayoutParams(btnSize, btnSize).apply {
                marginEnd = dp(20f)
            }
            setOnClickListener {
                dialog.dismiss()
                onCancel?.invoke()
            }
        }
        val okBtn = CircleGlyphButton(context, isCheck = true, fillColor = positiveColor).apply {
            contentDescription = "确认"
            layoutParams = LinearLayout.LayoutParams(btnSize, btnSize)
            setOnClickListener {
                dialog.dismiss()
                onConfirm()
            }
        }

        btnRow.addView(cancelBtn)
        btnRow.addView(okBtn)
        content.addView(titleView)
        content.addView(msgView)
        content.addView(btnRow)
        root.addView(content)

        dialog.setContentView(root)
        dialog.setOnCancelListener { onCancel?.invoke() }
        dialog.show()
        return dialog
    }

    /**
     * 自绘全屏两步双滚轮时间选择器（复刻 OPPO 手表闹钟风格：开启时间 → 下一步 → 关闭时间 → 完成）。
     */
    fun showScheduleTimePickerDialog(
        context: Context,
        initStartHour: Int,
        initStartMinute: Int,
        initEndHour: Int,
        initEndMinute: Int,
        onSaved: (startHour: Int, startMinute: Int, endHour: Int, endMinute: Int) -> Unit
    ): Dialog {
        val dp = { v: Float -> WearCapsuleTheme.dp(context, v) }
        var step = 0 // 0 = 开启时间, 1 = 关闭时间
        var sHour = initStartHour.coerceIn(0, 23)
        var sMin = initStartMinute.coerceIn(0, 59)
        var eHour = initEndHour.coerceIn(0, 23)
        var eMin = initEndMinute.coerceIn(0, 59)

        val dialog = Dialog(context, android.R.style.Theme_Black_NoTitleBar_Fullscreen)
        dialog.requestWindowFeature(Window.FEATURE_NO_TITLE)
        dialog.setCancelable(true)

        val root = FrameLayout(context).apply {
            setBackgroundColor(WearCapsuleTheme.BG_BLACK)
            layoutParams = ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }

        val container = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER_HORIZONTAL
            setPadding(dp(20f), dp(16f), dp(20f), dp(18f))
            layoutParams = FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT
            )
        }

        val titleView = TextView(context).apply {
            text = "开启时间"
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 14f)
            setTextColor(WearCapsuleTheme.TEXT_PRIMARY)
            typeface = Typeface.DEFAULT_BOLD
            gravity = Gravity.CENTER
            includeFontPadding = false
        }

        val stepHintView = TextView(context).apply {
            text = "1 / 2"
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.5f)
            setTextColor(WearCapsuleTheme.ACCENT_BLUE)
            gravity = Gravity.CENTER
            includeFontPadding = false
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply { topMargin = dp(2f) }
        }

        val pickerRow = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                0,
                1f
            )
        }

        val hourPicker = CapsuleWheelPicker(context, 23).apply {
            layoutParams = LinearLayout.LayoutParams(dp(64f), dp(128f))
        }
        val colonView = TextView(context).apply {
            text = ":"
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 24f)
            setTextColor(WearCapsuleTheme.TEXT_PRIMARY)
            typeface = Typeface.DEFAULT_BOLD
            gravity = Gravity.CENTER
            setPadding(dp(6f), 0, dp(6f), dp(2f))
        }
        val minutePicker = CapsuleWheelPicker(context, 59).apply {
            layoutParams = LinearLayout.LayoutParams(dp(64f), dp(128f))
        }

        pickerRow.addView(hourPicker)
        pickerRow.addView(colonView)
        pickerRow.addView(minutePicker)

        val btnRow = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply { bottomMargin = dp(6f) }
        }

        val backBtn = CircleGlyphButton(context, isCheck = false, fillColor = WearCapsuleTheme.NEUTRAL_BTN).apply {
            contentDescription = "取消或上一步"
            layoutParams = LinearLayout.LayoutParams(dp(40f), dp(40f)).apply {
                marginEnd = dp(10f)
            }
        }

        val nextBtn = createCapsuleButton(
            context = context,
            text = "下一步",
            fillColor = WearCapsuleTheme.ACCENT_BLUE,
            textSizeSp = 13.5f
        ).apply {
            layoutParams = LinearLayout.LayoutParams(dp(112f), dp(40f))
        }

        fun applyStep(target: Int) {
            step = target
            if (step == 0) {
                titleView.text = "开启时间"
                stepHintView.text = "1 / 2"
                nextBtn.text = "下一步"
                hourPicker.value = sHour
                minutePicker.value = sMin
            } else {
                titleView.text = "关闭时间"
                stepHintView.text = "2 / 2"
                nextBtn.text = "完成"
                hourPicker.value = eHour
                minutePicker.value = eMin
            }
        }

        backBtn.setOnClickListener {
            if (step == 1) {
                eHour = hourPicker.value
                eMin = minutePicker.value
                applyStep(0)
            } else {
                dialog.dismiss()
            }
        }

        nextBtn.setOnClickListener {
            if (step == 0) {
                sHour = hourPicker.value
                sMin = minutePicker.value
                applyStep(1)
            } else {
                eHour = hourPicker.value
                eMin = minutePicker.value
                dialog.dismiss()
                onSaved(sHour, sMin, eHour, eMin)
            }
        }

        btnRow.addView(backBtn)
        btnRow.addView(nextBtn)
        container.addView(titleView)
        container.addView(stepHintView)
        container.addView(pickerRow)
        container.addView(btnRow)
        root.addView(container)

        applyStep(0)
        dialog.setContentView(root)
        dialog.show()
        return dialog
    }
}
