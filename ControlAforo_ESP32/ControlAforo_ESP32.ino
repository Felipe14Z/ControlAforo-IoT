/*
 * ============================================================================
 *  ControlAforo - Firmware completo para ESP32-WROOM-32 (DevKit)
 *  Versión 3.0  (reemplaza al Arduino Uno y al HC-05)
 * ============================================================================
 *
 *  Una sola placa hace todo:
 *   - HC-SR04 cuenta el paso de personas (umbral 50 cm).
 *   - RFID RC522: tarjetas de PERSONAL (GERENTE/GUARDIA) y de VISITANTES.
 *   - LCD 16x2 I2C: aforo, estado y mensajes.
 *   - Pulsador: corto = silenciar; 3 s = reiniciar (con sesión GERENTE).
 *   - LEDs verde/amarillo y buzzer.
 *   - WiFi (red propia "ControlAforo-AP" o la red del local), puerto 5000.
 *   - Bluetooth clásico con el nombre "ControlAforo".
 *   - Monitor Serial (USB) a 115200 baudios.
 *  El protocolo de texto es el mismo de siempre (SUMAR, EST, EVT...), así que
 *  la app ControlAforo no cambia. Por WiFi y Bluetooth, la app debe enviar
 *  "AUTH:<clave>" en los primeros 5 s; si no, se desconecta.
 *
 * ----------------------------------------------------------------------------
 *  MAPA DE PINES (ESP32 DevKit)
 * ----------------------------------------------------------------------------
 *   Componente          Pin componente   Pin ESP32      Notas
 *   ------------------  --------------   ------------   ---------------------
 *   HC-SR04             VCC / GND        VIN (5V) / GND
 *                       Trig             GPIO26
 *                       Echo             GPIO27         ¡Con divisor 1k/2k! (5V -> 3,3V)
 *   LED verde           ánodo            GPIO25         Resistencia 220 ohm a GND
 *   LED amarillo        ánodo            GPIO33         Resistencia 220 ohm a GND
 *   Buzzer              + / -            GPIO32 / GND
 *   Pulsador            una pata         GPIO4          Otra pata a GND (pull-up interna)
 *   LCD 16x2 I2C        VCC / GND        VIN (5V) / GND
 *                       SDA / SCL        GPIO21 / GPIO22
 *   RFID RC522          3.3V / GND       3V3 / GND      ¡Nunca a 5V!
 *                       SDA (SS)         GPIO5
 *                       SCK              GPIO18
 *                       MOSI             GPIO23
 *                       MISO             GPIO19
 *                       RST              GPIO13
 *                       IRQ              (libre)
 *   Alimentación del ESP32: su cable micro-USB (PC o cargador de 5V / 1A).
 *   El pin VIN entrega ~5V cuando la placa está alimentada por USB.
 *
 *   ¡NUNCA conectes 5V a un pin GPIO ni al pin 3V3!
 *
 * ----------------------------------------------------------------------------
 *  CÓMO CARGARLO (Arduino IDE)
 * ----------------------------------------------------------------------------
 *   1. Boards Manager: "esp32" de Espressif Systems.
 *   2. Tools > Board > "ESP32 Dev Module".
 *   3. Tools > Partition Scheme > "Huge APP (3MB No OTA/1MB SPIFFS)".
 *   4. Librerías: "MFRC522" (GithubCommunity) y "LiquidCrystal I2C"
 *      (Frank de Brabander). Si avisa que la LCD es "para AVR", se puede ignorar.
 *   5. Upload (si se queda en "Connecting...", mantén BOOT apretado).
 *   6. Serial Monitor a 115200: muestra la red, la IP y los mensajes.
 * ============================================================================
 */

#include <WiFi.h>
#include <EEPROM.h>
#include <SPI.h>
#include <Wire.h>
#include <MFRC522.h>
#include <LiquidCrystal_I2C.h>
#include "BluetoothSerial.h"

// ============================================================================
//  CONFIGURACIÓN DE RED Y SEGURIDAD
// ============================================================================
const char* WIFI_SSID = "redautista";      // Red WiFi (2,4 GHz). Vacío "" = red propia
const char* WIFI_PASS = "andy20052";
const char* AP_SSID   = "ControlAforo-AP"; // Red propia del ESP32
const char* AP_PASS   = "aforo2026";       // Mínimo 8 caracteres
const char* BT_NOMBRE = "ControlAforo";
const char* CLAVE_APP = "CA-2026";         // Igual que CLAVE_APP en la app
const uint16_t PUERTO_TCP = 5000;
const uint8_t  MAX_CLIENTES = 4;
const unsigned long TIEMPO_AUTH_MS = 5000;
const char* VERSION_FW = "3.0";

// ============================================================================
//  PINES
// ============================================================================
const int PIN_TRIG         = 26;
const int PIN_ECHO         = 27;   // Con divisor de tensión
const int PIN_LED_VERDE    = 25;
const int PIN_LED_AMARILLO = 33;
const int PIN_BUZZER       = 32;
const int PIN_BOTON        = 4;
const int PIN_I2C_SDA      = 21;
const int PIN_I2C_SCL      = 22;
const int PIN_RFID_SS      = 5;
const int PIN_RFID_RST     = 13;
const int PIN_SPI_SCK      = 18;
const int PIN_SPI_MISO     = 19;
const int PIN_SPI_MOSI     = 23;

// true si el buzzer es ACTIVO (suena con solo darle voltaje); false si es PASIVO
const bool BUZZER_ACTIVO = false;

// ============================================================================
//  PARÁMETROS
// ============================================================================
const uint16_t UMBRAL_CM = 50, HISTERESIS_CM = 10, DISTANCIA_MIN_CM = 2;
const unsigned long PERIODO_MEDICION_MS = 60;
const unsigned long ECHO_TIMEOUT_US = 12000UL;
const uint8_t LECTURAS_PARA_PRESENCIA = 3, LECTURAS_PARA_LIBRE = 4;
const unsigned long BLOQUEO_TRAS_PASO_MS = 700, PRESENCIA_MAX_MS = 15000;

const uint16_t AFORO_MAX_DEFECTO = 20, AFORO_LIMITE_ABS = 999;
const uint8_t  PORCENTAJE_ALERTA = 80;
const unsigned long PERIODO_LATIDO_MS = 10000;
const unsigned long PERIODO_RECORDATORIO_MS = 5000;
const unsigned long DURACION_ALERTA_REMOTA_MS = 10000;

const unsigned long PERIODO_RFID_MS = 100, ANTIRREPETICION_MS = 2000;
const unsigned long DURACION_SESION_MS = 30000, VENTANA_REGISTRO_MS = 10000;
const unsigned long VENTANA_PASO_TARJETA_MS = 8000;
const uint8_t MAX_VISITANTES_DENTRO = 50, MAX_TARJETAS_PERSONAL = 8, LARGO_MAX_UID = 10;

const unsigned long ANTIRREBOTE_BOTON_MS = 30, PULSACION_LARGA_MS = 3000;
const unsigned long PERIODO_LCD_MS = 200;

// EEPROM emulada en la flash del ESP32
const int EEPROM_TAM = 128;
const int EEPROM_DIR_MAGICO = 0, EEPROM_DIR_MAXIMO = 1, EEPROM_DIR_TARJETAS = 3;
const uint8_t EEPROM_MAGICO = 0xA7;

enum Rol : uint8_t { ROL_NINGUNO = 0, ROL_GUARDIA = 1, ROL_GERENTE = 2 };
struct TarjetaPersonal { uint8_t rol; uint8_t largo; uint8_t uid[LARGO_MAX_UID]; };

enum EstadoAforo : uint8_t { NORMAL = 0, ALERTA = 1, LLENO = 2, EXCEDIDO = 3 };
enum EstadoSensor : uint8_t { SENSOR_LIBRE, SENSOR_PRESENCIA, SENSOR_BLOQUEO };

// ============================================================================
//  OBJETOS
// ============================================================================
WiFiServer servidor(PUERTO_TCP);
BluetoothSerial SerialBT;
MFRC522 rfid(PIN_RFID_SS, PIN_RFID_RST);
LiquidCrystal_I2C* lcd = nullptr;
bool rfidDisponible = false;

struct Cliente {
  WiFiClient sock;
  String buf;
  bool activo = false;
  bool autenticado = false;
  unsigned long tInicio = 0;
};
Cliente clientes[MAX_CLIENTES];

String bufUsb, bufBt;
bool btConectado = false, btAutenticado = false;
unsigned long btInicio = 0;

// ============================================================================
//  ESTADO
// ============================================================================
uint16_t aforoActual = 0, aforoMaximo = AFORO_MAX_DEFECTO;
EstadoAforo estadoActual = NORMAL;
bool modoEntrada = true, sensorHabilitado = true, modoDebug = false, silenciado = false;

EstadoSensor estadoSensor = SENSOR_LIBRE;
uint8_t contLecturasCerca = 0, contLecturasLejos = 0;
bool obstruccion = false;
unsigned long tUltimaMedicion = 0, tCambioSensor = 0;

unsigned long tUltimoLatido = 0, tUltimoRecordatorio = 0;
bool alertaRemotaActiva = false;
unsigned long tInicioAlertaRemota = 0;

uint8_t bzPitidosRestantes = 0;
uint16_t bzFrecuencia = 0, bzDuracionOn = 0, bzDuracionOff = 0;
bool bzSonando = false;
unsigned long bzTCambio = 0;

unsigned long tUltimoSondeoRfid = 0, tUltimaLectura = 0;
uint32_t ultimoHashLeido = 0;
uint32_t visitantesDentro[MAX_VISITANTES_DENTRO];
uint8_t numVisitantes = 0;
bool pasoPorTarjeta = false;
unsigned long tPasoPorTarjeta = 0;

Rol rolSesion = ROL_NINGUNO, rolRegistro = ROL_NINGUNO;
unsigned long tInicioSesion = 0, tInicioRegistro = 0;

bool botonLecturaAnterior = false, botonPresionado = false, accionLargaHecha = false;
unsigned long tCambioBoton = 0, tPresionBoton = 0;

String lcdCache[2], lcdMensaje[2];
bool mensajeActivo = false;
unsigned long tInicioMensaje = 0, duracionMensaje = 0, tUltimoRefrescoLcd = 0;

// ============================================================================
//  SALIDA: cada línea va al USB y a todos los clientes autenticados
// ============================================================================
void emitir(const String& linea) {
  Serial.println(linea);
  for (uint8_t i = 0; i < MAX_CLIENTES; i++) {
    Cliente& c = clientes[i];
    if (c.activo && c.autenticado && c.sock.connected()) {
      c.sock.print(linea);
      c.sock.print('\n');
    }
  }
  if (btConectado && btAutenticado) {
    SerialBT.print(linea);
    SerialBT.print('\n');
  }
}

const char* nombreEstado(EstadoAforo e) {
  switch (e) {
    case NORMAL: return "NORMAL";
    case ALERTA: return "ALERTA";
    case LLENO: return "LLENO";
    case EXCEDIDO: return "EXCEDIDO";
  }
  return "DESCONOCIDO";
}

const char* nombreRol(uint8_t rol) {
  if (rol == ROL_GERENTE) return "GERENTE";
  if (rol == ROL_GUARDIA) return "GUARDIA";
  return "NINGUNO";
}

String lineaEstado() {
  return String("EST,") + aforoActual + "," + aforoMaximo + "," + nombreEstado(estadoActual) + "," +
         (modoEntrada ? "ENTRADA" : "SALIDA") + "," + (sensorHabilitado ? "ON" : "OFF") + "," +
         nombreRol(rolSesion);
}

void emitirEstado() {
  emitir(lineaEstado());
  tUltimoLatido = millis();
}

void emitirOk(const char* cmd)        { emitir(String("OK,") + cmd); }
void emitirError(const char* motivo)  { emitir(String("ERR,") + motivo); }
// Sin argumentos por defecto (el IDE de Arduino genera prototipos automáticos)
void emitirEvento(const char* evt, const String& texto, int valor) {
  String s = String("EVT,") + evt;
  if (texto.length()) s += "," + texto;
  if (valor >= 0) s += "," + String(valor);
  emitir(s);
}
void emitirEvento(const char* evt, const String& texto) { emitirEvento(evt, texto, -1); }
void emitirEvento(const char* evt) { emitirEvento(evt, String(""), -1); }

void mostrarAyuda() {
  emitir("# Comandos: PING ESTADO SUMAR RESTAR RESET MAX:n SET:n ALERTA SILENCIO");
  emitir("# MODO:ENTRADA|SALIDA SENSOR:ON|OFF DEBUG:ON|OFF");
  emitir("# REG:GERENTE|GUARDIA|CANCELAR TARJETAS BORRAR:TARJETAS");
}

// ============================================================================
//  LCD
// ============================================================================
String ajustar16(const String& s) {
  String r = s.substring(0, 16);
  while (r.length() < 16) r += ' ';
  return r;
}

void mostrarMensaje(const String& l1, const String& l2, unsigned long ms) {
  lcdMensaje[0] = ajustar16(l1);
  lcdMensaje[1] = ajustar16(l2);
  mensajeActivo = true;
  tInicioMensaje = millis();
  duracionMensaje = ms;
}

void escribirFilaLcd(uint8_t fila, const String& texto) {
  if (lcdCache[fila] == texto) return;
  lcdCache[fila] = texto;
  lcd->setCursor(0, fila);
  lcd->print(texto);
}

void actualizarLcd(unsigned long ahora) {
  if (!lcd || ahora - tUltimoRefrescoLcd < PERIODO_LCD_MS) return;
  tUltimoRefrescoLcd = ahora;
  if (mensajeActivo && ahora - tInicioMensaje >= duracionMensaje) mensajeActivo = false;

  if (mensajeActivo) {
    escribirFilaLcd(0, lcdMensaje[0]);
    escribirFilaLcd(1, lcdMensaje[1]);
    return;
  }
  escribirFilaLcd(0, ajustar16(String("Aforo ") + aforoActual + "/" + aforoMaximo));
  String fila1;
  if (rolRegistro != ROL_NINGUNO) {
    fila1 = String("Reg: ") + nombreRol(rolRegistro);
  } else {
    char tmp[17];
    snprintf(tmp, sizeof(tmp), "%-8s%8s", nombreEstado(estadoActual),
             rolSesion != ROL_NINGUNO ? nombreRol(rolSesion) : "");
    fila1 = tmp;
  }
  escribirFilaLcd(1, ajustar16(fila1));
}

void iniciarLcd() {
  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL);
  const uint8_t direcciones[] = { 0x27, 0x3F };
  for (uint8_t d : direcciones) {
    Wire.beginTransmission(d);
    if (Wire.endTransmission() == 0) {
      lcd = new LiquidCrystal_I2C(d, 16, 2);
      lcd->init();
      lcd->backlight();
      lcd->clear();
      return;
    }
  }
  emitirError("LCD_NO_DETECTADA");
}

// ============================================================================
//  BUZZER Y LEDS
// ============================================================================
void buzzerEncender(uint16_t f) { if (BUZZER_ACTIVO) digitalWrite(PIN_BUZZER, HIGH); else tone(PIN_BUZZER, f); }
void buzzerApagar()             { if (BUZZER_ACTIVO) digitalWrite(PIN_BUZZER, LOW);  else noTone(PIN_BUZZER); }

void iniciarPitidos(uint8_t n, uint16_t f, uint16_t on, uint16_t off) {
  buzzerApagar();
  bzPitidosRestantes = n; bzFrecuencia = f; bzDuracionOn = on; bzDuracionOff = off;
  bzSonando = false;
  bzTCambio = millis() - off;
}
void detenerBuzzer() { bzPitidosRestantes = 0; bzSonando = false; buzzerApagar(); }
bool buzzerOcupado() { return bzSonando || bzPitidosRestantes > 0; }

void actualizarBuzzer(unsigned long ahora) {
  if (bzSonando) {
    if (ahora - bzTCambio >= bzDuracionOn) {
      buzzerApagar(); bzSonando = false; bzTCambio = ahora;
      if (bzPitidosRestantes > 0) bzPitidosRestantes--;
    }
  } else if (bzPitidosRestantes > 0 && ahora - bzTCambio >= bzDuracionOff) {
    buzzerEncender(bzFrecuencia); bzSonando = true; bzTCambio = ahora;
  }
}

void pitidoLleno()        { iniciarPitidos(3, 1500, 150, 120); }
void pitidoExcedido()     { iniciarPitidos(1, 2500, 600, 0); }
void pitidoRecordatorio() { iniciarPitidos(2, 2500, 120, 100); }
void pitidoAlertaRemota() { iniciarPitidos(6, 2000, 150, 100); }
void pitidoOk()           { iniciarPitidos(1, 2200, 80, 0); }
void pitidoDoble()        { iniciarPitidos(2, 1800, 60, 60); }
void pitidoRechazo()      { iniciarPitidos(1, 400, 700, 0); }

void actualizarLeds(unsigned long ahora) {
  bool verde = false, amarillo = false;
  if (alertaRemotaActiva) {
    amarillo = ((ahora / 150) % 2) == 0;
    verde = !amarillo;
  } else {
    switch (estadoActual) {
      case NORMAL:   verde = true; break;
      case ALERTA:   amarillo = true; break;
      case LLENO:    amarillo = ((ahora / 500) % 2) == 0; break;
      case EXCEDIDO: amarillo = ((ahora / 150) % 2) == 0; break;
    }
  }
  digitalWrite(PIN_LED_VERDE, verde ? HIGH : LOW);
  digitalWrite(PIN_LED_AMARILLO, amarillo ? HIGH : LOW);
}

// ============================================================================
//  AFORO
// ============================================================================
uint16_t umbralAlerta() { return (uint16_t)(((uint32_t)aforoMaximo * PORCENTAJE_ALERTA + 99) / 100); }

EstadoAforo calcularEstado() {
  if (aforoActual > aforoMaximo) return EXCEDIDO;
  if (aforoActual == aforoMaximo) return LLENO;
  if (aforoActual >= umbralAlerta()) return ALERTA;
  return NORMAL;
}

void notificarCambioAforo(bool porIngreso) {
  EstadoAforo nuevo = calcularEstado();
  if (nuevo != estadoActual) silenciado = false;
  if (nuevo >= LLENO && estadoActual < LLENO) {
    if (nuevo == LLENO) pitidoLleno(); else pitidoExcedido();
  } else if (nuevo == EXCEDIDO && porIngreso) {
    pitidoExcedido();
  }
  estadoActual = nuevo;
  tUltimoRecordatorio = millis();
  emitirEstado();
}

void sumarPersona() { if (aforoActual < AFORO_LIMITE_ABS) aforoActual++; notificarCambioAforo(true); }
void restarPersona() { if (aforoActual > 0) { aforoActual--; notificarCambioAforo(false); } }
void reiniciarAforo() { aforoActual = 0; numVisitantes = 0; pasoPorTarjeta = false; notificarCambioAforo(false); }
void silenciar() { silenciado = true; alertaRemotaActiva = false; detenerBuzzer(); }

// ============================================================================
//  EEPROM
// ============================================================================
int direccionTarjeta(uint8_t i) { return EEPROM_DIR_TARJETAS + i * (int)sizeof(TarjetaPersonal); }

void inicializarEeprom() {
  EEPROM.begin(EEPROM_TAM);
  if (EEPROM.read(EEPROM_DIR_MAGICO) == EEPROM_MAGICO) return;
  uint16_t maximo = AFORO_MAX_DEFECTO;
  EEPROM.put(EEPROM_DIR_MAXIMO, maximo);
  TarjetaPersonal vacia;
  memset(&vacia, 0, sizeof(vacia));
  for (uint8_t i = 0; i < MAX_TARJETAS_PERSONAL; i++) EEPROM.put(direccionTarjeta(i), vacia);
  EEPROM.write(EEPROM_DIR_MAGICO, EEPROM_MAGICO);
  EEPROM.commit();
}

void cargarMaximo() {
  uint16_t g;
  EEPROM.get(EEPROM_DIR_MAXIMO, g);
  aforoMaximo = (g >= 1 && g <= AFORO_LIMITE_ABS) ? g : AFORO_MAX_DEFECTO;
}

void guardarMaximo() { EEPROM.put(EEPROM_DIR_MAXIMO, aforoMaximo); EEPROM.commit(); }

bool tarjetaValida(const TarjetaPersonal& t) {
  return (t.rol == ROL_GUARDIA || t.rol == ROL_GERENTE) && t.largo >= 4 && t.largo <= LARGO_MAX_UID;
}

int buscarTarjetaPersonal(const uint8_t* uid, uint8_t largo, TarjetaPersonal& t) {
  for (uint8_t i = 0; i < MAX_TARJETAS_PERSONAL; i++) {
    EEPROM.get(direccionTarjeta(i), t);
    if (tarjetaValida(t) && t.largo == largo && memcmp(t.uid, uid, largo) == 0) return i;
  }
  return -1;
}

bool registrarTarjetaPersonal(const uint8_t* uid, uint8_t largo, Rol rol) {
  TarjetaPersonal t;
  int indice = buscarTarjetaPersonal(uid, largo, t);
  if (indice < 0) {
    for (uint8_t i = 0; i < MAX_TARJETAS_PERSONAL; i++) {
      EEPROM.get(direccionTarjeta(i), t);
      if (!tarjetaValida(t)) { indice = i; break; }
    }
  }
  if (indice < 0) return false;
  memset(&t, 0, sizeof(t));
  t.rol = rol; t.largo = largo;
  memcpy(t.uid, uid, largo);
  EEPROM.put(direccionTarjeta(indice), t);
  EEPROM.commit();
  return true;
}

void borrarTarjetasPersonal() {
  TarjetaPersonal vacia;
  memset(&vacia, 0, sizeof(vacia));
  for (uint8_t i = 0; i < MAX_TARJETAS_PERSONAL; i++) EEPROM.put(direccionTarjeta(i), vacia);
  EEPROM.commit();
}

String uidAHex(const uint8_t* uid, uint8_t largo) {
  const char* hex = "0123456789ABCDEF";
  String s;
  for (uint8_t i = 0; i < largo; i++) { s += hex[uid[i] >> 4]; s += hex[uid[i] & 0x0F]; }
  return s;
}

void listarTarjetas() {
  TarjetaPersonal t;
  for (uint8_t i = 0; i < MAX_TARJETAS_PERSONAL; i++) {
    EEPROM.get(direccionTarjeta(i), t);
    if (tarjetaValida(t)) emitir(String("TAR,") + nombreRol(t.rol) + "," + uidAHex(t.uid, t.largo));
  }
  emitir("TAR,FIN");
}

// ============================================================================
//  RFID
// ============================================================================
uint32_t hashUid(const uint8_t* uid, uint8_t largo) {
  uint32_t h = 2166136261UL;
  for (uint8_t i = 0; i < largo; i++) { h ^= uid[i]; h *= 16777619UL; }
  return h;
}

int buscarVisitante(uint32_t h) {
  for (uint8_t i = 0; i < numVisitantes; i++) if (visitantesDentro[i] == h) return i;
  return -1;
}
void quitarVisitante(uint8_t i) { visitantesDentro[i] = visitantesDentro[--numVisitantes]; }
void marcarPasoPorTarjeta(unsigned long ahora) { pasoPorTarjeta = true; tPasoPorTarjeta = ahora; }

void procesarVisitante(uint32_t h, const String& uidHex, unsigned long ahora) {
  int i = buscarVisitante(h);
  if (i >= 0) {
    quitarVisitante((uint8_t)i);
    if (aforoActual > 0) aforoActual--;
    marcarPasoPorTarjeta(ahora);
    emitirEvento("VISITA_SALE", uidHex, aforoActual);
    mostrarMensaje("Hasta luego!", "", 2000);
    pitidoDoble();
    notificarCambioAforo(false);
  } else if (aforoActual >= aforoMaximo) {
    emitirEvento("VISITA_RECHAZADA", uidHex);
    mostrarMensaje("AFORO COMPLETO", "Espere su turno", 2500);
    pitidoRechazo();
  } else {
    if (numVisitantes < MAX_VISITANTES_DENTRO) visitantesDentro[numVisitantes++] = h;
    if (aforoActual < AFORO_LIMITE_ABS) aforoActual++;
    marcarPasoPorTarjeta(ahora);
    emitirEvento("VISITA_ENTRA", uidHex, aforoActual);
    mostrarMensaje("Bienvenido/a", "", 2000);
    pitidoOk();
    notificarCambioAforo(true);
  }
}

void procesarPersonal(Rol rol, const String& uidHex, unsigned long ahora) {
  rolSesion = rol;
  tInicioSesion = ahora;
  emitirEvento("PERSONAL", String(nombreRol(rol)) + "," + uidHex);
  mostrarMensaje("Hola", nombreRol(rol), 2000);
  pitidoDoble();
  emitirEstado();
}

void procesarRegistro(const uint8_t* uid, uint8_t largo, const String& uidHex) {
  Rol rol = rolRegistro;
  rolRegistro = ROL_NINGUNO;
  if (!registrarTarjetaPersonal(uid, largo, rol)) {
    emitirError("SIN_ESPACIO_TARJETAS");
    mostrarMensaje("Sin espacio", "BORRAR:TARJETAS", 2500);
    pitidoRechazo();
    return;
  }
  int i = buscarVisitante(hashUid(uid, largo));
  if (i >= 0) quitarVisitante((uint8_t)i);
  emitirEvento("TARJETA_REGISTRADA", String(nombreRol(rol)) + "," + uidHex);
  mostrarMensaje("Registrada como", nombreRol(rol), 2500);
  pitidoDoble();
}

void actualizarRfid(unsigned long ahora) {
  if (!rfidDisponible || ahora - tUltimoSondeoRfid < PERIODO_RFID_MS) return;
  tUltimoSondeoRfid = ahora;
  if (!rfid.PICC_IsNewCardPresent() || !rfid.PICC_ReadCardSerial()) return;

  uint8_t uid[LARGO_MAX_UID];
  uint8_t largo = rfid.uid.size > LARGO_MAX_UID ? LARGO_MAX_UID : rfid.uid.size;
  memcpy(uid, rfid.uid.uidByte, largo);
  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();

  uint32_t h = hashUid(uid, largo);
  if (h == ultimoHashLeido && ahora - tUltimaLectura < ANTIRREPETICION_MS) { tUltimaLectura = ahora; return; }
  ultimoHashLeido = h;
  tUltimaLectura = ahora;

  String uidHex = uidAHex(uid, largo);
  if (modoDebug) Serial.println("# tarjeta " + uidHex);

  if (rolRegistro != ROL_NINGUNO) { procesarRegistro(uid, largo, uidHex); return; }
  TarjetaPersonal t;
  if (buscarTarjetaPersonal(uid, largo, t) >= 0) procesarPersonal((Rol)t.rol, uidHex, ahora);
  else procesarVisitante(h, uidHex, ahora);
}

void iniciarRfid() {
  SPI.begin(PIN_SPI_SCK, PIN_SPI_MISO, PIN_SPI_MOSI, PIN_RFID_SS);
  rfid.PCD_Init();
  uint8_t v = rfid.PCD_ReadRegister(MFRC522::VersionReg);
  rfidDisponible = (v != 0x00 && v != 0xFF);
  if (!rfidDisponible) emitirError("RFID_NO_DETECTADO");
}

// ============================================================================
//  PULSADOR
// ============================================================================
void accionPulsacionCorta() {
  silenciar();
  emitirEvento("BOTON", "SILENCIO");
  mostrarMensaje("Buzzer", "silenciado", 1500);
}

void accionPulsacionLarga() {
  if (rolSesion == ROL_GERENTE) {
    emitirEvento("BOTON", "RESET");
    mostrarMensaje("Aforo reiniciado", "", 2000);
    reiniciarAforo();
    pitidoDoble();
  } else {
    emitirEvento("BOTON", "RESET_DENEGADO");
    mostrarMensaje("Pase tarjeta", "de GERENTE", 2500);
    pitidoRechazo();
  }
}

void actualizarBoton(unsigned long ahora) {
  bool lectura = digitalRead(PIN_BOTON) == LOW;
  if (lectura != botonLecturaAnterior) { botonLecturaAnterior = lectura; tCambioBoton = ahora; }
  if (ahora - tCambioBoton < ANTIRREBOTE_BOTON_MS) return;

  if (lectura && !botonPresionado) {
    botonPresionado = true; accionLargaHecha = false; tPresionBoton = ahora;
  } else if (lectura && botonPresionado && !accionLargaHecha && ahora - tPresionBoton >= PULSACION_LARGA_MS) {
    accionLargaHecha = true; accionPulsacionLarga();
  } else if (!lectura && botonPresionado) {
    botonPresionado = false;
    if (!accionLargaHecha) accionPulsacionCorta();
  }
}

// ============================================================================
//  SENSOR ULTRASÓNICO
// ============================================================================
uint16_t medirDistanciaCm() {
  digitalWrite(PIN_TRIG, LOW);  delayMicroseconds(2);
  digitalWrite(PIN_TRIG, HIGH); delayMicroseconds(10);
  digitalWrite(PIN_TRIG, LOW);
  unsigned long d = pulseIn(PIN_ECHO, HIGH, ECHO_TIMEOUT_US);
  return d == 0 ? 0 : (uint16_t)(d / 58UL);
}

void reiniciarSensor() { estadoSensor = SENSOR_LIBRE; contLecturasCerca = contLecturasLejos = 0; obstruccion = false; }

void registrarPaso(unsigned long ahora) {
  if (pasoPorTarjeta && ahora - tPasoPorTarjeta < VENTANA_PASO_TARJETA_MS) {
    pasoPorTarjeta = false;
    emitirEvento("PASO_CON_TARJETA");
    return;
  }
  pasoPorTarjeta = false;
  if (modoEntrada) {
    if (aforoActual < AFORO_LIMITE_ABS) aforoActual++;
    emitirEvento("ENTRADA", "", aforoActual);
    notificarCambioAforo(true);
  } else if (aforoActual > 0) {
    aforoActual--;
    emitirEvento("SALIDA", "", aforoActual);
    notificarCambioAforo(false);
  } else {
    emitirEvento("SALIDA_SIN_AFORO", "", 0);
  }
}

void actualizarSensor(unsigned long ahora) {
  if (!sensorHabilitado || ahora - tUltimaMedicion < PERIODO_MEDICION_MS) return;
  tUltimaMedicion = ahora;
  uint16_t d = medirDistanciaCm();
  if (modoDebug) Serial.printf("# d=%u cm\n", d);

  bool cerca = d >= DISTANCIA_MIN_CM && d <= UMBRAL_CM;
  bool lejos = d == 0 || d > UMBRAL_CM + HISTERESIS_CM;
  if (cerca)      { if (contLecturasCerca < 255) contLecturasCerca++; contLecturasLejos = 0; }
  else if (lejos) { if (contLecturasLejos < 255) contLecturasLejos++; contLecturasCerca = 0; }
  else            { contLecturasCerca = contLecturasLejos = 0; }

  switch (estadoSensor) {
    case SENSOR_LIBRE:
      if (contLecturasCerca >= LECTURAS_PARA_PRESENCIA) {
        estadoSensor = SENSOR_PRESENCIA; tCambioSensor = ahora; obstruccion = false;
      }
      break;
    case SENSOR_PRESENCIA:
      if (!obstruccion && ahora - tCambioSensor >= PRESENCIA_MAX_MS) {
        obstruccion = true; emitirEvento("OBSTRUCCION");
      }
      if (contLecturasLejos >= LECTURAS_PARA_LIBRE) {
        if (obstruccion) emitirEvento("OBSTRUCCION_FIN"); else registrarPaso(ahora);
        estadoSensor = SENSOR_BLOQUEO; tCambioSensor = ahora;
      }
      break;
    case SENSOR_BLOQUEO:
      if (ahora - tCambioSensor >= BLOQUEO_TRAS_PASO_MS) reiniciarSensor();
      break;
  }
}

// ============================================================================
//  COMANDOS
// ============================================================================
bool parsearEntero(const String& s, uint16_t maximo, uint16_t& r) {
  if (s.length() == 0 || s.length() > 4) return false;
  for (size_t i = 0; i < s.length(); i++) if (!isDigit(s[i])) return false;
  long v = s.toInt();
  if (v > maximo) return false;
  r = (uint16_t)v;
  return true;
}

bool leerOnOff(const String& arg, bool& valor) {
  if (arg.length() == 0) { emitirError("FALTA_VALOR"); return false; }
  if (arg == "ON")  { valor = true;  return true; }
  if (arg == "OFF") { valor = false; return true; }
  emitirError("VALOR_INVALIDO");
  return false;
}

void procesarComando(String linea) {
  linea.trim();
  if (linea.length() == 0 || linea[0] == '#') return;
  linea.toUpperCase();

  String cmd = linea, arg = "";
  int sep = linea.indexOf(':');
  if (sep < 0) sep = linea.indexOf('=');
  if (sep >= 0) { cmd = linea.substring(0, sep); arg = linea.substring(sep + 1); cmd.trim(); arg.trim(); }

  if (cmd == "PING") emitir("PONG");
  else if (cmd == "ESTADO" || cmd == "STATUS" || cmd == "?") emitirEstado();
  else if (cmd == "SUMAR" || cmd == "+") { emitirOk("SUMAR"); sumarPersona(); }
  else if (cmd == "RESTAR" || cmd == "-") {
    if (aforoActual == 0) emitirError("AFORO_EN_CERO"); else { emitirOk("RESTAR"); restarPersona(); }
  }
  else if (cmd == "RESET") { emitirOk("RESET"); reiniciarAforo(); }
  else if (cmd == "ALERTA") {
    alertaRemotaActiva = true; tInicioAlertaRemota = millis();
    pitidoAlertaRemota();
    mostrarMensaje("!! ALERTA !!", "Aviso desde app", DURACION_ALERTA_REMOTA_MS);
    emitirOk("ALERTA");
  }
  else if (cmd == "SILENCIO") { silenciar(); emitirOk("SILENCIO"); }
  else if (cmd == "AYUDA" || cmd == "HELP") mostrarAyuda();
  else if (cmd == "TARJETAS") listarTarjetas();
  else if (cmd == "MAX") {
    uint16_t v;
    if (arg.length() == 0) { emitirError("FALTA_VALOR"); return; }
    if (!parsearEntero(arg, AFORO_LIMITE_ABS, v) || v == 0) { emitirError("VALOR_INVALIDO"); return; }
    aforoMaximo = v; guardarMaximo(); emitirOk("MAX"); notificarCambioAforo(false);
  }
  else if (cmd == "SET") {
    uint16_t v;
    if (arg.length() == 0) { emitirError("FALTA_VALOR"); return; }
    if (!parsearEntero(arg, AFORO_LIMITE_ABS, v)) { emitirError("VALOR_INVALIDO"); return; }
    bool sube = v > aforoActual;
    aforoActual = v; emitirOk("SET"); notificarCambioAforo(sube);
  }
  else if (cmd == "MODO") {
    if (arg == "ENTRADA") modoEntrada = true;
    else if (arg == "SALIDA") modoEntrada = false;
    else { emitirError(arg.length() ? "VALOR_INVALIDO" : "FALTA_VALOR"); return; }
    emitirOk("MODO"); emitirEstado();
  }
  else if (cmd == "SENSOR") {
    bool v; if (!leerOnOff(arg, v)) return;
    sensorHabilitado = v; reiniciarSensor(); emitirOk("SENSOR"); emitirEstado();
  }
  else if (cmd == "DEBUG") {
    bool v; if (!leerOnOff(arg, v)) return;
    modoDebug = v; emitirOk("DEBUG");
  }
  else if (cmd == "REG") {
    if (arg == "CANCELAR") { rolRegistro = ROL_NINGUNO; emitirOk("REG"); return; }
    if (!rfidDisponible) { emitirError("RFID_NO_DETECTADO"); return; }
    if (arg == "GERENTE") rolRegistro = ROL_GERENTE;
    else if (arg == "GUARDIA") rolRegistro = ROL_GUARDIA;
    else { emitirError(arg.length() ? "VALOR_INVALIDO" : "FALTA_VALOR"); return; }
    tInicioRegistro = millis();
    emitirOk("REG");
    mostrarMensaje("Acerque tarjeta", nombreRol(rolRegistro), VENTANA_REGISTRO_MS);
  }
  else if (cmd == "BORRAR") {
    if (arg != "TARJETAS") { emitirError("VALOR_INVALIDO"); return; }
    borrarTarjetasPersonal(); rolSesion = ROL_NINGUNO; emitirOk("BORRAR"); emitirEstado();
  }
  else emitirError("CMD_DESCONOCIDO");
}

// ============================================================================
//  ENTRADA DE DATOS (USB, WiFi y Bluetooth)
// ============================================================================
// Agrega un carácter; devuelve true cuando se completa una línea.
bool acumular(char c, String& buf) {
  if (c == '\n' || c == '\r') return buf.length() > 0;
  if (c < 32 || c > 126) return false;          // Ruido
  if (buf.length() < 64) buf += c;
  return false;
}

// Línea de un cliente remoto. Devuelve false si hay que desconectarlo.
bool lineaRemota(String linea, bool& autenticado, Stream& salida) {
  linea.trim();
  if (!autenticado) {
    if (linea == String("AUTH:") + CLAVE_APP) {
      autenticado = true;
      salida.print("OK,AUTH\n");
      salida.print(lineaEstado() + "\n");
      return true;
    }
    salida.print("ERR,AUTH\n");
    return false;
  }
  if (linea.length() > 31) { salida.print("ERR,LINEA_LARGA\n"); return true; }
  procesarComando(linea);
  return true;
}

void atenderUsb() {
  while (Serial.available()) {
    if (acumular((char)Serial.read(), bufUsb)) { procesarComando(bufUsb); bufUsb = ""; }
  }
}

void atenderWifi(unsigned long ahora) {
  WiFiClient nuevo = servidor.accept();
  if (nuevo) {
    int libre = -1;
    for (uint8_t i = 0; i < MAX_CLIENTES; i++)
      if (!clientes[i].activo || !clientes[i].sock.connected()) { libre = i; break; }
    if (libre < 0) { nuevo.print("ERR,SERVIDOR_LLENO\n"); nuevo.stop(); }
    else {
      Cliente& c = clientes[libre];
      c.sock.stop();
      c.sock = nuevo; c.sock.setNoDelay(true);
      c.buf = ""; c.activo = true; c.autenticado = false; c.tInicio = ahora;
      c.sock.print(String("HELLO,ControlAforo-ESP32,") + VERSION_FW + "\n");
    }
  }
  for (uint8_t i = 0; i < MAX_CLIENTES; i++) {
    Cliente& c = clientes[i];
    if (!c.activo) continue;
    if (!c.sock.connected()) { c.sock.stop(); c.activo = false; continue; }
    if (!c.autenticado && ahora - c.tInicio > TIEMPO_AUTH_MS) {
      c.sock.print("ERR,AUTH_TIEMPO\n"); c.sock.stop(); c.activo = false; continue;
    }
    while (c.sock.available()) {
      if (acumular((char)c.sock.read(), c.buf)) {
        bool seguir = lineaRemota(c.buf, c.autenticado, c.sock);
        c.buf = "";
        if (!seguir) { c.sock.stop(); c.activo = false; break; }
      }
    }
  }
}

void atenderBluetooth(unsigned long ahora) {
  bool hay = SerialBT.hasClient();
  if (hay && !btConectado) {
    btConectado = true; btAutenticado = false; btInicio = ahora; bufBt = "";
    SerialBT.print(String("HELLO,ControlAforo-ESP32,") + VERSION_FW + "\n");
  } else if (!hay && btConectado) {
    btConectado = false; btAutenticado = false;
  }
  if (!btConectado) return;
  if (!btAutenticado && ahora - btInicio > TIEMPO_AUTH_MS) {
    SerialBT.print("ERR,AUTH_TIEMPO\n"); SerialBT.disconnect(); btConectado = false; return;
  }
  while (SerialBT.available()) {
    if (acumular((char)SerialBT.read(), bufBt)) {
      bool seguir = lineaRemota(bufBt, btAutenticado, SerialBT);
      bufBt = "";
      if (!seguir) { SerialBT.disconnect(); btConectado = false; btAutenticado = false; break; }
    }
  }
}

void iniciarWifi() {
  bool conectado = false;
  if (strlen(WIFI_SSID) > 0) {
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.begin(WIFI_SSID, WIFI_PASS);
    unsigned long inicio = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - inicio < 15000) delay(500);
    conectado = WiFi.status() == WL_CONNECTED;
    if (conectado) Serial.println("# WiFi conectado. IP para la app: " + WiFi.localIP().toString());
  }
  if (!conectado) {
    WiFi.mode(WIFI_AP);
    WiFi.softAP(AP_SSID, AP_PASS);
    Serial.println(String("# Red propia: ") + AP_SSID + "  clave: " + AP_PASS);
    Serial.println("# IP para la app: " + WiFi.softAPIP().toString());
  }
  servidor.begin();
  servidor.setNoDelay(true);
}

// ============================================================================
//  TEMPORIZADORES
// ============================================================================
void actualizarTemporizadores(unsigned long ahora) {
  if (alertaRemotaActiva && ahora - tInicioAlertaRemota >= DURACION_ALERTA_REMOTA_MS) alertaRemotaActiva = false;
  if (rolSesion != ROL_NINGUNO && ahora - tInicioSesion >= DURACION_SESION_MS) { rolSesion = ROL_NINGUNO; emitirEstado(); }
  if (rolRegistro != ROL_NINGUNO && ahora - tInicioRegistro >= VENTANA_REGISTRO_MS) {
    rolRegistro = ROL_NINGUNO; emitirError("REG_TIEMPO_AGOTADO"); mostrarMensaje("Registro", "cancelado", 1500);
  }
  if (pasoPorTarjeta && ahora - tPasoPorTarjeta >= VENTANA_PASO_TARJETA_MS) pasoPorTarjeta = false;
  if (estadoActual == EXCEDIDO && !silenciado && !buzzerOcupado() &&
      ahora - tUltimoRecordatorio >= PERIODO_RECORDATORIO_MS) {
    pitidoRecordatorio(); tUltimoRecordatorio = ahora;
  }
  if (ahora - tUltimoLatido >= PERIODO_LATIDO_MS) emitirEstado();   // Latido (keep-alive)
}

// ============================================================================
//  SETUP Y LOOP
// ============================================================================
void setup() {
  pinMode(PIN_TRIG, OUTPUT);
  pinMode(PIN_ECHO, INPUT);
  pinMode(PIN_LED_VERDE, OUTPUT);
  pinMode(PIN_LED_AMARILLO, OUTPUT);
  pinMode(PIN_BUZZER, OUTPUT);
  pinMode(PIN_BOTON, INPUT_PULLUP);
  digitalWrite(PIN_TRIG, LOW);
  buzzerApagar();

  Serial.begin(115200);
  delay(300);
  emitir(String("HELLO,ControlAforo,") + VERSION_FW);

  inicializarEeprom();
  cargarMaximo();
  estadoActual = calcularEstado();

  iniciarLcd();
  iniciarRfid();
  iniciarWifi();
  if (!SerialBT.begin(BT_NOMBRE)) emitirError("BT_NO_INICIA");

  mostrarMensaje("ControlAforo", "WiFi + Bluetooth", 2000);
  emitirEstado();
  pitidoOk();
}

void loop() {
  unsigned long ahora = millis();
  atenderUsb();
  atenderWifi(ahora);
  atenderBluetooth(ahora);
  actualizarBoton(ahora);
  actualizarRfid(ahora);
  actualizarSensor(ahora);
  actualizarTemporizadores(ahora);
  actualizarBuzzer(ahora);
  actualizarLeds(ahora);
  actualizarLcd(ahora);
  delay(1);
}
