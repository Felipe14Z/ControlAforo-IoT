package com.LuisZapata.controlaforo

import android.os.Bundle
import android.widget.Toast
import androidx.appcompat.app.AppCompatActivity
import com.LuisZapata.controlaforo.databinding.ActivityRegistroBinding

class RegistroActivity : AppCompatActivity() {

    private lateinit var binding: ActivityRegistroBinding
    private lateinit var dbHelper: DatabaseHelper
    private var rolSeleccionado = "GERENTE"

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        binding = ActivityRegistroBinding.inflate(layoutInflater)
        setContentView(binding.root)

        dbHelper = DatabaseHelper(this)

        // Si aún no existe un gerente, el primer usuario creado queda forzado como GERENTE
        rolSeleccionado = if (!dbHelper.existeGerente()) "GERENTE" else "GUARDIA"
        binding.tvRolAsignado.text = "Rol a asignar: $rolSeleccionado"

        binding.btnGuardarUsuario.setOnClickListener {
            val user = binding.etNuevoUsuario.text.toString().trim()
            val pass = binding.etNuevaClave.text.toString().trim()

            if (user.isEmpty() || pass.isEmpty()) {
                Toast.makeText(this, "Completa usuario y contraseña", Toast.LENGTH_SHORT).show()
                return@setOnClickListener
            }

            val creado = dbHelper.registrarUsuario(user, pass, rolSeleccionado)
            if (creado) {
                Toast.makeText(this, "Usuario '$user' ($rolSeleccionado) creado", Toast.LENGTH_SHORT).show()
                finish()
            } else {
                Toast.makeText(this, "Ese nombre de usuario ya existe", Toast.LENGTH_SHORT).show()
            }
        }

        binding.btnCancelarRegistro.setOnClickListener {
            finish()
        }
    }
}