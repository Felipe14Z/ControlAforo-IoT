package com.LuisZapata.controlaforo

import android.os.Bundle
import android.widget.ArrayAdapter
import androidx.appcompat.app.AppCompatActivity
import com.LuisZapata.controlaforo.databinding.ActivityHistorialBinding

class HistorialActivity : AppCompatActivity() {

    private lateinit var binding: ActivityHistorialBinding
    private lateinit var dbHelper: DatabaseHelper

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        binding = ActivityHistorialBinding.inflate(layoutInflater)
        setContentView(binding.root)

        dbHelper = DatabaseHelper(this)

        val historial = dbHelper.obtenerHistorial()

        if (historial.isEmpty()) {
            val listaVacia = listOf("No hay registros de aforo completo aún.")
            binding.listViewHistorial.adapter = ArrayAdapter(this, android.R.layout.simple_list_item_1, listaVacia)
        } else {
            binding.listViewHistorial.adapter = ArrayAdapter(this, android.R.layout.simple_list_item_1, historial)
        }

        binding.btnVolver.setOnClickListener {
            finish()
        }
    }
}