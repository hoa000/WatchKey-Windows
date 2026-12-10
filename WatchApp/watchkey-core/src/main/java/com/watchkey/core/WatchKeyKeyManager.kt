package com.watchkey.core

import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import java.security.KeyPair
import java.security.KeyPairGenerator
import java.security.KeyStore
import java.security.MessageDigest
import java.security.PrivateKey
import java.security.Signature
import java.security.spec.ECGenParameterSpec

/**
 * WatchKey 设备身份密钥管理器（零厂商依赖）。
 *
 * 严格保持既有 Keystore 别名 `watchkey_device_identity_v1`，确保现有 OPPO Watch X3
 * 覆盖安装升级后身份指纹 100% 保持不变。
 */
object WatchKeyKeyManager {

    private const val KEY_ALIAS = "watchkey_device_identity_v1"
    private const val KEYSTORE_PROVIDER = "AndroidKeyStore"
    private const val CURVE_NAME = "secp256r1"
    private const val FINGERPRINT_DOMAIN = "WatchKey enrollment fingerprint v1"

    @Synchronized
    private fun loadOrCreateKeyPair(): KeyPair {
        val keyStore = KeyStore.getInstance(KEYSTORE_PROVIDER)
        keyStore.load(null)

        if (keyStore.containsAlias(KEY_ALIAS)) {
            val privateKey = keyStore.getKey(KEY_ALIAS, null) as? PrivateKey
                ?: throw IllegalStateException("无法读取 WatchKey 私钥")
            val certificate = keyStore.getCertificate(KEY_ALIAS)
                ?: throw IllegalStateException("无法读取 WatchKey 公钥证书")
            return KeyPair(certificate.publicKey, privateKey)
        }

        val generator = KeyPairGenerator.getInstance(
            KeyProperties.KEY_ALGORITHM_EC,
            KEYSTORE_PROVIDER
        )

        val spec = KeyGenParameterSpec.Builder(
            KEY_ALIAS,
            KeyProperties.PURPOSE_SIGN
        )
            .setAlgorithmParameterSpec(ECGenParameterSpec(CURVE_NAME))
            .setDigests(KeyProperties.DIGEST_SHA256)
            .setUserAuthenticationRequired(false)
            .build()

        generator.initialize(spec)
        return generator.generateKeyPair()
    }

    @Synchronized
    fun getPublicKeyEncoded(): ByteArray {
        return loadOrCreateKeyPair().public.encoded.copyOf()
    }

    @Synchronized
    private fun computeFingerprintHash(): ByteArray {
        val digest = MessageDigest.getInstance("SHA-256")
        digest.update(FINGERPRINT_DOMAIN.toByteArray(Charsets.UTF_8))
        digest.update(0.toByte())
        return digest.digest(getPublicKeyEncoded())
    }

    /**
     * 计算设备完整身份指纹（SHA-256 前 128 位，XXXX-XXXX-XXXX-XXXX-XXXX-XXXX-XXXX-XXXX）。
     */
    @Synchronized
    fun getFingerprint(): String {
        val hash = computeFingerprintHash()
        return hash
            .take(16)
            .joinToString("") { "%02X".format(it.toInt() and 0xFF) }
            .chunked(4)
            .joinToString("-")
    }

    /**
     * 返回用于 BLE 30 字节单包广播的 6 字节设备短指纹（对应 PC 端 12 位小写 hex device_id）。
     */
    @Synchronized
    fun getShortDeviceIdBytes(): ByteArray {
        return computeFingerprintHash().copyOfRange(0, 6)
    }

    @Synchronized
    fun sign(data: ByteArray): ByteArray {
        val keyPair = loadOrCreateKeyPair()
        val signer = Signature.getInstance("SHA256withECDSA")
        signer.initSign(keyPair.private)
        signer.update(data)
        return signer.sign()
    }
}
