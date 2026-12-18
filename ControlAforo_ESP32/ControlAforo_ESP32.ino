/*
 * ============================================================================
 *  ControlAforo - Firmware completo para ESP32-WROOM-32 (DevKit)
 *  Versión 4.0  (reemplaza al Arduino Uno y al HC-05)
 *
 *  Cambios de la v4.0 (retroalimentación de la Unidad 3):
 *   - Comunicación cifrada con AES-128-GCM por WiFi y por Bluetooth.
 *   - Cada trama lleva un CRC-16 que se revisa al recibirla.
 *   - La clave de la app ya no viaja: autenticación por desafío-respuesta
 *     con HMAC-SHA256 y llaves de sesión distintas en cada conexión.
 *   - Número de secuencia: se rechazan tramas repetidas o reenviadas.
 *   - Bluetooth con emparejamiento seguro (SSP) y enlace cifrado.
 * ============================================================================
 *
 *  Una sola placa hace todo:
 *   - HC-SR04 cuenta el paso de personas (umbral 50 cm).
 *   - RFID RC522: tarjetas de PERSONAL (GERENTE/GUARDIA) y de VISITANTES.
 *   - LCD 16x2 I2C: aforo, estado y mensajes.
 *   - Pulsador: corto = silenciar; 3 s = reiniciar (con sesión GERENTE).
 *   - LEDs verde/amarillo y buzzer.
 *   - WiFi (red del local o red propia "ControlAforo-AP"), puerto 5000.
 *   - Bluetooth clásico con el nombre "ControlAforo".
 *   - Monitor Serial (USB) a 115200 baudios.
 *  PROTOCOLO SEGURO (WiFi y Bluetooth):
 *   1. ESP32 -> app:  HELLO,ControlAforo-ESP32,4.0,<desafío de 16 hex>
 *   2. app -> ESP32:  AUTH2,<nonce de la app>,<HMAC-SHA256(clave, desafío)>
 *      (en máximo 5 s; si no, se desconecta).
 *   3. Desde ahí todo va cifrado:  $<secuencia>,<hex(AES-GCM(texto*CRC16))>
 *  El Monitor Serial (USB) sigue en texto plano, porque es una conexión física.
 *
 * ----------------------------------------------------------------------------
 *  MAPA DE PINES (ESP32 DevKit)
 * ----------------------------------------------------------------------------
 *   HC-SR04        VCC->VIN(5V)  GND->GND  Trig->GPIO26  Echo->GPIO27 (divisor 1k/2k)
 *   LED verde      GPIO25 (220 ohm a GND)
 *   LED amarillo   GPIO33 (220 ohm a GND)
 *   Buzzer         + GPIO32 / - GND
 *   Pulsador       GPIO4 y GND (pull-up interna)
 *   LCD I2C        VCC->VIN(5V)  GND  SDA->GPIO21  SCL->GPIO22
 *   RFID RC522     3.3V->3V3 (¡nunca 5V!)  GND  SDA(SS)->GPIO5  SCK->18
 *                  MOSI->23  MISO->19  RST->13
 *
 * ----------------------------------------------------------------------------
 *  CÓMO CARGARLO (Arduino IDE)
 * ----------------------------------------------------------------------------
 *   1. Tools > Board > "ESP32 Dev Module" (o "DOIT ESP32 DEVKIT V1").
 *   2. Tools > Partition Scheme > "Huge APP (3MB No OTA/1MB SPIFFS)".
 *   3. Librerías: "MFRC522" (GithubCommunity) y "LiquidCrystal I2C"
 *      (Frank de Brabander).
 *   4. Upload (si se queda en "Connecting...", mantén BOOT apretado).
 *   5. Serial Monitor a 115200: muestra la IP para la app.
 * ============================================================================
 */

#include <WiFi.h>
#include <EEPROM.h>
#include <SPI.h>
#include <Wire.h>
#include <MFRC522.h>
#include <LiquidCrystal_I2C.h>
#include "BluetoothSerial.h"
#include "mbedtls/gcm.h"
#include "mbedtls/md.h"
#if __has_include("esp_random.h")
#include "esp_random.h"
#endif

// ============================================================================
//  CONFIGURACIÓN DE RED Y SEGURIDAD
// ============================================================================
const char* WIFI_SSID = "";      // Nombre EXACTO de tu red (2,4 GHz). "" = red propia
const char* WIFI_PASS = "";
const char* AP_SSID   = "ControlAforo-AP"; // Red propia del ESP32 (si falla la de arriba)
const char* AP_PASS   = "aforo2026";       // Mínimo 8 caracteres
const char* BT_NOMBRE = "ControlAforo";
const char* CLAVE_APP = "CA-2026";         // Igual que CLAVE_APP en la app
const uint16_t PUERTO_TCP = 5000;
const uint8_t  MAX_CLIENTES = 4;
const unsigned long TIEMPO_AUTH_MS = 5000;
const char* VERSION_FW = "4.0";
const uint16_t LARGO_MAX_TRAMA = 320;      // Largo máximo de una trama cifrada
const uint8_t  MAX_FALLOS_TRAMA = 5;       // Tramas malas seguidas antes de desconectar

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

// Datos de seguridad de cada conexión (WiFi o Bluetooth)
struct Sesion {
  bool autenticado = false;
  char desafio[17] = "";        // 8 bytes aleatorios en hexadecimal
  uint8_t kTx[16], kRx[16];     // Llaves AES de la sesión (una por sentido)
  uint32_t seqTx = 0, seqRx = 0;
  uint8_t fallos = 0;
};

struct Cliente {
  WiFiClient sock;
  String buf;
  bool activo = false;
  Sesion ses;
  unsigned long tInicio = 0;
};
Cliente clientes[MAX_CLIENTES];

String bufUsb, bufBt;
bool btConectado = false;
Sesion btSes;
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
//  SEGURIDAD: CRC-16, HMAC-SHA256 y AES-128-GCM
// ============================================================================
// CRC-16/CCITT-FALSE (polinomio 0x1021, inicio 0xFFFF). "123456789" -> 29B1
uint16_t crc16(const char* d, size_t n) {
  uint16_t crc = 0xFFFF;
  for (size_t i = 0; i < n; i++) {
    crc ^= (uint16_t)((uint8_t)d[i]) << 8;
    for (uint8_t b = 0; b < 8; b++) crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
  }
  return crc;
}

String hex4(uint16_t v) { char t[5]; snprintf(t, sizeof(t), "%04X", v); return String(t); }

String aHex(const uint8_t* b, size_t n) {
  const char* h = "0123456789ABCDEF";
  String s;
  s.reserve(n * 2);
  for (size_t i = 0; i < n; i++) { s += h[b[i] >> 4]; s += h[b[i] & 0x0F]; }
  return s;
}

int valorHex(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

bool deHex(const String& s, uint8_t* out, size_t maxN, size_t& n) {
  if (s.length() % 2 != 0 || s.length() / 2 > maxN) return false;
  n = s.length() / 2;
  for (size_t i = 0; i < n; i++) {
    int a = valorHex(s[2 * i]), b = valorHex(s[2 * i + 1]);
    if (a < 0 || b < 0) return false;
    out[i] = (uint8_t)((a << 4) | b);
  }
  return true;
}

// HMAC-SHA256 con la clave compartida CLAVE_APP
void hmacClave(const String& msg, uint8_t out[32]) {
  const mbedtls_md_info_t* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  mbedtls_md_hmac(info, (const uint8_t*)CLAVE_APP, strlen(CLAVE_APP),
                  (const uint8_t*)msg.c_str(), msg.length(), out);
}

// Nueva conexión: desafío aleatorio (generador por hardware del ESP32)
void nuevaSesion(Sesion& s) {
  uint32_t a = esp_random(), b = esp_random();
  snprintf(s.desafio, sizeof(s.desafio), "%08lX%08lX", (unsigned long)a, (unsigned long)b);
  s.autenticado = false;
  s.seqTx = s.seqRx = 0;
  s.fallos = 0;
  memset(s.kTx, 0, sizeof(s.kTx));
  memset(s.kRx, 0, sizeof(s.kRx));
}

String lineaHello(const Sesion& s) {
  return String("HELLO,ControlAforo-ESP32,") + VERSION_FW + "," + s.desafio;
}

// Revisa "AUTH2,<nonce app>,<hmac>". Si es correcta, calcula las llaves de sesión.
bool verificarAuth(Sesion& s, const String& linea) {
  if (!linea.startsWith("AUTH2,") || linea.length() != 6 + 16 + 1 + 64) return false;
  if (linea[22] != ',') return false;
  String nonceApp = linea.substring(6, 22);
  uint8_t tmp[32], recibido[32], esperado[32];
  size_t n;
  if (!deHex(nonceApp, tmp, 8, n) || n != 8) return false;
  if (!deHex(linea.substring(23), recibido, 32, n) || n != 32) return false;

  String base = String(s.desafio) + "|" + nonceApp;
  hmacClave("AUTH|" + base, esperado);
  uint8_t dif = 0;                                   // Comparación en tiempo constante
  for (uint8_t i = 0; i < 32; i++) dif |= esperado[i] ^ recibido[i];
  if (dif != 0) return false;

  uint8_t k[32];
  hmacClave("S2C|" + base, k); memcpy(s.kTx, k, 16);   // ESP32 -> app
  hmacClave("C2S|" + base, k); memcpy(s.kRx, k, 16);   // app -> ESP32
  s.autenticado = true;
  s.seqTx = s.seqRx = 0;
  s.fallos = 0;
  return true;
}

void armarIv(uint32_t seq, uint8_t iv[12]) {
  memset(iv, 0, 12);
  iv[8] = (uint8_t)(seq >> 24); iv[9] = (uint8_t)(seq >> 16);
  iv[10] = (uint8_t)(seq >> 8); iv[11] = (uint8_t)seq;
}

// texto -> "$<seq>,<hex(AES-GCM(texto*CRC))>"
String cifrarTrama(Sesion& s, const String& texto) {
  String plano = texto.substring(0, 150);
  plano += "*" + hex4(crc16(plano.c_str(), plano.length()));
  size_t n = plano.length();
  uint8_t buf[200];
  uint8_t iv[12];
  s.seqTx++;
  armarIv(s.seqTx, iv);
  mbedtls_gcm_context g;
  mbedtls_gcm_init(&g);
  mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, s.kTx, 128);
  mbedtls_gcm_crypt_and_tag(&g, MBEDTLS_GCM_ENCRYPT, n, iv, 12, nullptr, 0,
                            (const uint8_t*)plano.c_str(), buf, 16, buf + n);
  mbedtls_gcm_free(&g);
  return String("$") + String(s.seqTx) + "," + aHex(buf, n + 16);
}

// 0 = correcta, 1 = formato, 2 = repetida, 3 = alterada (GCM), 4 = CRC
uint8_t descifrarTrama(Sesion& s, const String& linea, String& texto) {
  if (linea.length() < 4 || linea[0] != '$') return 1;
  int coma = linea.indexOf(',');
  if (coma < 2 || coma > 11) return 1;
  for (int i = 1; i < coma; i++) if (!isDigit(linea[i])) return 1;
  uint32_t seq = strtoul(linea.substring(1, coma).c_str(), nullptr, 10);
  if (seq <= s.seqRx) return 2;

  uint8_t datos[200], plano[200];
  size_t n;
  if (!deHex(linea.substring(coma + 1), datos, sizeof(datos), n) || n < 16 + 6) return 1;
  size_t largo = n - 16;
  uint8_t iv[12];
  armarIv(seq, iv);
  mbedtls_gcm_context g;
  mbedtls_gcm_init(&g);
  mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, s.kRx, 128);
  int r = mbedtls_gcm_auth_decrypt(&g, largo, iv, 12, nullptr, 0, datos + largo, 16, datos, plano);
  mbedtls_gcm_free(&g);
  if (r != 0) return 3;

  for (size_t i = 0; i < largo; i++) if (plano[i] < 32 || plano[i] > 126) return 1;
  plano[largo] = 0;
  String p((const char*)plano);
  int ast = p.lastIndexOf('*');
  if (ast < 0 || p.length() - ast != 5) return 4;
  String cuerpo = p.substring(0, ast);
  uint8_t crc[2];
  if (!deHex(p.substring(ast + 1), crc, 2, n)) return 4;
  if (crc16(cuerpo.c_str(), cuerpo.length()) != (uint16_t)((crc[0] << 8) | crc[1])) return 4;

  s.seqRx = seq;
  texto = cuerpo;
  return 0;
}

void enviarSeguro(Sesion& s, Print& salida, const String& texto) {
  salida.print(cifrarTrama(s, texto));
  salida.print('\n');
}

// ============================================================================
//  SALIDA: cada línea va al USB y a todos los clientes autenticados
// ============================================================================
void emitir(const String& linea) {
  Serial.println(linea);
  for (uint8_t i = 0; i < MAX_CLIENTES; i++) {
    Cliente& c = clientes[i];
    if (c.activo && c.ses.autenticado && c.sock.connected()) enviarSeguro(c.ses, c.sock, linea);
  }
  if (btConectado && btSes.autenticado) enviarSeguro(btSes, SerialBT, linea);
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
bool acumular(char c, String& buf, uint16_t largoMax) {
  if (c == '\n' || c == '\r') return buf.length() > 0;
  if (c < 32 || c > 126) return false;          // Ruido
  if (buf.length() < largoMax) buf += c;
  return false;
}

// Línea de un cliente remoto. Devuelve false si hay que desconectarlo.
bool lineaRemota(String linea, Sesion& s, Stream& salida) {
  linea.trim();
  if (!s.autenticado) {
    if (verificarAuth(s, linea)) {
      Serial.println("# Cliente autenticado: sesion cifrada AES-GCM");
      enviarSeguro(s, salida, "OK,AUTH");
      enviarSeguro(s, salida, lineaEstado());
      return true;
    }
    Serial.println("# Autenticacion rechazada");
    salida.print("ERR,AUTH\n");
    return false;
  }
  String texto;
  uint8_t r = descifrarTrama(s, linea, texto);
  if (r != 0) {
    const char* motivo = r == 2 ? "TRAMA_REPETIDA" : r == 3 ? "TRAMA_ALTERADA" : r == 4 ? "CRC" : "TRAMA_INVALIDA";
    s.fallos++;
    Serial.println(String("# Trama rechazada: ") + motivo);
    enviarSeguro(s, salida, String("ERR,") + motivo);
    return s.fallos < MAX_FALLOS_TRAMA;
  }
  s.fallos = 0;
  if (texto.length() > 31) { enviarSeguro(s, salida, "ERR,LINEA_LARGA"); return true; }
  procesarComando(texto);
  return true;
}

void atenderUsb() {
  while (Serial.available()) {
    if (acumular((char)Serial.read(), bufUsb, 64)) { procesarComando(bufUsb); bufUsb = ""; }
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
      c.buf = ""; c.activo = true; c.tInicio = ahora;
      nuevaSesion(c.ses);
      c.sock.print(lineaHello(c.ses) + "\n");
      Serial.println("# App conectada por WiFi desde " + c.sock.remoteIP().toString());
    }
  }
  for (uint8_t i = 0; i < MAX_CLIENTES; i++) {
    Cliente& c = clientes[i];
    if (!c.activo) continue;
    if (!c.sock.connected()) { c.sock.stop(); c.activo = false; continue; }
    if (!c.ses.autenticado && ahora - c.tInicio > TIEMPO_AUTH_MS) {
      c.sock.print("ERR,AUTH_TIEMPO\n"); c.sock.stop(); c.activo = false; continue;
    }
    while (c.sock.available()) {
      if (acumular((char)c.sock.read(), c.buf, LARGO_MAX_TRAMA)) {
        bool seguir = lineaRemota(c.buf, c.ses, c.sock);
        c.buf = "";
        if (!seguir) { c.sock.stop(); c.activo = false; break; }
      }
    }
  }
}

void atenderBluetooth(unsigned long ahora) {
  bool hay = SerialBT.hasClient();
  if (hay && !btConectado) {
    btConectado = true; btInicio = ahora; bufBt = "";
    nuevaSesion(btSes);
    SerialBT.print(lineaHello(btSes) + "\n");
  } else if (!hay && btConectado) {
    btConectado = false; btSes.autenticado = false;
  }
  if (!btConectado) return;
  if (!btSes.autenticado && ahora - btInicio > TIEMPO_AUTH_MS) {
    SerialBT.print("ERR,AUTH_TIEMPO\n"); SerialBT.disconnect(); btConectado = false; return;
  }
  while (SerialBT.available()) {
    if (acumular((char)SerialBT.read(), bufBt, LARGO_MAX_TRAMA)) {
      bool seguir = lineaRemota(bufBt, btSes, SerialBT);
      bufBt = "";
      if (!seguir) { SerialBT.disconnect(); btConectado = false; btSes.autenticado = false; break; }
    }
  }
}

void iniciarWifi() {
  bool conectado = false;
  if (strlen(WIFI_SSID) > 0) {
    Serial.printf("# Conectando a la red \"%s\"", WIFI_SSID);
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);
    WiFi.setAutoReconnect(true);
    WiFi.begin(WIFI_SSID, WIFI_PASS);
    unsigned long inicio = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - inicio < 20000) {
      delay(500);
      Serial.print(".");
    }
    Serial.println();
    conectado = WiFi.status() == WL_CONNECTED;
    if (conectado) {
      Serial.println("# WiFi conectado. IP para la app: " + WiFi.localIP().toString() +
                     "  puerto: " + String(PUERTO_TCP));
      mostrarMensaje("IP para la app:", WiFi.localIP().toString(), 8000);
    } else {
      Serial.println("# No se pudo conectar a la red. Revisa nombre, clave y que sea 2,4 GHz.");
    }
  }
  if (!conectado) {
    WiFi.disconnect();
    WiFi.mode(WIFI_AP);
    WiFi.softAP(AP_SSID, AP_PASS);
    Serial.println(String("# Red propia: ") + AP_SSID + "  clave: " + AP_PASS);
    Serial.println("# IP para la app: " + WiFi.softAPIP().toString() + "  puerto: " + String(PUERTO_TCP));
    mostrarMensaje("Red ControlAforo", WiFi.softAPIP().toString(), 8000);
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
  SerialBT.enableSSP();   // Emparejamiento seguro: el enlace Bluetooth queda cifrado
  if (!SerialBT.begin(BT_NOMBRE)) emitirError("BT_NO_INICIA");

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