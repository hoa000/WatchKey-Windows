package com.watchkey.core

import android.annotation.SuppressLint
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothServerSocket
import android.bluetooth.BluetoothSocket
import android.content.Context
import android.util.Log
import java.io.DataInputStream
import java.io.DataOutputStream
import java.util.UUID
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors
import java.util.concurrent.ScheduledExecutorService
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean

enum class RfcommPeerEvent {
    CONNECTED,
    ENROLLED,
    UNLOCKED,
    EMERGENCY_DISABLED,
    DISCONNECTED
}

/**
 * 经典蓝牙 RFCOMM（SPP）通用服务端（零厂商依赖，通过 [PresenceGate] 解耦门禁与确认弹窗）。
 */
class WatchKeyRfcommServer(
    private val context: Context,
    private val gate: PresenceGate,
    private val clientTimeoutMs: Long = DEFAULT_CLIENT_TIMEOUT_MS,
    private val isEmergencyDisablePending: () -> Boolean = { false },
    private val onEmergencyDisableConsumed: (() -> Unit)? = null,
    private val onPeerEvent: ((RfcommPeerEvent) -> Unit)? = null
) {
    private val running = AtomicBoolean(false)
    @Volatile
    private var serverSocket: BluetoothServerSocket? = null
    private var acceptThread: Thread? = null
    private var workerPool: ExecutorService? = null
    private var timeoutScheduler: ScheduledExecutorService? = null

    @SuppressLint("MissingPermission")
    fun start() {
        if (!running.compareAndSet(false, true)) return

        val manager = context.getSystemService(Context.BLUETOOTH_SERVICE) as? BluetoothManager
        val adapter = manager?.adapter
        if (adapter == null || !adapter.isEnabled) {
            running.set(false)
            return
        }

        val server = try {
            adapter.listenUsingRfcommWithServiceRecord(SERVICE_NAME, RFCOMM_SERVICE_UUID)
        } catch (e: Exception) {
            Log.e(TAG, "创建 RFCOMM 监听失败：${e.message}", e)
            running.set(false)
            return
        }

        serverSocket = server
        workerPool = Executors.newFixedThreadPool(2)
        timeoutScheduler = Executors.newSingleThreadScheduledExecutor()

        acceptThread = Thread({
            Log.i(TAG, "RFCOMM 监听已启动：uuid=$RFCOMM_SERVICE_UUID")
            while (running.get()) {
                val client: BluetoothSocket = try {
                    server.accept()
                } catch (e: Exception) {
                    if (running.get()) {
                        Log.w(TAG, "RFCOMM accept 结束：${e.message}")
                    }
                    break
                }

                val pool = workerPool
                if (pool != null && !pool.isShutdown) {
                    pool.execute { handleClientWithTimeout(client) }
                } else {
                    try { client.close() } catch (_: Exception) {}
                }
            }
            Log.i(TAG, "RFCOMM 监听线程退出")
        }, "WatchKeyRfcommAccept").apply {
            isDaemon = true
            start()
        }
    }

    fun stop() {
        if (!running.compareAndSet(true, false)) return
        try {
            serverSocket?.close()
        } catch (_: Exception) {
        }
        serverSocket = null
        acceptThread = null
        workerPool?.shutdownNow()
        workerPool = null
        timeoutScheduler?.shutdownNow()
        timeoutScheduler = null
    }

    private fun handleClientWithTimeout(socket: BluetoothSocket) {
        val watchdogRef = java.util.concurrent.atomic.AtomicReference<java.util.concurrent.ScheduledFuture<*>?>(null)
        fun scheduleWatchdog(timeoutMs: Long) {
            watchdogRef.getAndSet(
                timeoutScheduler?.schedule({
                    try {
                        if (socket.isConnected) {
                            Log.w(TAG, "RFCOMM 客户端连接超时（${timeoutMs}ms），强制关闭")
                            socket.close()
                        }
                    } catch (_: Exception) {
                    }
                }, timeoutMs, TimeUnit.MILLISECONDS)
            )?.cancel(false)
        }

        scheduleWatchdog(clientTimeoutMs)

        try {
            handleClient(socket, ::scheduleWatchdog)
        } finally {
            watchdogRef.getAndSet(null)?.cancel(false)
        }
    }

    private fun handleClient(socket: BluetoothSocket, extendTimeout: (Long) -> Unit) {
        onPeerEvent?.invoke(RfcommPeerEvent.CONNECTED)
        try {
            socket.use { s ->
                val input = DataInputStream(s.inputStream)
                val output = DataOutputStream(s.outputStream)

                val reqLen = input.readUnsignedShort()
                if (reqLen < 1 || reqLen > 1024) {
                    sendResponse(output, 0x02, ByteArray(0))
                    return
                }

                val body = ByteArray(reqLen)
                input.readFully(body)

                val op = body[0].toInt() and 0xFF
                val payload = body.copyOfRange(1, body.size)
                Log.i(TAG, "收到 RFCOMM 请求：op=$op, payloadLen=${payload.size}")

                // Emergency disable uses explicit user confirmation window and bypasses wrist-wear gating
                // so the user can still disarm the PC even while holding the watch off-wrist.
                if (op == 0x04) {
                    if (payload.size != 16) {
                        sendResponse(output, 0x02, ByteArray(0))
                        return
                    }
                    if (!isEmergencyDisablePending()) {
                        Log.w(TAG, "拒绝 EMERGENCY_DISABLE：当前无待发送的紧急解除请求")
                        sendResponse(output, 0x01, ByteArray(0))
                        return
                    }
                    val signingData =
                        "WatchKey emergency disable v1".toByteArray(Charsets.UTF_8) +
                            byteArrayOf(0x00) +
                            payload
                    val sig = WatchKeyKeyManager.sign(signingData)
                    sendResponse(output, 0x00, sig)
                    onEmergencyDisableConsumed?.invoke()
                    onPeerEvent?.invoke(RfcommPeerEvent.EMERGENCY_DISABLED)
                    Log.i(TAG, "RFCOMM EMERGENCY_DISABLE 签名已返回：len=${sig.size}")
                    return
                }

                if (!gate.canSignBase()) {
                    Log.w(TAG, "基础门禁未通过，拒绝 RFCOMM 请求")
                    sendResponse(output, 0x01, ByteArray(0))
                    return
                }

                when (op) {
                    0x00 -> {
                        if (payload.size != 16) {
                            sendResponse(output, 0x02, ByteArray(0))
                            return
                        }
                        val signingData =
                            "WatchKey authentication v1".toByteArray(Charsets.UTF_8) +
                                byteArrayOf(0x00) +
                                payload
                        val sig = WatchKeyKeyManager.sign(signingData)
                        sendResponse(output, 0x00, sig)
                        Log.i(TAG, "RFCOMM AUTH 签名已返回：len=${sig.size}")
                    }

                    0x01 -> {
                        if (payload.size != 401 && payload.size != 403) {
                            Log.w(TAG, "拒绝 UNWRAP：payload 长度不匹配（expect=401/403, got=${payload.size}）")
                            sendResponse(output, 0x02, ByteArray(0))
                            return
                        }
                        val nonce = payload.copyOfRange(0, 16)
                        val pcEphPub = payload.copyOfRange(16, 81)
                        val wrappedDek = payload.copyOfRange(81, 337)
                        val pcSigRaw64 = payload.copyOfRange(337, 401)
                        val confirmTimeoutMs: Long = if (payload.size == 403) {
                            val rawMs = ((payload[401].toInt() and 0xFF) shl 8) or (payload[402].toInt() and 0xFF)
                            rawMs.toLong().coerceIn(3_000L, 60_000L)
                        } else {
                            12_000L
                        }

                        if (!WatchKeyVaultKeyManager.verifyPcUnwrapSignature(
                                context = context,
                                nonce = nonce,
                                pcEphPub = pcEphPub,
                                wrappedDek = wrappedDek,
                                pcSigRaw64 = pcSigRaw64
                            )
                        ) {
                            sendResponse(output, 0x01, ByteArray(0))
                            return
                        }

                        val decision = gate.evaluateUnwrap()
                        val responseFlags: Byte = when (decision) {
                            GateDecision.DENY -> {
                                sendResponse(output, 0x01, ByteArray(0))
                                return
                            }
                            GateDecision.ALLOW_SILENT -> 0x00
                            GateDecision.REQUIRE_USER_CONFIRM,
                            GateDecision.REQUIRE_BIOMETRIC -> {
                                extendTimeout(maxOf(clientTimeoutMs, confirmTimeoutMs + 6_000L))
                                val conf = gate.requestConfirmation(decision, confirmTimeoutMs)
                                if (!conf.approved) {
                                    sendResponse(output, 0x01, ByteArray(0))
                                    return
                                }
                                conf.responseFlags
                            }
                        }

                        val resp = WatchKeyVaultKeyManager.unwrapAndRewrapDek(
                            nonce = nonce,
                            pcEphPubUncompressed = pcEphPub,
                            wrappedDek = wrappedDek,
                            responseFlags = responseFlags
                        )
                        sendResponse(output, 0x00, resp)
                        onPeerEvent?.invoke(RfcommPeerEvent.UNLOCKED)
                        Log.i(TAG, "RFCOMM UNWRAP 响应已返回：len=${resp.size}, flags=$responseFlags")
                    }

                    0x02 -> {
                        if (payload.size != 16 && payload.size != 16 + 65) {
                            sendResponse(output, 0x02, ByteArray(0))
                            return
                        }
                        val nonce = payload.copyOfRange(0, 16)
                        if (payload.size == 16 + 65) {
                            val pcIdentityPub = payload.copyOfRange(16, 81)
                            WatchKeyVaultKeyManager.saveBoundPcPublicKey(context, pcIdentityPub)
                        }
                        val resp = WatchKeyVaultKeyManager.buildSignedVaultPublicKeyResponse(nonce)
                        sendResponse(output, 0x00, resp)
                        onPeerEvent?.invoke(RfcommPeerEvent.ENROLLED)
                        Log.i(TAG, "RFCOMM VAULTPUB 响应已返回：len=${resp.size}")
                    }

                    0x03 -> {
                        val idPub = WatchKeyKeyManager.getPublicKeyEncoded()
                        sendResponse(output, 0x00, idPub)
                        Log.i(TAG, "RFCOMM IDENTITYPUB 响应已返回：len=${idPub.size}")
                    }

                    else -> sendResponse(output, 0x02, ByteArray(0))
                }
            }
        } catch (e: Exception) {
            Log.e(TAG, "RFCOMM 客户端处理异常：${e.message}", e)
        } finally {
            onPeerEvent?.invoke(RfcommPeerEvent.DISCONNECTED)
        }
    }

    private fun sendResponse(output: DataOutputStream, status: Int, data: ByteArray) {
        output.writeShort(1 + data.size)
        output.writeByte(status)
        if (data.isNotEmpty()) {
            output.write(data)
        }
        output.flush()
    }

    companion object {
        private const val TAG = "WatchKeyRfcomm"
        private const val SERVICE_NAME = "WatchKeyRfcomm"
        const val DEFAULT_CLIENT_TIMEOUT_MS = 18_000L
        val RFCOMM_SERVICE_UUID: UUID = UUID.fromString("7d2a0021-8f3b-4c91-a2d0-123456789abc")
    }
}
