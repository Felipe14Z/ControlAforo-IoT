package com.LuisZapata.controlaforo

import android.content.ContentValues
import android.content.Context
import android.database.sqlite.SQLiteDatabase
import android.database.sqlite.SQLiteOpenHelper
import java.security.MessageDigest
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

class DatabaseHelper(context: Context) : SQLiteOpenHelper(context, "AforoDB", null, 2) {

    override fun onCreate(db: SQLiteDatabase) {
        // Tabla de usuarios
        val crearTablaUsuarios = "CREATE TABLE usuarios (usuario TEXT PRIMARY KEY, clave_hash TEXT, rol TEXT)"
        db.execSQL(crearTablaUsuarios)

        // Tabla de historial de alertas
        val crearTablaAlertas = "CREATE TABLE registro_alertas (id INTEGER PRIMARY KEY AUTOINCREMENT, fecha_hora TEXT, mensaje TEXT)"
        db.execSQL(crearTablaAlertas)

        // Usuarios por defecto (comentados para que el primer registro del cliente sea GERENTE)
        // insertarUsuario(db, "gerente", "Gerente#2026", "GERENTE")
        // insertarUsuario(db, "guardia", "Guardia#2026", "GUARDIA")
    }

    override fun onUpgrade(db: SQLiteDatabase, oldVersion: Int, newVersion: Int) {
        db.execSQL("DROP TABLE IF EXISTS usuarios")
        db.execSQL("DROP TABLE IF EXISTS registro_alertas")
        onCreate(db)
    }

    private fun insertarUsuario(db: SQLiteDatabase, usuario: String, clavePlana: String, rol: String) {
        val valores = ContentValues()
        valores.put("usuario", usuario)
        valores.put("clave_hash", hashPassword(clavePlana))
        valores.put("rol", rol)
        db.insert("usuarios", null, valores)
    }

    fun existeGerente(): Boolean {
        val db = this.readableDatabase
        val cursor = db.rawQuery("SELECT COUNT(*) FROM usuarios WHERE rol = 'GERENTE'", null)
        var existe = false
        if (cursor.moveToFirst()) {
            existe = cursor.getInt(0) > 0
        }
        cursor.close()
        return existe
    }

    fun registrarUsuario(usuario: String, clavePlana: String, rol: String): Boolean {
        val db = this.writableDatabase
        val cursor = db.rawQuery("SELECT usuario FROM usuarios WHERE usuario = ?", arrayOf(usuario))
        val yaExiste = cursor.moveToFirst()
        cursor.close()
        if (yaExiste) return false

        insertarUsuario(db, usuario, clavePlana, rol)
        return true
    }

    fun validarUsuario(usuario: String, clavePlana: String): String? {
        val db = this.readableDatabase
        val claveHash = hashPassword(clavePlana)
        val cursor = db.rawQuery("SELECT rol FROM usuarios WHERE usuario = ? AND clave_hash = ?", arrayOf(usuario, claveHash))
        var rol: String? = null
        if (cursor.moveToFirst()) {
            rol = cursor.getString(0)
        }
        cursor.close()
        return rol
    }

    // Función para registrar cuando se supera el límite
    fun registrarAlerta(mensaje: String) {
        val db = this.writableDatabase
        val valores = ContentValues()
        val sdf = SimpleDateFormat("dd/MM/yyyy HH:mm:ss", Locale.getDefault())
        val fechaHora = sdf.format(Date())

        valores.put("fecha_hora", fechaHora)
        valores.put("mensaje", mensaje)
        db.insert("registro_alertas", null, valores)
    }

    // Leer el historial para mostrarlo en la pantalla de historial
    fun obtenerHistorial(): List<String> {
        val lista = mutableListOf<String>()
        val db = this.readableDatabase
        val cursor = db.rawQuery("SELECT fecha_hora, mensaje FROM registro_alertas ORDER BY id DESC", null)

        if (cursor.moveToFirst()) {
            do {
                val fecha = cursor.getString(0)
                val msj = cursor.getString(1)
                lista.add("🕒 $fecha\n$msj")
            } while (cursor.moveToNext())
        }
        cursor.close()
        return lista
    }

    // Encriptación SHA-256 (Norma ISO 27400)
    private fun hashPassword(password: String): String {
        val bytes = MessageDigest.getInstance("SHA-256").digest(password.toByteArray())
        return bytes.joinToString("") { "%02x".format(it) }
    }
}