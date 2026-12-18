package com.LuisZapata.controlaforo

import android.annotation.SuppressLint
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothSocket
import android.content.Context
import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkCapabilities
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.SharedFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import java.io.Closeable
import java.io.IOException
import java.io.InputStream
import java.io.OutputStream
import java.net.InetSocketAddress
import java.net.Socket
import java.util.UUID

// Lo que envía el ESP32 en cada línea EST (ya validada)
data class EstadoAforo(
    val actual: Int,
    val maximo: Int,
    val estado: String,      // NORMAL, ALERTA, LLENO, EXCEDIDO
    val modo: String,        // ENTRADA o SALIDA
    val sensorOn: Boolean,
    val sesion: String       // NINGUNO, GUARDIA o GERENTE
)

// Error que no se arregla reintentando (por ejemplo, módulo sin emparejar)
private class ErrorFatal(mensaje: String) : Exception(mensaje)

/**
 * Conexión con el ESP32 "ControlAforo" por Bluetooth o por WiFi (TCP).
 * - Autenticación por desafío-respuesta y mensajes cifrados (ver ProtocoloSeguro).
 * - Valida cada trama EST antes de mostrarla.
 * - Reconexión automática.
 */
class AforoConexion(context: Context) {

    private val appContext = context.applicationContext
    private val adapter =
        (appContext.getSystemService(Context.BLUETOOTH_SERVICE) as? BluetoothManager)?.adapter
    private val scope = CoroutineScope(Dispatchers.IO + SupervisorJob())
    private val escritura = Mutex()

    private var trabajo: Job? = null
    @Volatile private var protocolo: ProtocoloSeguro? = null
    @Volatile private var recurso: Closeable? = null
    @Volatile private var salida: OutputStream? = null
    @Volatile private var desconexionManual = false

    // Si se corta la conexión, vuelve a intentarlo solo
    var autoReconectar = true

    private val _estado = MutableStateFlow<EstadoAforo?>(null)
    val estado: StateFlow<EstadoAforo?> = _estado

    private val _conectado = MutableStateFlow(false)
    val conectado: StateFlow<Boolean> = _conectado

    private val _reconectando = MutableStateFlow(false)
    val reconectando: StateFlow<Boolean> = _reconectando

    // Eventos, confirmaciones y errores: EVT,..., OK,..., ERR,...
    private val _mensajes = MutableSharedFlow<String>(extraBufferCapacity = 20)
    val mensajes: SharedFlow<String> = _mensajes

    // ================= API PÚBLICA =================

    fun conectarBluetooth(clave: String) = iniciar { abrirBluetooth(clave) }

    fun conectarWifi(host: String, puerto: Int, clave: String) =
        iniciar { abrirWifi(host, puerto, clave) }

    // Envía un comando cifrado: SUMAR, RESTAR, RESET, MAX:25, ALERTA, SILENCIO...
    // Devuelve false si no hay una sesión segura activa.
    fun enviar(comando: String): Boolean {
        if (!_conectado.value) return false
        scope.launch { escribir(comando) }
        return true
    }

    fun desconectar() {
        desconexionManual = true
        trabajo?.cancel()
        cerrar()
        _conectado.value = false
        _reconectando.value = false
    }

    // ================= CICLO DE CONEXIÓN =================

    // abrir() devuelve el flujo de entrada y la clave compartida con el ESP32
    private fun iniciar(abrir: suspend () -> Pair<InputStream, String>) {
        trabajo?.cancel()
        cerrar()
        desconexionManual = false

        trabajo = scope.launch {
            var intentos = 0
            while (isActive && !desconexionManual) {
                var estuvoConectado = false
                var vigilante: Job? = null
                try {
                    val (entrada, clave) = abrir()
                    val p = ProtocoloSeguro(clave)
                    protocolo = p
                    fallosSeguidos = 0

                    // Si en 6 s no termina la autenticación, se corta y se reintenta
                    vigilante = launch {
                        delay(6000)
                        if (!_conectado.value) cerrar()
                    }

                    // Lee línea por línea hasta que se corte la conexión
                    entrada.bufferedReader().forEachLine { linea ->
                        val ahoraConectado = recibir(p, linea.trim())
                        if (ahoraConectado && !estuvoConectado) {
                            estuvoConectado = true
                            _reconectando.value = false
                            intentos = 0
                        }
                    }
                    throw IOException("Conexión cerrada")
                } catch (e: CancellationException) {
                    throw e
                } catch (e: ErrorFatal) {
                    _mensajes.tryEmit("ERR,CONEXION,${e.message}")
                    break
                } catch (e: Exception) {
                    if (!desconexionManual) {
                        if (estuvoConectado) _mensajes.tryEmit("EVT,CONEXION_PERDIDA")
                        else if (intentos == 0) _mensajes.tryEmit("ERR,CONEXION,${e.message}")
                    }
                } finally {
                    vigilante?.cancel()
                    cerrar()
                    _conectado.value = false
                }

                if (desconexionManual || !autoReconectar) break
                intentos++
                _reconectando.value = true
                delay(minOf(2000L * intentos, 10000L))   // 2 s, 4 s, 6 s... máximo 10 s
            }
            _reconectando.value = false
        }
    }

    // cifrado = false solo para la línea AUTH2 (antes de tener llaves de sesión)
    private suspend fun escribir(comando: String, cifrado: Boolean = true) {
        escritura.withLock {
            try {
                val linea = if (cifrado) {
                    val p = protocolo
                    if (p == null || !p.activo) return@withLock
                    p.cifrar(comando)
                } else comando
                salida?.let {
                    it.write("$linea\n".toByteArray(Charsets.US_ASCII))
                    it.flush()
                }
                delay(50) // Deja espacio entre comandos
            } catch (e: IOException) {
                cerrar()  // La lectura falla y se activa la reconexión
            }
        }
    }

    private fun cerrar() {
        try {
            recurso?.close()
        } catch (_: Exception) {
        }
        recurso = null
        salida = null
        protocolo?.reiniciar()
    }

    // ================= RECEPCIÓN =================

    @Volatile private var fallosSeguidos = 0

    // Procesa una línea recibida. Devuelve true si la sesión segura ya está activa.
    private fun recibir(p: ProtocoloSeguro, linea: String): Boolean {
        if (linea.isEmpty()) return _conectado.value

        if (!p.activo) {
            // Antes de autenticar solo se acepta el HELLO con el desafío, o un error
            when {
                linea.startsWith("HELLO,") -> {
                    val auth = p.responderDesafio(linea)
                    if (auth == null) {
                        throw ErrorFatal("La placa no usa el protocolo seguro (actualiza el firmware a la versión 4.0)")
                    }
                    scope.launch { escribir(auth, cifrado = false) }
                }
                linea.startsWith("ERR,") -> _mensajes.tryEmit(linea)
            }
            return false
        }

        when (val r = p.descifrar(linea)) {
            is ProtocoloSeguro.Resultado.Ok -> {
                fallosSeguidos = 0
                if (r.texto == "OK,AUTH") {
                    _conectado.value = true
                    scope.launch { escribir("ESTADO") }
                } else {
                    procesar(r.texto)
                }
            }
            is ProtocoloSeguro.Resultado.Rechazada -> {
                // El ESP32 rechaza la clave en texto plano (ERR,AUTH): se informa
                if (linea.startsWith("ERR,AUTH")) {
                    _mensajes.tryEmit(linea)
                } else {
                    fallosSeguidos++
                    _mensajes.tryEmit("ERR,TRAMA_${r.motivo}")
                    if (fallosSeguidos >= MAX_FALLOS) throw IOException("Demasiadas tramas inválidas")
                }
            }
        }
        return _conectado.value
    }

    private fun procesar(texto: String) {
        if (texto.startsWith("#")) return
        val p = texto.split(",")
        if (p[0] == "EST") {
            val est = validarEstado(p)
            if (est == null) {
                _mensajes.tryEmit("ERR,EST_INVALIDO")
                return
            }
            _estado.value = est
        } else {
            _mensajes.tryEmit(texto)
        }
    }

    // ================= WIFI =================

    private fun abrirWifi(host: String, puerto: Int, clave: String): Pair<InputStream, String> {
        // Usa la red WiFi aunque no tenga internet (la red propia del ESP32 no tiene)
        val red = redWifi()
        val s = red?.socketFactory?.createSocket() ?: Socket()
        recurso = s
        s.connect(InetSocketAddress(host, puerto), 5000)
        s.tcpNoDelay = true
        s.keepAlive = true
        s.soTimeout = 25000   // Sin datos en 25 s = conexión caída (el ESP32 envía algo cada 10 s)
        salida = s.getOutputStream()
        return Pair(s.getInputStream(), clave)
    }

    @Suppress("DEPRECATION")
    private fun redWifi(): Network? {
        val cm = appContext.getSystemService(Context.CONNECTIVITY_SERVICE) as? ConnectivityManager
            ?: return null
        return cm.allNetworks.firstOrNull {
            cm.getNetworkCapabilities(it)?.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) == true
        }
    }

    // ================= BLUETOOTH =================

    @SuppressLint("MissingPermission") // El permiso se pide en la Activity antes de llamar
    private suspend fun abrirBluetooth(clave: String): Pair<InputStream, String> {
        val bt = adapter ?: throw ErrorFatal("El teléfono no tiene Bluetooth")
        if (!bt.isEnabled) throw ErrorFatal("Enciende el Bluetooth del teléfono")

        // Solo el ESP32 "ControlAforo" ya emparejado (el HC-05 no soporta el protocolo seguro)
        val dispositivo = bt.bondedDevices.firstOrNull {
            it.name?.startsWith(NOMBRE_BT, ignoreCase = true) == true
        } ?: throw ErrorFatal("Primero empareja el ESP32 (ControlAforo) en Ajustes > Bluetooth")

        val s = abrirSocketBt(dispositivo)
        recurso = s
        salida = s.outputStream
        return Pair(s.inputStream, clave)
    }

    // Solo socket SEGURO: exige emparejamiento y deja el enlace Bluetooth cifrado.
    // (Se eliminaron createInsecureRfcommSocketToServiceRecord y createRfcommSocket.)
    @SuppressLint("MissingPermission")
    private suspend fun abrirSocketBt(dispositivo: BluetoothDevice): BluetoothSocket {
        var ultimoError: Exception? = null
        repeat(2) { intento ->
            val s = dispositivo.createRfcommSocketToServiceRecord(SPP_UUID)
            recurso = s
            try {
                adapter?.cancelDiscovery()
                s.connect()
                return s
            } catch (e: Exception) {
                ultimoError = e
                try { s.close() } catch (_: Exception) {}
                if (intento == 0) delay(700)
            }
        }
        throw IOException(
            "El ESP32 no responde por Bluetooth seguro. Revisa que esté encendido y emparejado " +
                "(${ultimoError?.message ?: "sin detalle"})"
        )
    }

    companion object {
        val SPP_UUID: UUID = UUID.fromString("00001101-0000-1000-8000-00805F9B34FB")
        private const val NOMBRE_BT = "ControlAforo"
        private const val MAX_FALLOS = 5

        private val ESTADOS = setOf("NORMAL", "ALERTA", "LLENO", "EXCEDIDO")
        private val MODOS = setOf("ENTRADA", "SALIDA")
        private val ROLES = setOf("NINGUNO", "GUARDIA", "GERENTE")

        // Mismo cálculo que el ESP32: ALERTA desde el 80 % del máximo
        fun estadoEsperado(actual: Int, maximo: Int): String {
            val umbral = (maximo * 80 + 99) / 100
            return when {
                actual > maximo -> "EXCEDIDO"
                actual == maximo -> "LLENO"
                actual >= umbral -> "ALERTA"
                else -> "NORMAL"
            }
        }

        /**
         * EST,<actual>,<maximo>,<estado>,<modo>,<ON|OFF>,<rol>
         * Revisa cantidad de campos, rangos, valores permitidos y que el estado
         * sea coherente con actual y máximo. Si algo no calza, devuelve null.
         */
        fun validarEstado(p: List<String>): EstadoAforo? {
            if (p.size != 7 || p[0] != "EST") return null
            val actual = p[1].toIntOrNull() ?: return null
            val maximo = p[2].toIntOrNull() ?: return null
            if (actual !in 0..999 || maximo !in 1..999) return null
            if (p[3] !in ESTADOS || p[4] !in MODOS || p[6] !in ROLES) return null
            if (p[5] != "ON" && p[5] != "OFF") return null
            if (p[3] != estadoEsperado(actual, maximo)) return null
            return EstadoAforo(actual, maximo, p[3], p[4], p[5] == "ON", p[6])
        }
    }
}
