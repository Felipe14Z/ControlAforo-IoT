package com.LuisZapata.controlaforo

import android.content.Intent
import android.os.Bundle
import android.view.View
import androidx.appcompat.app.AppCompatActivity
import com.LuisZapata.controlaforo.databinding.ActivityLoginBinding

class LoginActivity : AppCompatActivity() {

    private lateinit var binding: ActivityLoginBinding
    private lateinit var dbHelper: DatabaseHelper
    private var intentosFallidos = 0

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        binding = ActivityLoginBinding.inflate(layoutInflater)
        setContentView(binding.root)

        dbHelper = DatabaseHelper(this)

        binding.btnIngresar.setOnClickListener {
            val usuario = binding.etUsuario.text.toString().trim()
            val clave = binding.etClave.text.toString()

            val rol = dbHelper.validarUsuario(usuario, clave)

            if (rol == null) {
                intentosFallidos++
                binding.tvError.text = "Usuario o contraseña incorrectos ($intentosFallidos/3)"
                binding.tvError.visibility = View.VISIBLE
                if (intentosFallidos >= 3) {
                    binding.btnIngresar.isEnabled = false
                }
            } else {
                intentosFallidos = 0
                binding.tvError.visibility = View.GONE
                startActivity(Intent(this, MainActivity::class.java).putExtra("ROL", rol))
                finish()
            }
        }

        binding.btnIrRegistro.setOnClickListener {
            startActivity(Intent(this, RegistroActivity::class.java))
        }
    }
}