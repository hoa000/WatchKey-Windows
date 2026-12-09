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
import java.util.concurrent.atomic.AtomicBoolean

/**
 * 实验 B：经典蓝牙 RFCOMM（SPP）按需直连服务端。
 *
 * 协议帧格式（大端）：
 * - Request : [len(2B BE)][op(1B)][payload...]
 *     - op=0x00 (AUTH)  : payload = 16B nonce
 *     - op=0x01 (UNWRAP): payload = 16B nonce + 65B pcEphPub + 256B wrappedDek
 * - Response: [len(2B BE)][status(1B)][data...]
 *     - status=0x00: OK
 *     - status=0x01: Gate denied (off-wrist / locked / user rejected)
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

                handleClient(client)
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
                        if (payload.size != 16 + 65 + 256) {
                            sendResponse(output, 0x02, ByteArray(0))
                            return
                        }
                        val needConfirm = context
                            .getSharedPreferences(WatchKeyService.PREFS_NAME, Context.MODE_PRIVATE)
                            .getBoolean(WatchKeyService.KEY_CONFIRM_UNLOCK_POPUP, false)
                        if (needConfirm && !WatchKeyConfirmCoordinator.requestUserConfirmation(context)) {
                            sendResponse(output, 0x01, ByteArray(0))
                            return
                        }
                        val nonce = payload.copyOfRange(0, 16)
                        val pcEphPub = payload.copyOfRange(16, 81)
                        val wrappedDek = payload.copyOfRange(81, 337)
                        val resp = WatchKeyVaultKeyManager.unwrapAndRewrapDek(
                            nonce = nonce,
                            pcEphPubUncompressed = pcEphPub,
                            wrappedDek = wrappedDek
                        )
                        sendResponse(output, 0x00, resp)
                        Log.i(TAG, "RFCOMM UNWRAP 响应已返回：len=${resp.size}")
                    }

                    0x02 -> {
                        if (payload.size != 16) {
                            sendResponse(output, 0x02, ByteArray(0))
                            return
                        }
                        val resp = WatchKeyVaultKeyManager.buildSignedVaultPublicKeyResponse(payload)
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
        val RFCOMM_SERVICE_UUID: UUID =
            UUID.fromString("7d2a0021-8f3b-4c91-a2d0-123456789abc")
    }
}
