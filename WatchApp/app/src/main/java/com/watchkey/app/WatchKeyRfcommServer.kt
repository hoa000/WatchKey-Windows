package com.watchkey.app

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

/**
 * 经典蓝牙 RFCOMM（SPP）按需直连服务端（v2：双向 PC 身份验签 + 独立工作线程与超时保护）。
 *
 * 协议帧格式（大端）：
 * - Request : [len(2B BE)][op(1B)][payload...]
 *     - op=0x00 (AUTH)    : payload = 16B nonce
 *     - op=0x01 (UNWRAP)  : payload = 16B nonce + 65B pcEphPub + 256B wrappedDek + 64B pcSigRaw64
 *     - op=0x02 (VAULTPUB): payload = 16B nonce [+ optional 65B pcIdentityPub to bind]
 * - Response: [len(2B BE)][status(1B)][data...]
 *     - status=0x00: OK
 *     - status=0x01: Gate denied (off-wrist / locked / untrusted PC / user rejected)
 *     - status=0x02: Bad request / error
 */
class WatchKeyRfcommServer(
    private val context: Context,
    private val canSign: () -> Boolean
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
        val watchdog = timeoutScheduler?.schedule({
            try {
                if (socket.isConnected) {
                    Log.w(TAG, "RFCOMM 客户端连接超时（${CLIENT_TIMEOUT_MS}ms），强制关闭")
                    socket.close()
                }
            } catch (_: Exception) {
            }
        }, CLIENT_TIMEOUT_MS, TimeUnit.MILLISECONDS)

        try {
            handleClient(socket)
        } finally {
            watchdog?.cancel(false)
        }
    }

    private fun handleClient(socket: BluetoothSocket) {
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

                if (!canSign()) {
                    Log.w(TAG, "在腕/锁屏门禁未通过，拒绝 RFCOMM 请求")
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
                        if (payload.size != 16 + 65 + 256 + 64) {
                            Log.w(TAG, "拒绝 UNWRAP：payload 长度不匹配（expect=401, got=${payload.size}）")
                            sendResponse(output, 0x02, ByteArray(0))
                            return
                        }
                        val nonce = payload.copyOfRange(0, 16)
                        val pcEphPub = payload.copyOfRange(16, 81)
                        val wrappedDek = payload.copyOfRange(81, 337)
                        val pcSigRaw64 = payload.copyOfRange(337, 401)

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

                        val needConfirm = context
                            .getSharedPreferences(WatchKeyService.PREFS_NAME, Context.MODE_PRIVATE)
                            .getBoolean(WatchKeyService.KEY_CONFIRM_UNLOCK_POPUP, false)
                        var userConfirmed = false
                        if (needConfirm) {
                            if (!WatchKeyConfirmCoordinator.requestUserConfirmation(context)) {
                                sendResponse(output, 0x01, ByteArray(0))
                                return
                            }
                            userConfirmed = true
                        }

                        val resp = WatchKeyVaultKeyManager.unwrapAndRewrapDek(
                            nonce = nonce,
                            pcEphPubUncompressed = pcEphPub,
                            wrappedDek = wrappedDek,
                            userConfirmed = userConfirmed
                        )
                        sendResponse(output, 0x00, resp)
                        Log.i(TAG, "RFCOMM UNWRAP 响应已返回：len=${resp.size}, confirmed=$userConfirmed")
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
                        Log.i(TAG, "RFCOMM VAULTPUB 响应已返回：len=${resp.size}")
                    }

                    else -> {
                        sendResponse(output, 0x02, ByteArray(0))
                    }
                }
            }
        } catch (e: Exception) {
            Log.e(TAG, "RFCOMM 客户端处理异常：${e.message}", e)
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
        private const val CLIENT_TIMEOUT_MS = 18_000L
        val RFCOMM_SERVICE_UUID: UUID =
            UUID.fromString("7d2a0021-8f3b-4c91-a2d0-123456789abc")
    }
}
