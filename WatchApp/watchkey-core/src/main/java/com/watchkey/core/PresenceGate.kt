package com.watchkey.core

/**
 * 跨形态在场/佩戴门禁决策结果。
 */
enum class GateDecision {
    /** 允许无感放行（仅具备 LLOB 离腕传感器的手表在腕且未锁屏时） */
    ALLOW_SILENT,
    /** 需要用户主动轻触确认（手表开启弹窗，或无 LLOB 传感器的 Wear OS 降级） */
    REQUIRE_USER_CONFIRM,
    /** 需要生物识别确认（预留 Android 手机端强制路径） */
    REQUIRE_BIOMETRIC,
    /** 拒绝放行（离腕或锁屏） */
    DENY
}

data class ConfirmationResult(
    val approved: Boolean,
    val responseFlags: Byte
)

/**
 * 跨形态门禁抽象接口：由各形态 App（OPPO 手表 / Wear OS / 未来 Android 手机）实现。
 */
interface PresenceGate {
    fun canSignBase(): Boolean
    fun evaluateUnwrap(): GateDecision
    fun requestConfirmation(decision: GateDecision, timeoutMs: Long = 12_000L): ConfirmationResult
}
