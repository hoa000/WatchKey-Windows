
package com.watchkey.app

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
 * WatchKey 设备身份密钥管理器
 *
 * 私钥始终保存在 Android Keystore 中。
 * 对外只提供公钥、身份指纹和签名结果。
 */
object WatchKeyKeyManager {

    private const val KEY_ALIAS = "watchkey_device_identity_v1"
    private const val KEYSTORE_PROVIDER = "AndroidKeyStore"
    private const val CURVE_NAME = "secp256r1"

    private const val FINGERPRINT_DOMAIN =
        "WatchKey enrollment fingerprint v1"

    /**
     * 获取或创建设备身份密钥。
     * 多次调用会复用同一把密钥，不会反复生成。
     */
    @Synchronized
    private fun loadOrCreateKeyPair(): KeyPair {
        val keyStore = KeyStore.getInstance(KEYSTORE_PROVIDER)
        keyStore.load(null)

        if (keyStore.containsAlias(KEY_ALIAS)) {
            val privateKey = keyStore.getKey(
                KEY_ALIAS,
                null
            ) as? PrivateKey
                ?: throw IllegalStateException("无法读取 WatchKey 私钥")

            val certificate = keyStore.getCertificate(KEY_ALIAS)
                ?: throw IllegalStateException("无法读取 WatchKey 公钥证书")

            return KeyPair(
                certificate.publicKey,
                privateKey
            )
        }

        val generator = KeyPairGenerator.getInstance(
            KeyProperties.KEY_ALGORITHM_EC,
            KEYSTORE_PROVIDER
        )

        val spec = KeyGenParameterSpec.Builder(
            KEY_ALIAS,
            KeyProperties.PURPOSE_SIGN
        )
            .setAlgorithmParameterSpec(
                ECGenParameterSpec(CURVE_NAME)
            )
            .setDigests(KeyProperties.DIGEST_SHA256)
            .setUserAuthenticationRequired(false)
            .build()

        generator.initialize(spec)

        return generator.generateKeyPair()
    }

    /**
     * 获取 X.509 SubjectPublicKeyInfo 格式的公钥字节。
     */
    @Synchronized
    fun getPublicKeyEncoded(): ByteArray {
        return loadOrCreateKeyPair().public.encoded.copyOf()
    }

    /**
     * 计算设备身份指纹。
     * 使用 SHA-256 的前 64 位，格式为 XXXX-XXXX-XXXX-XXXX。
     */

    @Synchronized
    fun getFingerprint(): String {
        val digest = MessageDigest.getInstance("SHA-256")

        digest.update(FINGERPRINT_DOMAIN.toByteArray(Charsets.UTF_8))
        digest.update(0.toByte())

        val hash = digest.digest(getPublicKeyEncoded())

        // 取 SHA-256 前 128 位作为人工核验指纹
        return hash
            .take(16)
            .joinToString("") {
                "%02X".format(it.toInt() and 0xFF)
            }
            .chunked(4)
            .joinToString("-")
    }


    /**
     * 使用设备私钥对数据进行 ECDSA-SHA256 签名。
     * 后续挑战响应认证阶段使用。
     */
    @Synchronized
    fun sign(data: ByteArray): ByteArray {
        val keyPair = loadOrCreateKeyPair()

        val signer = Signature.getInstance("SHA256withECDSA")
        signer.initSign(keyPair.private)
        signer.update(data)

        return signer.sign()
    }
}
