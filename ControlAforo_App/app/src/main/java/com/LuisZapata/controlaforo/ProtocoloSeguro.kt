package com.LuisZapata.controlaforo

import java.security.SecureRandom
import javax.crypto.Cipher
import javax.crypto.Mac
import javax.crypto.spec.GCMParameterSpec
import javax.crypto.spec.SecretKeySpec

/**
 * Protocolo seguro con el ESP32 (firmware 4.0).
 *
 *  1. ESP32 -> app:  HELLO,ControlAforo-ESP32,4.0,<desafío 16 hex>
 *  2. app -> ESP32:  AUTH2,<nonce 16 hex>,<HMAC-SHA256(clave, "AUTH|desafío|nonce")>
 *     La clave nunca viaja por la red.
 *  3. Desde ahí cada mensaje viaja como  $<secuencia>,<hex(AES-128-GCM(texto*CRC16))>
 *     - AES-GCM cifra y detecta cualquier alteración (etiqueta de 16 bytes).
 *     - El CRC-16 revisa la integridad del texto ya descifrado.
 *     - La secuencia siempre sube: una trama repetida o reenviada se rechaza.
 *  Cada conexión usa llaves nuevas (una para cada sentido).
 */
class ProtocoloSeguro(private val clave: String) {

    private var kTx = ByteArray(16)     // app -> ESP32
    private var kRx = ByteArray(16)     // ESP32 -> app
    private var seqTx = 0L
    private var seqRx = 0L

    var activo = false
        private set

    sealed class Resultado {
        data class Ok(val texto: String) : Resultado()
        data class Rechazada(val motivo: String) : Resultado()
    }

    /** Recibe el HELLO del ESP32 y devuelve la línea AUTH2 que hay que enviar (o null). */
    fun responderDesafio(hello: String, nonceApp: ByteArray = nonceAleatorio()): String? {
        val p = hello.trim().split(",")
        if (p.size < 4 || p[0] != "HELLO") return null
        val desafio = p[3]
        if (!HEX_16.matches(desafio)) return null
        val nonce = hex(nonceApp)
        val base = "$desafio|$nonce"
        val mac = hmac("AUTH|$base")
        kTx = hmac("C2S|$base").copyOf(16)
        kRx = hmac("S2C|$base").copyOf(16)
        seqTx = 0
        seqRx = 0
        activo = true
        return "AUTH2,$nonce,${hex(mac)}"
    }

    fun reiniciar() {
        activo = false
        seqTx = 0
        seqRx = 0
        kTx.fill(0)
        kRx.fill(0)
    }

    /** Texto -> trama cifrada. */
    fun cifrar(texto: String): String {
        val plano = "$texto*${crcHex(texto)}".toByteArray(Charsets.US_ASCII)
        seqTx++
        val c = Cipher.getInstance("AES/GCM/NoPadding")
        c.init(Cipher.ENCRYPT_MODE, SecretKeySpec(kTx, "AES"), GCMParameterSpec(128, iv(seqTx)))
        return "$" + seqTx + "," + hex(c.doFinal(plano))
    }

    /** Trama cifrada -> texto, revisando secuencia, GCM y CRC. */
    fun descifrar(linea: String): Resultado {
        if (!linea.startsWith("$")) return Resultado.Rechazada("SIN_CIFRAR")
        val coma = linea.indexOf(',')
        if (coma < 2 || coma > 11) return Resultado.Rechazada("FORMATO")
        val seq = linea.substring(1, coma).toLongOrNull() ?: return Resultado.Rechazada("FORMATO")
        if (seq <= seqRx || seq > 0xFFFFFFFFL) return Resultado.Rechazada("REPETIDA")
        val datos = deHex(linea.substring(coma + 1)) ?: return Resultado.Rechazada("FORMATO")
        if (datos.size < 16 + 6) return Resultado.Rechazada("FORMATO")

        val plano = try {
            val c = Cipher.getInstance("AES/GCM/NoPadding")
            c.init(Cipher.DECRYPT_MODE, SecretKeySpec(kRx, "AES"), GCMParameterSpec(128, iv(seq)))
            c.doFinal(datos)
        } catch (e: Exception) {
            return Resultado.Rechazada("ALTERADA")
        }
        if (plano.any { it < 32 || it > 126 }) return Resultado.Rechazada("FORMATO")
        val texto = String(plano, Charsets.US_ASCII)
        val ast = texto.lastIndexOf('*')
        if (ast < 0 || texto.length - ast != 5) return Resultado.Rechazada("CRC")
        val cuerpo = texto.substring(0, ast)
        if (!texto.substring(ast + 1).equals(crcHex(cuerpo), ignoreCase = true)) {
            return Resultado.Rechazada("CRC")
        }
        seqRx = seq
        return Resultado.Ok(cuerpo)
    }

    private fun hmac(msg: String): ByteArray {
        val m = Mac.getInstance("HmacSHA256")
        m.init(SecretKeySpec(clave.toByteArray(Charsets.UTF_8), "HmacSHA256"))
        return m.doFinal(msg.toByteArray(Charsets.US_ASCII))
    }

    companion object {
        private val HEX_16 = Regex("^[0-9A-Fa-f]{16}$")

        fun nonceAleatorio(): ByteArray = ByteArray(8).also { SecureRandom().nextBytes(it) }

        // CRC-16/CCITT-FALSE, igual al del ESP32. "123456789" -> 29B1
        fun crc16(datos: ByteArray): Int {
            var crc = 0xFFFF
            for (b in datos) {
                crc = crc xor ((b.toInt() and 0xFF) shl 8)
                repeat(8) {
                    crc = if (crc and 0x8000 != 0) (crc shl 1) xor 0x1021 else crc shl 1
                    crc = crc and 0xFFFF
                }
            }
            return crc
        }

        fun crcHex(texto: String) = "%04X".format(crc16(texto.toByteArray(Charsets.US_ASCII)))

        fun hex(b: ByteArray) = b.joinToString("") { "%02X".format(it.toInt() and 0xFF) }

        fun deHex(s: String): ByteArray? {
            if (s.length % 2 != 0) return null
            val out = ByteArray(s.length / 2)
            for (i in out.indices) {
                val a = Character.digit(s[2 * i], 16)
                val b = Character.digit(s[2 * i + 1], 16)
                if (a < 0 || b < 0) return null
                out[i] = ((a shl 4) or b).toByte()
            }
            return out
        }

        private fun iv(seq: Long): ByteArray {
            val iv = ByteArray(12)
            iv[8] = (seq ushr 24).toByte()
            iv[9] = (seq ushr 16).toByte()
            iv[10] = (seq ushr 8).toByte()
            iv[11] = seq.toByte()
            return iv
        }
    }
}
