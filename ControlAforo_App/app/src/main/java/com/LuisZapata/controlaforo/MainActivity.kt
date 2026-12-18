package com.LuisZapata.controlaforo

import android.Manifest
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Color
import android.os.Build
import android.os.Bundle
import android.os.VibrationEffect
import android.util.Patterns
import android.view.inputmethod.EditorInfo
import android.os.Vibrator
import android.view.View
import android.widget.Toast
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.ContextCompat
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.lifecycleScope
import androidx.lifecycle.repeatOnLifecycle
import com.LuisZapata.controlaforo.databinding.ActivityMainBinding
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch

class MainActivity : AppCompatActivity() {

    companion object {
        const val CLAVE_APP = "CA-2026"          // Debe ser igual a CLAVE_APP del ESP32
        const val PUERTO_WIFI = 5000
        const val IP_POR_DEFECTO = "192.168.4.1" // IP de la red propia del ESP32
        const val PERMISO_RED_LOCAL = "android.permission.ACCESS_LOCAL_NETWORK" // Android 17+
        const val ESPERA_CONFIRMACION_MS = 3000L
    }

    private lateinit var binding: ActivityMainBinding
    private lateinit var dbHelper: DatabaseHelper
    private lateinit var conexion: AforoConexion

    private var contador = 0
    private var limite = 10
    private var esGerente = false
    private var estabaLleno = false      // Para registrar la alerta una sola vez
    private var sesionPlaca = "NINGUNO"  // Tarjeta RFID activa en la placa
    private var modoWifi = false
    private var ipActual = ""        // IP a la que se está conectado (modo WiFi)
    private var puertoActual = PUERTO_WIFI

    // Comando enviado que espera "OK,<cmd>" o "ERR,..." del ESP32
    private var comandoPendiente: String? = null
    private var esperaConfirmacion: Job? = null

    // Cambios hechos sin conexión, para sincronizar al reconectar
    private var deltaPendiente = 0
    private var resetPendiente = false
    private var maxPendiente = 0         // 0 = sin cambio pendiente
    private var sincronizando = false

    // Pide los permisos que falten (Bluetooth o red local, según el modo)
    private val pedirPermisos = registerForActivityResult(
        ActivityResultContracts.RequestMultiplePermissions()
    ) { resultado ->
        if (resultado.values.all { it }) {
            conectar()
        } else {
            aviso("Sin el permiso no se puede conectar")
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        binding = ActivityMainBinding.inflate(layoutInflater)
        setContentView(binding.root)

        dbHelper = DatabaseHelper(this)
        conexion = AforoConexion(this)

        val prefs = getSharedPreferences("AforoPrefs", Context.MODE_PRIVATE)
        contador = prefs.getInt("contador_aforo", 0)
        limite = prefs.getInt("limite_aforo", 10)
        estabaLleno = contador >= limite
        deltaPendiente = prefs.getInt("delta_pendiente", 0)
        resetPendiente = prefs.getBoolean("reset_pendiente", false)
        maxPendiente = prefs.getInt("max_pendiente", 0)
        modoWifi = prefs.getBoolean("modo_wifi", false)
        binding.etIp.setText(prefs.getString("ip_esp32", IP_POR_DEFECTO))
        binding.etPuerto.setText(prefs.getInt("puerto_esp32", PUERTO_WIFI).toString())

        esGerente = intent.getStringExtra("ROL") == "GERENTE"
        binding.panelGerente.visibility = if (esGerente) View.VISIBLE else View.GONE
        mostrarRol()

        // --- Selector Bluetooth / WiFi ---
        binding.grupoModo.check(if (modoWifi) R.id.btnModoWifi else R.id.btnModoBt)
        binding.panelWifi.visibility = if (modoWifi) View.VISIBLE else View.GONE
        binding.grupoModo.addOnButtonCheckedListener { _, idBoton, marcado ->
            if (!marcado) return@addOnButtonCheckedListener
            modoWifi = idBoton == R.id.btnModoWifi
            binding.panelWifi.visibility = if (modoWifi) View.VISIBLE else View.GONE
            prefs.edit().putBoolean("modo_wifi", modoWifi).apply()
            if (conexion.conectado.value || conexion.reconectando.value) conexion.desconectar()
        }

        // --- Tocar el texto conecta o desconecta ---
        binding.tvBluetooth.setOnClickListener {
            if (conexion.conectado.value || conexion.reconectando.value) {
                conexion.desconectar()
            } else {
                iniciarConexion()
            }
        }
        // --- Conectar al ESP32 escribiendo su IP ---
        binding.btnConectarIp.setOnClickListener { alPresionarConectarIp() }
        binding.etIp.setOnEditorActionListener { _, accion, _ ->
            if (accion == EditorInfo.IME_ACTION_DONE) { alPresionarConectarIp(); true } else false
        }
        observarConexion()

        // --- Botones para GUARDIA y GERENTE ---
        binding.btnCerrarSesion.setOnClickListener {
            conexion.desconectar()
            startActivity(Intent(this, LoginActivity::class.java))
            finish()
        }

        // Con conexión: se envía la orden y el número cambia SOLO cuando el ESP32
        // confirma (OK + nueva trama EST). Sin conexión: se cuenta en el teléfono
        // y el cambio queda guardado para sincronizar al reconectar.
        binding.btnIngreso.setOnClickListener {
            if (conexion.conectado.value) {
                enviarConConfirmacion("SUMAR")
            } else {
                contador = (contador + 1).coerceAtMost(999)
                deltaPendiente++
                guardarPendientes()
                actualizar()
                aviso("Sin conexión: se sincronizará con la placa")
            }
        }

        binding.btnSalida.setOnClickListener {
            if (conexion.conectado.value) {
                enviarConConfirmacion("RESTAR")
            } else {
                if (contador == 0) return@setOnClickListener
                contador--
                deltaPendiente--
                guardarPendientes()
                actualizar()
                aviso("Sin conexión: se sincronizará con la placa")
            }
        }

        binding.btnAlerta.setOnClickListener {
            if (requiereConexion()) enviarConConfirmacion("ALERTA")
        }

        binding.btnSilencio.setOnClickListener {
            if (requiereConexion()) enviarConConfirmacion("SILENCIO")
        }

        // --- Botones solo para GERENTE ---
        binding.btnGuardarLimite.setOnClickListener {
            val n = binding.etLimite.text.toString().toIntOrNull()
            if (esGerente && n != null && n in 1..999) {
                if (conexion.conectado.value) {
                    enviarConConfirmacion("MAX:$n")
                } else {
                    limite = n
                    maxPendiente = n
                    guardarPendientes()
                    actualizar()
                    aviso("Sin conexión: el límite $n se enviará al reconectar")
                }
            } else {
                binding.etLimite.error = "Ingresa un número entre 1 y 999"
            }
        }

        binding.btnReiniciar.setOnClickListener {
            if (!esGerente) return@setOnClickListener
            if (conexion.conectado.value) {
                enviarConConfirmacion("RESET")
            } else {
                contador = 0
                resetPendiente = true
                deltaPendiente = 0
                guardarPendientes()
                actualizar()
                aviso("Sin conexión: el reinicio se enviará al reconectar")
            }
        }

        binding.btnVerHistorial.setOnClickListener {
            startActivity(Intent(this, HistorialActivity::class.java))
        }

        actualizar()
    }

    override fun onDestroy() {
        super.onDestroy()
        conexion.desconectar()
    }

    // ================= CONEXIÓN =================

    private fun iniciarConexion() {
        val permisos = mutableListOf<String>()
        if (!modoWifi && Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            permisos.add(Manifest.permission.BLUETOOTH_CONNECT)
        }
        if (modoWifi && Build.VERSION.SDK_INT >= 37) {
            permisos.add(PERMISO_RED_LOCAL)
        }
        val faltan = permisos.filter {
            ContextCompat.checkSelfPermission(this, it) != PackageManager.PERMISSION_GRANTED
        }
        if (faltan.isEmpty()) conectar() else pedirPermisos.launch(faltan.toTypedArray())
    }

    // Botón "CONECTAR POR IP": conecta o, si ya está conectado, desconecta
    private fun alPresionarConectarIp() {
        if (conexion.conectado.value || conexion.reconectando.value) {
            conexion.desconectar()
            return
        }
        if (leerIpYPuerto()) iniciarConexion()
    }

    // Valida lo escrito. Acepta "192.168.1.50" o "192.168.1.50:5000"
    private fun leerIpYPuerto(): Boolean {
        binding.tilIp.error = null
        binding.tilPuerto.error = null
        var texto = binding.etIp.text.toString().trim()
        var puerto = binding.etPuerto.text.toString().trim().toIntOrNull()

        if (texto.contains(":")) {
            val partes = texto.split(":")
            texto = partes[0]
            puerto = partes.getOrNull(1)?.toIntOrNull()
            binding.etIp.setText(texto)
            if (puerto != null) binding.etPuerto.setText(puerto.toString())
        }
        if (texto.isEmpty() || !Patterns.IP_ADDRESS.matcher(texto).matches()) {
            binding.tilIp.error = "IP no válida (ej: 192.168.4.1)"
            return false
        }
        if (puerto == null || puerto !in 1..65535) {
            binding.tilPuerto.error = "1-65535"
            return false
        }
        ipActual = texto
        puertoActual = puerto
        getSharedPreferences("AforoPrefs", Context.MODE_PRIVATE).edit()
            .putString("ip_esp32", ipActual)
            .putInt("puerto_esp32", puertoActual)
            .apply()
        return true
    }

    private fun conectar() {
        binding.tvBluetooth.setTextColor(Color.parseColor("#F9A825"))
        if (modoWifi) {
            if (!leerIpYPuerto()) return
            binding.tvBluetooth.text = "🟡 Conectando a $ipActual:$puertoActual..."
            conexion.conectarWifi(ipActual, puertoActual, CLAVE_APP)
        } else {
            binding.tvBluetooth.text = "🟡 Conectando por Bluetooth..."
            conexion.conectarBluetooth(CLAVE_APP)
        }
    }

    private fun mostrarEstadoConexion() {
        val via = if (modoWifi) "WiFi ($ipActual)" else "Bluetooth"
        val ocupado = conexion.conectado.value || conexion.reconectando.value
        binding.btnConectarIp.text = if (ocupado) "DESCONECTAR" else "CONECTAR POR IP"
        binding.etIp.isEnabled = !ocupado
        binding.etPuerto.isEnabled = !ocupado
        when {
            conexion.conectado.value -> {
                binding.tvBluetooth.text = "🟢 Conectado por $via (toca para desconectar)"
                binding.tvBluetooth.setTextColor(Color.parseColor("#388E3C"))
            }
            conexion.reconectando.value -> {
                binding.tvBluetooth.text = "🟡 Reconectando por $via... (toca para cancelar)"
                binding.tvBluetooth.setTextColor(Color.parseColor("#F9A825"))
            }
            else -> {
                binding.tvBluetooth.text = "🔴 Desconectado (toca para conectar)"
                binding.tvBluetooth.setTextColor(Color.parseColor("#C62828"))
            }
        }
    }

    private fun observarConexion() {
        lifecycleScope.launch {
            repeatOnLifecycle(Lifecycle.State.STARTED) {

                launch {
                    conexion.conectado.collect { conectado ->
                        mostrarEstadoConexion()
                        if (!conectado) terminarEspera()   // Fail-safe: nada queda "esperando"
                    }
                }
                launch { conexion.reconectando.collect { mostrarEstadoConexion() } }

                // Aforo que envía la placa (línea EST ya validada): manda sobre el del teléfono
                launch {
                    conexion.estado.collect { est ->
                        if (est != null && conexion.conectado.value) {
                            if (hayPendientes() && !sincronizando) {
                                sincronizar(est)
                            } else if (!hayPendientes()) {
                                contador = est.actual
                                limite = est.maximo
                            }
                            sesionPlaca = est.sesion
                            mostrarRol()
                            actualizar()
                        }
                    }
                }

                // Eventos y errores
                launch {
                    conexion.mensajes.collect { procesarMensaje(it) }
                }
            }
        }
    }

    private fun procesarMensaje(linea: String) {
        val p = linea.split(",")
        // Confirmación o rechazo del comando que estaba esperando
        val pendiente = comandoPendiente
        if (pendiente != null) {
            if (linea == "OK,$pendiente") {
                terminarEspera()
                if (sincronizando) terminarSincronizacion()
                return
            }
            if (linea.startsWith("ERR,") && !linea.startsWith("ERR,TRAMA") &&
                !linea.startsWith("ERR,CONEXION") && linea != "ERR,EST_INVALIDO") {
                terminarEspera()
                if (sincronizando) sincronizando = false
                aviso("La placa rechazó la orden: ${p.drop(1).joinToString(" ")}")
                return
            }
        }
        when {
            linea.startsWith("ERR,TRAMA") ->
                aviso("Se descartó un mensaje dañado o alterado")
            linea == "ERR,EST_INVALIDO" ->
                aviso("Estado incoherente recibido: se ignoró")
            linea.startsWith("ERR,CONEXION") ->
                Toast.makeText(this,
                    if (modoWifi) "No se pudo conectar a $ipActual:$puertoActual\nMotivo: ${p.drop(2).joinToString(",")}"
                    else "No se pudo conectar: ${p.drop(2).joinToString(",")}",
                    Toast.LENGTH_LONG).show()
            linea == "EVT,CONEXION_PERDIDA" ->
                aviso("Se perdió la conexión. Reconectando...")
            linea.startsWith("ERR,AUTH") -> {
                aviso("Clave rechazada por el ESP32: revisa CLAVE_APP")
                conexion.desconectar()
            }
            linea == "ERR,SERVIDOR_LLENO" ->
                aviso("El ESP32 ya tiene el máximo de teléfonos conectados")
            linea.startsWith("EVT,VISITA_RECHAZADA") ->
                aviso("Visitante rechazado: aforo completo")
            linea.startsWith("EVT,PERSONAL") ->
                aviso("Tarjeta de ${p.getOrNull(2) ?: "personal"} en la placa")
            linea.startsWith("EVT,BOTON,RESET_DENEGADO") ->
                aviso("Reinicio en la placa denegado: falta tarjeta de GERENTE")
            linea.startsWith("EVT,OBSTRUCCION") && !linea.contains("FIN") ->
                aviso("El sensor está obstruido")
            linea == "ERR,AFORO_EN_CERO" ->
                aviso("El aforo ya está en 0")
            linea.startsWith("ERR,") &&
                !linea.contains("LCD_NO_DETECTADA") && !linea.contains("RFID_NO_DETECTADO") ->
                aviso("Placa: ${p.drop(1).joinToString(" ")}")
        }
    }

    // ================= CONFIRMACIÓN DE COMANDOS =================

    private fun enviarConConfirmacion(comando: String) {
        if (comandoPendiente != null) {
            aviso("Esperando confirmación de la placa...")
            return
        }
        if (!conexion.enviar(comando)) {
            aviso("Sin conexión segura con la placa")
            return
        }
        comandoPendiente = comando.substringBefore(":")   // OK,MAX / OK,SET / OK,SUMAR...
        habilitarBotones(false)
        esperaConfirmacion = lifecycleScope.launch {
            delay(ESPERA_CONFIRMACION_MS)
            if (comandoPendiente != null) {
                terminarEspera()
                sincronizando = false
                aviso("La placa no confirmó la orden: no se aplicó")
                conexion.enviar("ESTADO")   // Vuelve a pedir el estado real
            }
        }
    }

    private fun terminarEspera() {
        comandoPendiente = null
        esperaConfirmacion?.cancel()
        esperaConfirmacion = null
        habilitarBotones(true)
    }

    private fun habilitarBotones(activos: Boolean) {
        binding.btnIngreso.isEnabled = activos
        binding.btnSalida.isEnabled = activos
        binding.btnAlerta.isEnabled = activos
        binding.btnSilencio.isEnabled = activos
        binding.btnGuardarLimite.isEnabled = activos
        binding.btnReiniciar.isEnabled = activos
    }

    // ================= SINCRONIZACIÓN DE CAMBIOS SIN CONEXIÓN =================

    private fun hayPendientes() = deltaPendiente != 0 || resetPendiente || maxPendiente != 0

    private fun guardarPendientes() {
        getSharedPreferences("AforoPrefs", Context.MODE_PRIVATE).edit()
            .putInt("delta_pendiente", deltaPendiente)
            .putBoolean("reset_pendiente", resetPendiente)
            .putInt("max_pendiente", maxPendiente)
            .apply()
    }

    // Primero envía el límite pendiente (si hay) y luego el aforo con SET
    private fun sincronizar(est: EstadoAforo) {
        sincronizando = true
        if (maxPendiente != 0) {
            enviarConConfirmacion("MAX:$maxPendiente")
            return
        }
        val objetivo = if (resetPendiente) contador else (est.actual + deltaPendiente)
        enviarConConfirmacion("SET:${objetivo.coerceIn(0, 999)}")
    }

    private fun terminarSincronizacion() {
        val est = conexion.estado.value
        if (maxPendiente != 0) {
            maxPendiente = 0           // El límite ya quedó; falta el aforo
            guardarPendientes()
            sincronizando = false
            if ((deltaPendiente != 0 || resetPendiente) && est != null) {
                sincronizar(est)       // Ahora envía el aforo con SET
                return
            }
        } else {
            deltaPendiente = 0
            resetPendiente = false
            guardarPendientes()
            sincronizando = false
        }
        // Muestra lo último que informó la placa
        if (est != null) {
            contador = est.actual
            limite = est.maximo
        }
        actualizar()
        aviso("Cambios sin conexión sincronizados")
    }

    private fun requiereConexion(): Boolean {
        if (!conexion.conectado.value) {
            aviso("Conéctate primero (toca el texto de arriba)")
            return false
        }
        return true
    }

    private fun aviso(texto: String) {
        Toast.makeText(this, texto, Toast.LENGTH_SHORT).show()
    }

    // ================= PANTALLA =================

    private fun mostrarRol() {
        val rolApp = if (esGerente) "Sesión: Gerente" else "Sesión: Guardia"
        binding.tvRol.text =
            if (sesionPlaca != "NINGUNO") "$rolApp · Tarjeta en placa: $sesionPlaca" else rolApp
    }

    private fun actualizar() {
        getSharedPreferences("AforoPrefs", Context.MODE_PRIVATE).edit()
            .putInt("contador_aforo", contador)
            .putInt("limite_aforo", limite)
            .apply()

        binding.tvContador.text = contador.toString()
        binding.tvLimite.text =
            if (hayPendientes()) "Límite: $limite · cambios sin sincronizar" else "Límite: $limite"

        binding.progressCircular.max = limite
        binding.progressCircular.progress = contador.coerceAtMost(limite)

        val lleno = contador >= limite
        binding.tvAlerta.visibility = if (lleno) View.VISIBLE else View.GONE

        if (lleno) {
            binding.tvContador.setTextColor(Color.parseColor("#C62828"))
            binding.progressCircular.setIndicatorColor(Color.parseColor("#C62828"))
        } else {
            binding.tvContador.setTextColor(Color.parseColor("#1E88E5"))
            binding.progressCircular.setIndicatorColor(Color.parseColor("#1565C0"))
        }

        // Registra la alerta y vibra solo al pasar de "no lleno" a "lleno"
        if (lleno && !estabaLleno) {
            dbHelper.registrarAlerta("Aforo superado: $contador / $limite")
            vibrarCelular()
        }
        estabaLleno = lleno
    }

    @Suppress("DEPRECATION")
    private fun vibrarCelular() {
        try {
            val vibrator = getSystemService(Context.VIBRATOR_SERVICE) as Vibrator
            if (vibrator.hasVibrator()) {
                vibrator.vibrate(VibrationEffect.createOneShot(500, VibrationEffect.DEFAULT_AMPLITUDE))
            }
        } catch (e: Exception) {
            e.printStackTrace()
        }
    }
}
