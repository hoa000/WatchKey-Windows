package com.watchkey.app

import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import java.security.KeyPair
import java.security.KeyPairGenerator
import java.security.KeyStore
import java.security.PrivateKey
import java.security.SecureRandom
import java.security.spec.MGF1ParameterSpec
import java.security.spec.RSAKeyGenParameterSpec
import java.util.Arrays
import javax.crypto.Cipher
import javax.crypto.KeyAgreement
import javax.crypto.Mac
import javax.crypto.spec.GCMParameterSpec
import javax.crypto.spec.OAEPParameterSpec
import javax.crypto.spec.PSource
import javax.crypto.spec.SecretKeySpec
import java.security.KeyFactory
import java.security.MessageDigest
import java.security.spec.ECGenParameterSpec
import java.security.spec.ECPoint
import java.security.spec.ECPublicKeySpec
import java.security.interfaces.ECPublicKey
import java.math.BigInteger

/**
 * WatchKey 密码保险库独立包装密钥管理器。
 *
 * 严格与现有身份密钥 [WatchKeyKeyManager] (`watchkey_device_identity_v1`) 隔离：
 * - 使用独立别名 `watchkey_vault_wrap_v1`（RSA-2048 OAEP-SHA256）保存在 Android Keystore 中。
 * - 私钥永不离开 Keystore；仅在通过 LLOB 在腕与 Keyguard 门禁后解包 PC 传来的 WrappedDEK，
 *   并立即使用本次一次性 ECDH P-256 会话密钥重封装返回，随后清零内存中的 DEK。
 */
object WatchKeyVaultKeyManager {

    private const val VAULT_KEY_ALIAS = "watchkey_vault_wrap_v1"
    private const val KEYSTORE_PROVIDER = "AndroidKeyStore"
    private const val REWRAP_INFO = "WatchKey vault rewrap v1"
    private const val VAULT_PUBKEY_SIGN_DOMAIN = "WatchKey vault pubkey v1"
    private const val VAULT_UNWRAP_SIGN_DOMAIN = "WatchKey vault unwrap v1"

    @Synchronized
    private fun loadOrCreateVaultKeyPair(): KeyPair {
        val keyStore = KeyStore.getInstance(KEYSTORE_PROVIDER)
        keyStore.load(null)

        if (keyStore.containsAlias(VAULT_KEY_ALIAS)) {
            val privateKey = keyStore.getKey(VAULT_KEY_ALIAS, null) as? PrivateKey
                ?: throw IllegalStateException("无法读取 WatchKey 保险库私钥")
            val cert = keyStore.getCertificate(VAULT_KEY_ALIAS)
                ?: throw IllegalStateException("无法读取 WatchKey 保险库公钥证书")
            return KeyPair(cert.publicKey, privateKey)
        }

        val generator = KeyPairGenerator.getInstance(
            KeyProperties.KEY_ALGORITHM_RSA,
            KEYSTORE_PROVIDER
        )

        // Android 11 Keystore OAEPWithSHA-256AndMGF1Padding 需要同时声明 SHA256 与 SHA1 摘要
        val spec = KeyGenParameterSpec.Builder(
            VAULT_KEY_ALIAS,
            KeyProperties.PURPOSE_DECRYPT
        )
            .setAlgorithmParameterSpec(
                RSAKeyGenParameterSpec(2048, RSAKeyGenParameterSpec.F4)
            )
            .setDigests(KeyProperties.DIGEST_SHA256, KeyProperties.DIGEST_SHA1)
            .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_RSA_OAEP)
            .setUserAuthenticationRequired(false)
            .build()

        generator.initialize(spec)
        return generator.generateKeyPair()
    }

    @Synchronized
    fun getVaultPublicKeyEncoded(): ByteArray {
        return loadOrCreateVaultKeyPair().public.encoded.copyOf()
    }

    /**
     * 构造受现有身份密钥签名的保险库公钥响应包：
     * [ver(1B)=0x02][pubLen(2B BE)][vaultPubDer(294B)][sigLen(1B)][ecdsaDerSig]
     */
    fun buildSignedVaultPublicKeyResponse(nonce: ByteArray): ByteArray {
        require(nonce.size == 16) { "nonce must be 16 bytes" }
        val pubDer = getVaultPublicKeyEncoded()
        val pubHash = sha256(pubDer)
        val signInput = VAULT_PUBKEY_SIGN_DOMAIN.toByteArray(Charsets.UTF_8) +
                byteArrayOf(0x00) +
                nonce +
                pubHash
        val sig = WatchKeyKeyManager.sign(signInput)

        val out = ByteArray(1 + 2 + pubDer.size + 1 + sig.size)
        var pos = 0
        out[pos++] = 0x02
        out[pos++] = ((pubDer.size ushr 8) and 0xFF).toByte()
        out[pos++] = (pubDer.size and 0xFF).toByte()
        System.arraycopy(pubDer, 0, out, pos, pubDer.size)
        pos += pubDer.size
        out[pos++] = (sig.size and 0xFF).toByte()
        System.arraycopy(sig, 0, out, pos, sig.size)
        return out
    }

    /**
     * 解包 PC 传来的 RSA-OAEP 密文 DEK，并用一次性 ECDH P-256 + HKDF-SHA256 + AES-256-GCM
     * 重封装给本次 Windows 会话，同时用现有身份密钥签名防篡改。
     *
     * 返回格式（总长约 199 字节）：
     * [ver(1B)=0x01][watchEphPub(65B)][gcmIv(12B)][ctAndTag(48B)][sigLen(1B)][ecdsaDerSig(70-72B)]
     */
    fun unwrapAndRewrapDek(
        nonce: ByteArray,
        pcEphPubUncompressed: ByteArray,
        wrappedDek: ByteArray
    ): ByteArray {
        require(nonce.size == 16) { "nonce must be 16 bytes" }
        require(pcEphPubUncompressed.size == 65 && pcEphPubUncompressed[0] == 0x04.toByte()) {
            "invalid PC ephemeral P-256 public key"
        }
        require(wrappedDek.size == 256) { "expected 256-byte RSA-2048 wrapped DEK" }

        val vaultKeyPair = loadOrCreateVaultKeyPair()
        val rsaCipher = Cipher.getInstance("RSA/ECB/OAEPWithSHA-256AndMGF1Padding")
        val oaepParams = OAEPParameterSpec(
            "SHA-256",
            "MGF1",
            MGF1ParameterSpec.SHA1,
            PSource.PSpecified.DEFAULT
        )
        rsaCipher.init(Cipher.DECRYPT_MODE, vaultKeyPair.private, oaepParams)

        val dek = rsaCipher.doFinal(wrappedDek)
        var sharedSecret: ByteArray? = null
        var wrapKey: ByteArray? = null

        try {
            require(dek.size == 32) { "unwrapped DEK must be 32 bytes" }

            // 1. 生成一次性临时 ECDH P-256 密钥对（纯内存）
            val ecGen = KeyPairGenerator.getInstance("EC")
            ecGen.initialize(ECGenParameterSpec("secp256r1"))
            val watchEphPair = ecGen.generateKeyPair()
            val watchEphPub = encodeUncompressedEcPoint(watchEphPair.public as ECPublicKey)
            val pcPublicKey = decodeUncompressedP256PublicKey(
                pcEphPubUncompressed,
                (watchEphPair.public as ECPublicKey).params
            )

            // 2. 计算 ECDH 共享密钥并 HKDF-SHA256 派生 32B 重封装密钥
            val ka = KeyAgreement.getInstance("ECDH")
            ka.init(watchEphPair.private)
            ka.doPhase(pcPublicKey, true)
            sharedSecret = ka.generateSecret()

            wrapKey = hkdfSha256(
                ikm = sharedSecret,
                salt = nonce,
                info = REWRAP_INFO.toByteArray(Charsets.UTF_8),
                length = 32
            )

            // 3. AES-256-GCM 重封装 DEK
            val iv = ByteArray(12)
            SecureRandom().nextBytes(iv)
            val aad = REWRAP_INFO.toByteArray(Charsets.UTF_8) + nonce

            val gcm = Cipher.getInstance("AES/GCM/NoPadding")
            gcm.init(
                Cipher.ENCRYPT_MODE,
                SecretKeySpec(wrapKey, "AES"),
                GCMParameterSpec(128, iv)
            )
            gcm.updateAAD(aad)
            val ctAndTag = gcm.doFinal(dek) // 32B ct + 16B tag = 48B

            // 4. 用现有设备身份密钥对解包响应进行绑定签名
            val envelopeBlob = watchEphPub + iv + ctAndTag
            val signInput = VAULT_UNWRAP_SIGN_DOMAIN.toByteArray(Charsets.UTF_8) +
                    byteArrayOf(0x00) +
                    nonce +
                    sha256(pcEphPubUncompressed) +
                    sha256(envelopeBlob)
            val sig = WatchKeyKeyManager.sign(signInput)

            val out = ByteArray(1 + envelopeBlob.size + 1 + sig.size)
            var pos = 0
            out[pos++] = 0x01
            System.arraycopy(envelopeBlob, 0, out, pos, envelopeBlob.size)
            pos += envelopeBlob.size
            out[pos++] = (sig.size and 0xFF).toByte()
            System.arraycopy(sig, 0, out, pos, sig.size)
            return out
        } finally {
            Arrays.fill(dek, 0.toByte())
            sharedSecret?.let { Arrays.fill(it, 0.toByte()) }
            wrapKey?.let { Arrays.fill(it, 0.toByte()) }
        }
    }

    private fun encodeUncompressedEcPoint(pub: ECPublicKey): ByteArray {
        val x = bigIntToFixed32(pub.w.affineX)
        val y = bigIntToFixed32(pub.w.affineY)
        val out = ByteArray(65)
        out[0] = 0x04
        System.arraycopy(x, 0, out, 1, 32)
        System.arraycopy(y, 0, out, 33, 32)
        return out
    }

    private fun decodeUncompressedP256PublicKey(
        uncompressed: ByteArray,
        params: java.security.spec.ECParameterSpec
    ): ECPublicKey {
        val x = BigInteger(1, uncompressed.copyOfRange(1, 33))
        val y = BigInteger(1, uncompressed.copyOfRange(33, 65))
        val spec = ECPublicKeySpec(ECPoint(x, y), params)
        return KeyFactory.getInstance("EC").generatePublic(spec) as ECPublicKey
    }

    private fun bigIntToFixed32(v: BigInteger): ByteArray {
        val raw = v.toByteArray()
        val out = ByteArray(32)
        if (raw.size == 32) {
            System.arraycopy(raw, 0, out, 0, 32)
        } else if (raw.size > 32) {
            System.arraycopy(raw, raw.size - 32, out, 0, 32)
        } else {
            System.arraycopy(raw, 0, out, 32 - raw.size, raw.size)
        }
        return out
    }

    private fun sha256(data: ByteArray): ByteArray {
        return MessageDigest.getInstance("SHA-256").digest(data)
    }

    private fun hkdfSha256(
        ikm: ByteArray,
        salt: ByteArray,
        info: ByteArray,
        length: Int
    ): ByteArray {
        val extractMac = Mac.getInstance("HmacSHA256")
        extractMac.init(SecretKeySpec(salt, "HmacSHA256"))
        val prk = extractMac.doFinal(ikm)
        try {
            val expandMac = Mac.getInstance("HmacSHA256")
            expandMac.init(SecretKeySpec(prk, "HmacSHA256"))
            expandMac.update(info)
            expandMac.update(0x01.toByte())
            val okm = expandMac.doFinal()
            return okm.copyOf(length)
        } finally {
            Arrays.fill(prk, 0.toByte())
        }
    }
}
