/*
  ISV - Paso 5: monitoreo en vivo con Firebase (versión 2, 1-12-2026)
  ESP32 DevKit (ESP-WROOM-32) + ADXL345 (GY-291) por SPI + semáforo LED + pulsador

  Qué cambia respecto de ISV_velocidad_firebase (Paso 4):
   1. DATOS EN VIVO: después de CADA bloque (≈ 2,5 s) se calcula el promedio móvil de los
      últimos 4 bloques y se publica en /vivo. El LED y la app se actualizan cada ≈ 3 s,
      en vez de cada ≈ 15 s. El valor sigue siendo el promedio de 4 bloques (≈ 9 s de señal).
   2. ENVÍO MÁS RÁPIDO: la conexión segura con Firebase se abre una vez y se reutiliza
      (antes se abría dos veces por medición, 1 a 3 s cada vez). Cada medición completa
      se envía en UNA sola petición que escribe /vivo, /ultima, /espectro y /mediciones.
   3. ESPECTRO: cada medición completa envía la velocidad RMS por bandas de 10 Hz
      (10 a 1000 Hz, 99 bandas) de cada eje, para el gráfico de espectro de la app.
   4. HORA DE CADA MEDICIÓN: se guarda el momento en que se midió; si estaba sin
      internet, la hora se reconstruye al enviarla. La clave de cada medición es su hora
      en milisegundos, así el historial queda ordenado.

  Estructura en Realtime Database (/isv/<MAQUINA_ID>/...):
     vivo        promedio móvil de 4 bloques, cada ≈ 3 s
     ultima      última medición completa (4 bloques nuevos)
     espectro    espectro de la última medición completa
     mediciones/<hora en ms>   historial de mediciones completas

  Funciona SIN internet: mide, clasifica y enciende el LED igual. Las mediciones completas
  que no se pudieron enviar quedan en una cola (hasta 30) y se envían al volver la conexión.

  Montaje, ruido y calibración: iguales al Paso 3. Monitor serie y Python: 115200 baudios.
  La línea "Medicion N | ..." no cambia, así que capturar_isv.py sigue funcionando.
*/

#include <SPI.h>
#include <math.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <time.h>
#include <sys/time.h>

// Datos de una medición (al inicio para que el Arduino IDE la conozca antes de usarla)
struct Medicion {
  uint32_t n;          // número de medición desde el encendido
  uint32_t msLocal;    // millis() del momento de la medición (para reconstruir la hora)
  uint64_t epochMs;    // hora real en ms (0 si aún no había hora de internet)
  float fs; uint32_t desb;
  float v[3], f[3], vRad; char zona; bool valida;
};
void encolar(const Medicion &m);
void medicionJSON(const Medicion &m, uint64_t epochMs, char *dest, size_t n);

// ================== DATOS DE CONEXIÓN (completar) ==================
const char *WIFI_SSID     = "NOMBRE_DE_TU_RED";       // red de 2,4 GHz (el ESP32 no usa 5 GHz)
const char *WIFI_PASS     = "CLAVE_DE_TU_RED";
const char *API_KEY       = "TU_API_KEY_DE_FIREBASE";             // Firebase: apiKey de la app web
const char *DATABASE_URL  = "https://TU-PROYECTO-default-rtdb.firebaseio.com";  // sin "/" al final
const char *USER_EMAIL    = "correo_del_esp32@ejemplo.cl";           // usuario creado en Authentication
const char *USER_PASS     = "CLAVE_DEL_USUARIO_ESP32";
const char *MAQUINA_ID    = "torno_skand_motor";      // nombre de la máquina en la base de datos
// ===================================================================

// ---------- Pines ----------
const int PIN_CS = 5, PIN_SCK = 18, PIN_MISO = 19, PIN_MOSI = 23, PIN_INT1 = 4;
const int LED_VERDE = 25, LED_AMAR = 26, LED_ROJO = 27, PIN_BOTON = 32;

// ---------- Registros del ADXL345 ----------
const uint8_t REG_DEVID = 0x00, REG_BW_RATE = 0x2C, REG_POWER_CTL = 0x2D, REG_INT_ENABLE = 0x2E;
const uint8_t REG_INT_MAP = 0x2F, REG_INT_SOURCE = 0x30, REG_DATA_FORMAT = 0x31, REG_DATAX0 = 0x32;
const uint8_t REG_FIFO_CTL = 0x38, REG_FIFO_STATUS = 0x39;

// ---------- Adquisición ----------
const int N_BLOQUE  = 8192;   // muestras por bloque (potencia de 2 para la FFT)
const int N_BLOQUES = 4;      // bloques promediados por medición
const int WATERMARK = 16;
SPISettings ajustesSPI(2000000, MSBFIRST, SPI_MODE3);

// ---------- Motor del torno (placa) ----------
const float RPM_MOTOR = 1450.0;   // r/min a 50 Hz -> 24,2 Hz

// ---------- Ensamble del sensor ----------
const char EJE_AXIAL = 'X';       // eje paralelo al eje del motor ('X', 'Y' o 'Z')

// ---------- Ruido propio del ISV (mm/s), medido con el sensor quieto ----------
// Prueba de ruido del 18-11-2026 (promedio de 4 mediciones, sensor quieto sobre la mesa).
// Para repetir la prueba de ruido, vuelve a dejarlos en 0.0.
const float RUIDO_X = 0.149, RUIDO_Y = 0.150, RUIDO_Z = 0.255;

// ---------- Límites ISO 10816-1, Clase I (mm/s) ----------
const float LIM_AB = 0.71, LIM_BC = 1.8, LIM_CD = 4.5;

// ==DSP_INICIO==
// ---------- Calibración por gravedad (prueba de las 6 posiciones, 18-11-2026) ----------
const float G_POR_LSB = 0.0039;
const float DESFASE_X = 0.103,  SENS_X = 1.257;
const float DESFASE_Y = -0.456, SENS_Y = 1.225;
const float DESFASE_Z = 5.385,  SENS_Z = 1.047;

const float F_MIN = 10.0, F_MAX = 1000.0;   // banda de la norma (Hz)
const double G0 = 9.80665;                  // m/s² por g
const double DOS_PI = 6.283185307179586;
const float ANCHO_BANDA = 10.0;                 // Hz por banda del espectro enviado a la app
const int N_BANDAS = 99;                        // 10-20, 20-30, ... , 990-1000 Hz

float *re = nullptr, *im = nullptr;          // memoria de la FFT (2 x 16 KB, FFT de señal real)

// FFT radix-2 en el lugar (n potencia de 2)
void fftRadix2(float *xr, float *xi, int n) {
  for (int i = 1, j = 0; i < n; i++) {        // reordenamiento por inversión de bits
    int bit = n >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) { float t = xr[i]; xr[i] = xr[j]; xr[j] = t; t = xi[i]; xi[i] = xi[j]; xi[j] = t; }
  }
  for (int len = 2; len <= n; len <<= 1) {
    int mitad = len >> 1;
    double ang = -DOS_PI / len;
    for (int k = 0; k < mitad; k++) {
      float wr = (float)cos(ang * k), wi = (float)sin(ang * k);
      for (int i = k; i < n; i += len) {
        int j = i + mitad;
        float tr = xr[j] * wr - xi[j] * wi;
        float ti = xr[j] * wi + xi[j] * wr;
        xr[j] = xr[i] - tr; xi[j] = xi[i] - ti;
        xr[i] += tr;        xi[i] += ti;
      }
    }
  }
}

// Velocidad cuadrática media en la banda F_MIN..F_MAX para un eje y un bloque.
// Entrega (mm/s)²; además la aceleración cuadrática media en la banda (g²),
// la frecuencia de la mayor componente de velocidad y su valor (mm/s)².
double velocidad2(const int16_t *buf, int n, float desfase, float sens, float fs,
                  double &a2G, float &fPico, double &v2Pico, double *bandas) {
  // FFT de una señal real con la mitad de memoria: las n muestras reales se empaquetan como
  // n/2 números complejos (pares = parte real, impares = parte imaginaria), se calcula una FFT
  // de n/2 puntos y luego se separa el espectro. El resultado es el mismo que una FFT de n puntos.
  const int h = n / 2;
  double media = 0;
  for (int i = 0; i < n; i++) media += (buf[i] * G_POR_LSB - desfase) / sens;
  media /= n;
  double sw2 = 0;
  for (int k = 0; k < h; k++) {
    int i0 = 2 * k, i1 = 2 * k + 1;
    float w0 = 0.5f * (1.0f - (float)cos(DOS_PI * i0 / n));   // ventana Hann
    float w1 = 0.5f * (1.0f - (float)cos(DOS_PI * i1 / n));
    re[k] = (float)(((buf[i0] * G_POR_LSB - desfase) / sens - media) * w0);
    im[k] = (float)(((buf[i1] * G_POR_LSB - desfase) / sens - media) * w1);
    sw2 += (double)w0 * w0 + (double)w1 * w1;
  }
  fftRadix2(re, im, h);
  const double k0 = 2.0 / ((double)n * sw2);   // Parseval, espectro de un lado
  double a2 = 0, v2 = 0; v2Pico = 0; fPico = 0;
  for (int k = 1; k < h; k++) {
    double f = (double)k * fs / n;
    if (f < F_MIN || f > F_MAX) continue;
    // Separación: X[k] = E + W^k·O, con E = (Z[k] + conj(Z[h-k]))/2 y O = -i·(Z[k] - conj(Z[h-k]))/2
    double zr = re[k], zi = im[k], cr = re[h - k], ci = -im[h - k];
    double er = 0.5 * (zr + cr), ei = 0.5 * (zi + ci);
    double orr = 0.5 * (zi - ci), oi = -0.5 * (zr - cr);
    double ang = DOS_PI * k / n;
    double wr = cos(ang), wi = -sin(ang);
    double xr = er + (wr * orr - wi * oi);
    double xi = ei + (wr * oi + wi * orr);
    double p = xr * xr + xi * xi;                                  // g²
    a2 += p;
    double vk = p * G0 * G0 / ((DOS_PI * f) * (DOS_PI * f));     // (m/s)²
    v2 += vk;
    if (vk > v2Pico) { v2Pico = vk; fPico = (float)f; }
    if (bandas) {                                  // espectro por bandas de ANCHO_BANDA Hz
      int b = (int)((f - F_MIN) / ANCHO_BANDA);
      if (b >= N_BANDAS) b = N_BANDAS - 1;
      bandas[b] += vk * k0 * 1e6;                  // (mm/s)² de la banda
    }
  }
  a2G = a2 * k0;
  v2Pico *= k0 * 1e6;
  return v2 * k0 * 1e6;                         // (mm/s)²
}
// ==DSP_FIN==

// Memoria de un bloque crudo (3 x 8192 x 2 bytes = 48 KB)
int16_t bufX[N_BLOQUE], bufY[N_BLOQUE], bufZ[N_BLOQUE];
uint32_t mediciones = 0;
bool enviarCSV = false, botonAntes = false;

// ---------- Comunicación con el sensor ----------
void escribirRegistro(uint8_t reg, uint8_t valor) {
  SPI.beginTransaction(ajustesSPI); digitalWrite(PIN_CS, LOW);
  SPI.transfer(reg & 0x3F); SPI.transfer(valor);
  digitalWrite(PIN_CS, HIGH); SPI.endTransaction();
}
uint8_t leerRegistro(uint8_t reg) {
  SPI.beginTransaction(ajustesSPI); digitalWrite(PIN_CS, LOW);
  SPI.transfer(0x80 | (reg & 0x3F)); uint8_t v = SPI.transfer(0x00);
  digitalWrite(PIN_CS, HIGH); SPI.endTransaction();
  return v;
}
inline void leerMuestra(int16_t &x, int16_t &y, int16_t &z) {
  uint8_t b[6];
  SPI.beginTransaction(ajustesSPI); digitalWrite(PIN_CS, LOW);
  SPI.transfer(0xC0 | REG_DATAX0);
  for (int i = 0; i < 6; i++) b[i] = SPI.transfer(0x00);
  digitalWrite(PIN_CS, HIGH); SPI.endTransaction();
  x = (int16_t)((b[1] << 8) | b[0]); y = (int16_t)((b[3] << 8) | b[2]); z = (int16_t)((b[5] << 8) | b[4]);
  delayMicroseconds(5);
}
void vaciarFIFO() {
  int16_t x, y, z;
  for (int i = 0; i < 40; i++) { if ((leerRegistro(REG_FIFO_STATUS) & 0x3F) == 0) break; leerMuestra(x, y, z); }
  leerRegistro(REG_INT_SOURCE);
}
void revisarBoton() {
  bool apretado = (digitalRead(PIN_BOTON) == LOW);
  if (apretado && !botonAntes) enviarCSV = true;
  botonAntes = apretado;
}

bool adquirirBloque(uint32_t &desbordes, float &fsMedida) {
  desbordes = 0;
  int n = 0, nPrimerLote = 0;
  uint32_t tPrimero = 0, tUltimo = 0, tEspera = millis();
  vaciarFIFO();
  while (n < N_BLOQUE) {
    if (digitalRead(PIN_INT1) == HIGH) {
      uint32_t ahora = micros();
      if (leerRegistro(REG_INT_SOURCE) & 0x01) desbordes++;
      int disponibles = leerRegistro(REG_FIFO_STATUS) & 0x3F, leidas = 0;
      for (int k = 0; k < disponibles && n < N_BLOQUE; k++) { leerMuestra(bufX[n], bufY[n], bufZ[n]); n++; leidas++; }
      if (tPrimero == 0) { tPrimero = ahora; nPrimerLote = leidas; }
      tUltimo = ahora; tEspera = millis();
      revisarBoton();
    } else if (millis() - tEspera > 200) return false;
  }
  fsMedida = (tUltimo > tPrimero) ? (float)(n - nPrimerLote) * 1e6 / (float)(tUltimo - tPrimero) : 0;
  return true;
}

void leds(bool v, bool a, bool r) { digitalWrite(LED_VERDE, v); digitalWrite(LED_AMAR, a); digitalWrite(LED_ROJO, r); }
void errorFatal(const char *m) { Serial.println(m); while (true) { digitalWrite(LED_ROJO, !digitalRead(LED_ROJO)); delay(250); } }
float descontarRuido(float v, float ruido) { return sqrt(max(0.0f, v * v - ruido * ruido)); }
char zona(float v) { return v <= LIM_AB ? 'A' : v <= LIM_BC ? 'B' : v <= LIM_CD ? 'C' : 'D'; }
void mostrarZona(char z, bool valida) {
  if (!valida) { leds(false, true, true); return; }
  leds(z == 'A' || z == 'B', z == 'C', z == 'D');
}

// ================== Hora ==================
// Número de 64 bits a texto (sin depender del formato de 64 bits de printf). dest: 21 caracteres
void u64aTexto(uint64_t v, char *dest) {
  char b[21]; int i = 20; b[i] = '\0';
  if (v == 0) b[--i] = '0';
  while (v > 0 && i > 0) { b[--i] = '0' + (char)(v % 10); v /= 10; }
  strcpy(dest, &b[i]);
}

// Hora real en ms desde 1970 (0 si todavía no se sincronizó por internet)
uint64_t ahoraEpochMs() {
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  if (tv.tv_sec < 1700000000) return 0;
  return (uint64_t)tv.tv_sec * 1000ULL + tv.tv_usec / 1000;
}
// Hora real de una medición: la guardada, o la reconstruida con millis() si se midió sin hora
uint64_t epochDeMedicion(const Medicion &m) {
  if (m.epochMs) return m.epochMs;
  uint64_t ahora = ahoraEpochMs();
  if (!ahora) return 0;
  return ahora - (uint64_t)(millis() - m.msLocal);
}
void fechaTexto(uint64_t epochMs, char *dest, size_t n) {
  if (!epochMs) { snprintf(dest, n, "sin hora"); return; }
  time_t s = (time_t)(epochMs / 1000ULL);
  struct tm t;
  localtime_r(&s, &t);
  strftime(dest, n, "%Y-%m-%d %H:%M:%S", &t);
}

// ================== Wi-Fi ==================
uint32_t ultimoIntentoWifi = 0;
volatile int ultimaRazonWifi = 0;
void alDesconectarWifi(WiFiEvent_t evento, WiFiEventInfo_t info) {
  ultimaRazonWifi = info.wifi_sta_disconnected.reason;
}
const char *explicarRazonWifi(int r) {
  switch (r) {
    case 201: return "no encuentra la red (nombre distinto o red apagada)";
    case 15:  return "clave incorrecta";
    case 202: return "autenticacion rechazada";
    case 203: return "la red rechazo al equipo";
    case 204: return "falla el saludo de seguridad (prueba WPA2-Personal)";
    case 0:   return "sin informacion";
    default:  return "otra razon";
  }
}
void conectarWifi(uint32_t esperaMs) {
  if (WiFi.status() == WL_CONNECTED) return;
  ultimoIntentoWifi = millis();
  WiFi.disconnect();
  delay(100);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < esperaMs) delay(250);
  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("Wi-Fi conectado: %s (IP %s, senal %d dBm)\n", WIFI_SSID, WiFi.localIP().toString().c_str(), WiFi.RSSI());
    configTzTime("<-04>4<-03>,M9.1.6/24,M4.1.6/24", "pool.ntp.org", "time.google.com");  // hora de Chile continental
  } else {
    Serial.printf("   Wi-Fi: no conecta a [%s]. Razon %d: %s\n", WIFI_SSID, ultimaRazonWifi, explicarRazonWifi(ultimaRazonWifi));
  }
}

// ================== Firebase ==================
const int COLA_MAX = 30;
Medicion cola[COLA_MAX];
int colaIni = 0, colaN = 0;
String idToken = "", refreshToken = "";
uint32_t tokenHastaMs = 0;

// Conexión segura con la base de datos, abierta una vez y reutilizada (HTTP/1.1 keep-alive)
WiFiClientSecure clienteDB;
String hostDB;
String respuestaDB;                      // texto de la respuesta de Firebase cuando hay error

// Mensajes armados en memoria FIJA (reservada al compilar). Armarlos uniendo textos en la memoria
// dinámica fallaba sin aviso cuando no quedaba un bloque libre del tamaño necesario (mensaje vacío).
char cuerpoBuf[4600];
size_t cuerpoLen = 0;
bool cuerpoLleno = false;
char cabBuf[1900];
void cuerpoInicio() { cuerpoLen = 0; cuerpoBuf[0] = '\0'; cuerpoLleno = false; }
void cuerpoAgregar(const char *t) {
  size_t n = strlen(t);
  if (cuerpoLen + n >= sizeof(cuerpoBuf)) { cuerpoLleno = true; return; }
  memcpy(cuerpoBuf + cuerpoLen, t, n + 1);
  cuerpoLen += n;
}

void encolar(const Medicion &m) {
  if (colaN == COLA_MAX) { colaIni = (colaIni + 1) % COLA_MAX; colaN--; }   // se pierde la más antigua
  cola[(colaIni + colaN) % COLA_MAX] = m;
  colaN++;
}

// Petición HTTPS de un solo uso (para iniciar sesión, pocas veces por hora)
int peticionAuth(const String &url, const String &cuerpo, const char *tipo, String &respuesta) {
  WiFiClientSecure cliente;
  cliente.setInsecure();                 // prototipo: no se verifica el certificado del servidor
  HTTPClient http;
  http.setTimeout(10000);
  if (!http.begin(cliente, url)) return -1;
  http.addHeader("Content-Type", tipo);
  int codigo = http.POST(cuerpo);
  respuesta = (codigo > 0) ? http.getString() : "";
  http.end();
  return codigo;
}

// Lee una línea de la respuesta (sin \r\n). false si se acaba el tiempo o se cierra la conexión.
bool leerLinea(String &linea, uint32_t limiteMs) {
  linea = "";
  uint32_t t0 = millis();
  while (millis() - t0 < limiteMs) {
    while (clienteDB.available()) {
      char c = clienteDB.read();
      if (c == '\n') { linea.trim(); return true; }
      linea += c;
    }
    if (!clienteDB.connected()) return false;
    delay(1);
  }
  return false;
}
// Lee hasta 300 caracteres de la respuesta (para mostrar el mensaje de error de Firebase)
void leerTexto(long n) {
  uint32_t t0 = millis();
  while (n > 0 && millis() - t0 < 3000) {
    if (clienteDB.available()) { char c = clienteDB.read(); n--; if (respuestaDB.length() < 300) respuestaDB += c; }
    else delay(1);
  }
}
void descartar(long n) {
  uint32_t t0 = millis();
  while (n > 0 && millis() - t0 < 3000) {
    if (clienteDB.available()) { clienteDB.read(); n--; } else delay(1);
  }
}

// Una petición a la base de datos por la conexión abierta. Devuelve el código HTTP (negativo si falla).
int peticionDBunaVez(const char *metodo, const char *ruta, const char *cuerpo, size_t largoCuerpo) {
  int nc = snprintf(cabBuf, sizeof(cabBuf),
                    "%s %s?print=silent&auth=%s HTTP/1.1\r\nHost: %s\r\nContent-Type: application/json\r\n"
                    "Content-Length: %u\r\nConnection: keep-alive\r\n\r\n",
                    metodo, ruta, idToken.c_str(), hostDB.c_str(), (unsigned)largoCuerpo);
  if (nc <= 0 || nc >= (int)sizeof(cabBuf)) return -5;
  if (!clienteDB.connected()) {
    clienteDB.stop();
    if (!clienteDB.connect(hostDB.c_str(), 443)) return -1;
  }
  if (clienteDB.write((const uint8_t *)cabBuf, nc) != (size_t)nc) return -2;
  if (clienteDB.write((const uint8_t *)cuerpo, largoCuerpo) != largoCuerpo) return -2;
  respuestaDB = "";
  String linea;
  if (!leerLinea(linea, 6000)) return -3;                 // "HTTP/1.1 204 No Content"
  int sp = linea.indexOf(' ');
  int codigo = (sp > 0) ? linea.substring(sp + 1, sp + 4).toInt() : -4;
  long largo = 0; bool porPartes = false, cerrar = false;
  while (leerLinea(linea, 4000)) {                         // cabeceras hasta la línea vacía
    if (linea.length() == 0) break;
    linea.toLowerCase();
    if (linea.startsWith("content-length:")) largo = linea.substring(15).toInt();
    else if (linea.startsWith("transfer-encoding:") && linea.indexOf("chunked") > 0) porPartes = true;
    else if (linea.startsWith("connection:") && linea.indexOf("close") > 0) cerrar = true;
  }
  if (porPartes) {                                         // respuesta por partes: se descarta
    String t;
    while (leerLinea(t, 3000)) {
      long n = strtol(t.c_str(), nullptr, 16);
      if (n <= 0) { leerLinea(t, 1000); break; }
      leerTexto(n);
      leerLinea(t, 1000);
    }
  } else {
    leerTexto(largo);
  }
  if (cerrar) clienteDB.stop();
  return codigo;
}

// Si la conexión guardada se cortó, la abre de nuevo y reintenta una vez
int peticionDB(const char *metodo, const char *ruta, const char *cuerpo, size_t largoCuerpo) {
  int codigo = peticionDBunaVez(metodo, ruta, cuerpo, largoCuerpo);
  if (codigo < 0 && codigo != -5) {
    clienteDB.stop();
    codigo = peticionDBunaVez(metodo, ruta, cuerpo, largoCuerpo);
  }
  return codigo;
}

// Lee el valor de texto o número de un campo en una respuesta JSON sencilla
String campoJSON(const String &json, const char *clave) {
  String k = String("\"") + clave + "\"";
  int i = json.indexOf(k);
  if (i < 0) return "";
  i = json.indexOf(':', i + k.length());
  if (i < 0) return "";
  i++;
  while (i < (int)json.length() && (json[i] == ' ' || json[i] == '\n' || json[i] == '\r')) i++;
  if (i < (int)json.length() && json[i] == '"') {
    int j = json.indexOf('"', i + 1);
    return (j > i) ? json.substring(i + 1, j) : "";
  }
  int j = i;
  while (j < (int)json.length() && json[j] != ',' && json[j] != '}' && json[j] != '\n') j++;
  return json.substring(i, j);
}

// Duración del permiso en ms, con 5 minutos de margen (Firebase entrega 3600 s)
uint32_t duracionToken(const String &segundos) {
  long s = segundos.toInt();
  if (s < 600) s = 3600;
  return (uint32_t)(s - 300) * 1000UL;
}

// Inicia sesión (o renueva el permiso) en Firebase Authentication. El permiso dura 1 hora.
bool asegurarToken() {
  if (idToken.length() > 0 && (int32_t)(tokenHastaMs - millis()) > 0) return true;
  clienteDB.stop();                      // libera la memoria de esa conexión segura mientras se inicia sesión
  String resp; int codigo;
  if (refreshToken.length() > 0) {
    String url = String("https://securetoken.googleapis.com/v1/token?key=") + API_KEY;
    codigo = peticionAuth(url, "grant_type=refresh_token&refresh_token=" + refreshToken,
                          "application/x-www-form-urlencoded", resp);
    if (codigo == 200) {
      idToken = campoJSON(resp, "id_token");
      refreshToken = campoJSON(resp, "refresh_token");
      tokenHastaMs = millis() + duracionToken(campoJSON(resp, "expires_in"));
      if (idToken.length() > 0) return true;
    }
  }
  String url = String("https://identitytoolkit.googleapis.com/v1/accounts:signInWithPassword?key=") + API_KEY;
  String cuerpo = String("{\"email\":\"") + USER_EMAIL + "\",\"password\":\"" + USER_PASS + "\",\"returnSecureToken\":true}";
  codigo = peticionAuth(url, cuerpo, "application/json", resp);
  if (codigo != 200) {
    Serial.printf("   Firebase: no se pudo iniciar sesion (codigo %d). %s\n", codigo, campoJSON(resp, "message").c_str());
    Serial.printf("   Memoria libre %u bytes, bloque mayor %u bytes\n", (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
    idToken = "";
    return false;
  }
  idToken = campoJSON(resp, "idToken");
  refreshToken = campoJSON(resp, "refreshToken");
  tokenHastaMs = millis() + duracionToken(campoJSON(resp, "expiresIn"));
  Serial.println("   Firebase: sesion iniciada.");
  return idToken.length() > 0;
}

// Envía un cambio (PATCH) a /isv/<MAQUINA_ID>. Reintenta una vez si el permiso venció.
// Devuelve el código HTTP (200 o 204 = correcto; 0 = sin Wi-Fi o sin sesión).
int enviarParche(const char *queEs) {
  if (WiFi.status() != WL_CONNECTED) return 0;
  if (cuerpoLleno || cuerpoLen == 0) {
    Serial.printf("   Firebase: mensaje %s %s; no se envia.\n", queEs, cuerpoLleno ? "demasiado largo" : "vacio");
    return -6;
  }
  if (!asegurarToken()) return 0;
  char ruta[96];
  snprintf(ruta, sizeof(ruta), "/isv/%s.json", MAQUINA_ID);
  int codigo = peticionDB("PATCH", ruta, cuerpoBuf, cuerpoLen);
  if (codigo == 401) {
    idToken = "";
    if (!asegurarToken()) return 0;
    codigo = peticionDB("PATCH", ruta, cuerpoBuf, cuerpoLen);
  }
  if (codigo != 200 && codigo != 204) {
    Serial.printf("   Firebase: error al enviar %s (codigo %d). Respuesta: %s\n", queEs, codigo, respuestaDB.c_str());
    Serial.printf("   Enviado (%u caracteres): %.200s\n", (unsigned)cuerpoLen, cuerpoBuf);
    Serial.printf("   Memoria libre %u bytes, bloque mayor %u bytes\n", (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
    clienteDB.stop();                    // se abrirá una conexión nueva en el próximo envío
  }
  return codigo;
}
bool envioCorrecto(int codigo) { return codigo == 200 || codigo == 204; }

void medicionJSON(const Medicion &m, uint64_t epochMs, char *dest, size_t n) {
  char fecha[20], t[21];
  fechaTexto(epochMs, fecha, sizeof(fecha));
  u64aTexto(epochMs, t);
  snprintf(dest, n,
           "{\"t\":%s,\"fecha\":\"%s\",\"n\":%lu,\"fs_Hz\":%.1f,\"desbordes\":%lu,"
           "\"vX\":%.3f,\"fX\":%.1f,\"vY\":%.3f,\"fY\":%.1f,\"vZ\":%.3f,\"fZ\":%.1f,"
           "\"v_radial\":%.3f,\"zona\":\"%c\",\"valida\":%s,\"eje_axial\":\"%c\"}",
           t, fecha, (unsigned long)m.n, m.fs, (unsigned long)m.desb,
           m.v[0], m.f[0], m.v[1], m.f[1], m.v[2], m.f[2], m.vRad, m.zona, m.valida ? "true" : "false", EJE_AXIAL);
}

// Clave de la medición en el historial: su hora en ms (13 dígitos, se ordena sola). dest: 32 caracteres
void claveMedicion(const Medicion &m, uint64_t epochMs, char *dest, size_t n) {
  if (epochMs) { u64aTexto(epochMs, dest); return; }
  snprintf(dest, n, "sin_hora_%08lx_%lu", (unsigned long)(ESP.getEfuseMac() & 0xFFFFFFFF), (unsigned long)m.n);
}

// Envía las mediciones completas que quedaron en espera (las más antiguas primero)
void enviarPendientes(int maximo) {
  for (int k = 0; k < maximo && colaN > 0; k++) {
    const Medicion &m = cola[colaIni];
    uint64_t ep = epochDeMedicion(m);
    char med[460], clave[32];
    medicionJSON(m, ep, med, sizeof(med));
    claveMedicion(m, ep, clave, sizeof(clave));
    cuerpoInicio();
    cuerpoAgregar("{\"mediciones/"); cuerpoAgregar(clave); cuerpoAgregar("\":"); cuerpoAgregar(med); cuerpoAgregar("}");
    int codigo = enviarParche("medicion pendiente");
    if (codigo == 400) Serial.printf("   Se descarta la medicion %lu: Firebase rechazo sus datos.\n", (unsigned long)m.n);
    else if (!envioCorrecto(codigo)) return;     // sin conexión: se reintenta después
    colaIni = (colaIni + 1) % COLA_MAX; colaN--;
  }
}

// ================== Estado de la medición ==================
// Promedio móvil: (mm/s)² de cada eje en los últimos N_BLOQUES bloques
double v2Bloque[N_BLOQUES][3];
float fPicoBloque[N_BLOQUES][3];
double v2PicoBloque[N_BLOQUES][3];
float fsBloque[N_BLOQUES];
uint32_t desbBloque[N_BLOQUES];
int bloquesGuardados = 0, posBloque = 0, bloquesMedicion = 0;
double bandasMedicion[3][N_BANDAS];   // espectro acumulado de la medición completa en curso

// Agrega al mensaje el espectro por bandas: {"f0":10,"df":10,"x":[...],"y":[...],"z":[...]}
void agregarEspectro(int nBloques) {
  char num[24];
  snprintf(num, sizeof(num), "{\"f0\":%.0f,\"df\":%.0f", F_MIN, ANCHO_BANDA);
  cuerpoAgregar(num);
  const char *nombres[3] = {"x", "y", "z"};
  for (int e = 0; e < 3; e++) {
    snprintf(num, sizeof(num), ",\"%s\":[", nombres[e]);
    cuerpoAgregar(num);
    for (int b = 0; b < N_BANDAS; b++) {
      snprintf(num, sizeof(num), b ? ",%.3f" : "%.3f", sqrt(bandasMedicion[e][b] / nBloques));
      cuerpoAgregar(num);
    }
    cuerpoAgregar("]");
  }
  cuerpoAgregar("}");
}

// Resume los bloques guardados (promedio móvil) en una Medicion
Medicion resumir() {
  Medicion m;
  double v2[3] = {0, 0, 0}, v2p[3] = {0, 0, 0};
  float fp[3] = {0, 0, 0}, fsS = 0;
  uint32_t desb = 0;
  for (int b = 0; b < bloquesGuardados; b++) {
    for (int e = 0; e < 3; e++) {
      v2[e] += v2Bloque[b][e];
      if (v2PicoBloque[b][e] > v2p[e]) { v2p[e] = v2PicoBloque[b][e]; fp[e] = fPicoBloque[b][e]; }
    }
    fsS += fsBloque[b]; desb += desbBloque[b];
  }
  const float ruido[3] = {RUIDO_X, RUIDO_Y, RUIDO_Z};
  for (int e = 0; e < 3; e++) { m.v[e] = descontarRuido(sqrt(v2[e] / bloquesGuardados), ruido[e]); m.f[e] = fp[e]; }
  int ax = EJE_AXIAL == 'X' ? 0 : EJE_AXIAL == 'Y' ? 1 : 2;
  m.vRad = 0;
  for (int e = 0; e < 3; e++) if (e != ax && m.v[e] > m.vRad) m.vRad = m.v[e];
  m.zona = zona(m.vRad);
  m.fs = fsS / bloquesGuardados;
  m.desb = desb;
  m.valida = (desb == 0);
  m.n = mediciones;
  m.msLocal = millis();
  m.epochMs = ahoraEpochMs();
  return m;
}

void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println();
  Serial.println("=== ISV v2: velocidad RMS 10-1000 Hz, semaforo ISO 10816-1 Clase I y Firebase en vivo ===");
  pinMode(LED_VERDE, OUTPUT); pinMode(LED_AMAR, OUTPUT); pinMode(LED_ROJO, OUTPUT);
  pinMode(PIN_BOTON, INPUT_PULLUP); pinMode(PIN_INT1, INPUT);
  pinMode(PIN_CS, OUTPUT); digitalWrite(PIN_CS, HIGH);

  WiFi.mode(WIFI_STA);                                   // Wi-Fi primero, antes de reservar la memoria de la FFT
  WiFi.onEvent(alDesconectarWifi, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  clienteDB.setInsecure();                               // prototipo: no se verifica el certificado del servidor
  hostDB = String(DATABASE_URL);
  hostDB.replace("https://", "");
  if (hostDB.indexOf('/') >= 0) hostDB = hostDB.substring(0, hostDB.indexOf('/'));

  re = (float *)malloc(N_BLOQUE / 2 * sizeof(float));
  im = (float *)malloc(N_BLOQUE / 2 * sizeof(float));
  if (!re || !im) errorFatal("ERROR: no hay memoria para la FFT.");

  SPI.begin(PIN_SCK, PIN_MISO, PIN_MOSI, PIN_CS);
  delay(10);
  uint8_t id = leerRegistro(REG_DEVID);
  Serial.printf("DEVID leido: 0x%02X\n", id);
  if (id != 0xE5) errorFatal("ERROR: el ADXL345 no responde. Revisa las conexiones SPI.");

  escribirRegistro(REG_POWER_CTL, 0x00);
  escribirRegistro(REG_DATA_FORMAT, 0x0B);           // resolución completa, ±16 g
  escribirRegistro(REG_BW_RATE, 0x0F);               // 3200 Hz nominal
  escribirRegistro(REG_FIFO_CTL, 0x80 | WATERMARK);
  escribirRegistro(REG_INT_MAP, 0x00);
  escribirRegistro(REG_INT_ENABLE, 0x03);
  escribirRegistro(REG_POWER_CTL, 0x08);
  delay(20);

  Serial.printf("Motor: %.0f r/min -> frecuencia de giro 1x = %.1f Hz\n", RPM_MOTOR, RPM_MOTOR / 60.0);
  Serial.printf("Eje axial: %c. Clasificacion con el mayor eje radial. Limites: %.2f / %.1f / %.1f mm/s\n",
                EJE_AXIAL, LIM_AB, LIM_BC, LIM_CD);
  Serial.println("En vivo cada bloque (~3 s); medicion completa cada 4 bloques.");
  Serial.printf("Memoria libre: %u bytes (bloque mayor %u bytes)\n", (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
  Serial.printf("Conectando a Wi-Fi \"%s\"...\n", WIFI_SSID);
  conectarWifi(20000);
  if (WiFi.status() != WL_CONNECTED)
    Serial.println("Sin Wi-Fi por ahora: el ISV mide igual y enviara las mediciones cuando haya conexion.");
  Serial.println();
}

void loop() {
  revisarBoton();
  const float desf[3] = {DESFASE_X, DESFASE_Y, DESFASE_Z}, sens[3] = {SENS_X, SENS_Y, SENS_Z};
  int16_t *bufs[3] = {bufX, bufY, bufZ};

  // 1) Un bloque: adquirir y calcular
  uint32_t desb; float fs;
  if (!adquirirBloque(desb, fs)) errorFatal("ERROR: INT1 no avisa. Revisa el cable INT1 -> D4.");
  if (bloquesMedicion == 0) memset(bandasMedicion, 0, sizeof(bandasMedicion));
  for (int e = 0; e < 3; e++) {
    double a2b, v2pb; float fpb;
    v2Bloque[posBloque][e] = velocidad2(bufs[e], N_BLOQUE, desf[e], sens[e], fs, a2b, fpb, v2pb, bandasMedicion[e]);
    fPicoBloque[posBloque][e] = fpb;
    v2PicoBloque[posBloque][e] = v2pb;
  }
  fsBloque[posBloque] = fs;
  desbBloque[posBloque] = desb;
  posBloque = (posBloque + 1) % N_BLOQUES;
  if (bloquesGuardados < N_BLOQUES) bloquesGuardados++;
  bloquesMedicion++;
  bool completa = (bloquesMedicion == N_BLOQUES);
  if (completa) mediciones++;

  // 2) Promedio móvil de los últimos bloques -> LED y /vivo
  Medicion m = resumir();
  mostrarZona(m.zona, m.valida);

  // 3) Reconexión Wi-Fi si hace falta (sin detener la medición por mucho rato)
  if (WiFi.status() != WL_CONNECTED && millis() - ultimoIntentoWifi > 30000) conectarWifi(5000);

  uint32_t t0 = millis();
  bool enviado = false;
  if (completa) {
    // Medición completa: misma línea de siempre en el Monitor serie (capturar_isv.py)
    Serial.printf("Medicion %lu | fs = %.1f Hz | desbordes = %lu | vX = %.3f mm/s (%.1f Hz) | vY = %.3f mm/s (%.1f Hz) | "
                  "vZ = %.3f mm/s (%.1f Hz) | v_radial = %.3f mm/s | zona = %c\n",
                  (unsigned long)m.n, m.fs, (unsigned long)m.desb, m.v[0], m.f[0], m.v[1], m.f[1], m.v[2], m.f[2], m.vRad, m.zona);
    if (!m.valida) Serial.println("   ADVERTENCIA: se perdieron muestras; esta medicion no es valida.");
    encolar(m);
    // Primero las pendientes antiguas; después la actual, junto con /vivo, /ultima y /espectro en un solo envío
    if (colaN > 1) enviarPendientes(min(colaN - 1, 5));
    if (colaN == 1 && WiFi.status() == WL_CONNECTED) {
      uint64_t ep = epochDeMedicion(m);
      char med[460], clave[32];
      medicionJSON(m, ep, med, sizeof(med));
      claveMedicion(m, ep, clave, sizeof(clave));
      cuerpoInicio();
      cuerpoAgregar("{\"vivo\":"); cuerpoAgregar(med);
      cuerpoAgregar(",\"ultima\":"); cuerpoAgregar(med);
      cuerpoAgregar(",\"espectro\":"); agregarEspectro(N_BLOQUES);
      cuerpoAgregar(",\"mediciones/"); cuerpoAgregar(clave); cuerpoAgregar("\":"); cuerpoAgregar(med);
      cuerpoAgregar("}");
      int codigo = enviarParche("medicion completa");
      if (codigo == 400 || codigo == -6) {
        // Envío por partes para saber cuál falla y no perder el resto
        Serial.println("   Reintentando por partes...");
        cuerpoInicio(); cuerpoAgregar("{\"vivo\":"); cuerpoAgregar(med); cuerpoAgregar(",\"ultima\":"); cuerpoAgregar(med); cuerpoAgregar("}");
        int c1 = enviarParche("vivo/ultima");
        cuerpoInicio(); cuerpoAgregar("{\"mediciones/"); cuerpoAgregar(clave); cuerpoAgregar("\":"); cuerpoAgregar(med); cuerpoAgregar("}");
        int c2 = enviarParche("historial");
        cuerpoInicio(); cuerpoAgregar("{\"espectro\":"); agregarEspectro(N_BLOQUES); cuerpoAgregar("}");
        int c3 = enviarParche("espectro");
        Serial.printf("   Por partes: vivo/ultima %d, historial %d, espectro %d\n", c1, c2, c3);
        enviado = envioCorrecto(c1) && envioCorrecto(c2);
        if (!envioCorrecto(c2) && c2 != 400 && c2 != -6) codigo = c2;   // sin conexión: queda en espera
        else codigo = 200;                                              // enviado o rechazado: no bloquear la cola
      } else {
        enviado = envioCorrecto(codigo);
      }
      if (envioCorrecto(codigo)) { colaIni = (colaIni + 1) % COLA_MAX; colaN--; }
    }
    if (colaN > 0) Serial.printf("   %d medicion(es) en espera de envio.\n", colaN);
    bloquesMedicion = 0;
  } else if (WiFi.status() == WL_CONNECTED) {
    // Bloque intermedio: solo el valor en vivo (promedio móvil)
    char med[460];
    medicionJSON(m, m.epochMs, med, sizeof(med));
    cuerpoInicio();
    cuerpoAgregar("{\"vivo\":"); cuerpoAgregar(med); cuerpoAgregar("}");
    enviado = envioCorrecto(enviarParche("vivo"));
  }
  Serial.printf("   vivo: v_radial = %.3f mm/s, zona %c | bloque %d/%d | %s (%lu ms)\n",
                m.vRad, m.zona, completa ? N_BLOQUES : bloquesMedicion, N_BLOQUES,
                enviado ? "enviado" : (WiFi.status() == WL_CONNECTED ? "sin enviar" : "sin Wi-Fi"),
                (unsigned long)(millis() - t0));

  if (enviarCSV && completa) {
    Serial.println("INICIO_CSV");
    Serial.println("t_s,x_g,y_g,z_g");
    for (int i = 0; i < N_BLOQUE; i++)
      Serial.printf("%.6f,%.4f,%.4f,%.4f\n", i / fs,
                    (bufX[i] * G_POR_LSB - DESFASE_X) / SENS_X,
                    (bufY[i] * G_POR_LSB - DESFASE_Y) / SENS_Y,
                    (bufZ[i] * G_POR_LSB - DESFASE_Z) / SENS_Z);
    Serial.println("FIN_CSV");
    enviarCSV = false;
  }
}
