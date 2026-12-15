/*
  ISV - Paso 2: Adquisición a 3200 Hz CON CALIBRACIÓN POR GRAVEDAD
  ESP32 DevKit (ESP-WROOM-32) + ADXL345 (GY-291) por SPI + semáforo LED + pulsador

  Cambios respecto del programa del Paso 1 (ISV_adquisicion_3200Hz):
   1. Calibración por gravedad: cada eje se corrige con su desfase y su sensibilidad,
      medidos con la prueba de las 6 posiciones (18 de noviembre de 2026, a 100 Hz):
          valor real (g) = (lectura - desfase) / sensibilidad
   2. SPI a 2 MHz (antes 5 MHz), el mínimo que pide el fabricante para 3200 Hz.
   3. El CSV usa la frecuencia de muestreo MEDIDA en el bloque (≈ 3664 Hz), no los
      3200 Hz nominales, para que el tiempo y el cálculo de frecuencias sean correctos.
   4. El pulsador se lee por flanco: una pulsación = un solo bloque CSV, aunque se
      mantenga apretado.
   5. Se informa la aceleración total |a|. Con el sensor quieto debe dar 1,00 g
      en cualquier posición: es la comprobación rápida de que la calibración está bien.

  Conexiones (iguales a los programas anteriores):
   ADXL345 VCC -> 3V3    GND -> GND    CS -> GPIO5    SDO -> GPIO19
   ADXL345 SDA -> GPIO23 SCL -> GPIO18 INT1 -> GPIO4
   LED verde -> GPIO25, amarillo -> GPIO26, rojo -> GPIO27 (con resistencia a GND)
   Pulsador -> GPIO32 y GND (conectado en diagonal)

  Monitor serie, Serial Plotter y Python: 115200 baudios.
*/

#include <SPI.h>

// ---------- Pines ----------
const int PIN_CS = 5, PIN_SCK = 18, PIN_MISO = 19, PIN_MOSI = 23, PIN_INT1 = 4;
const int LED_VERDE = 25, LED_AMAR = 26, LED_ROJO = 27, PIN_BOTON = 32;

// ---------- Registros del ADXL345 ----------
const uint8_t REG_DEVID       = 0x00;
const uint8_t REG_BW_RATE     = 0x2C;
const uint8_t REG_POWER_CTL   = 0x2D;
const uint8_t REG_INT_ENABLE  = 0x2E;
const uint8_t REG_INT_MAP     = 0x2F;
const uint8_t REG_INT_SOURCE  = 0x30;
const uint8_t REG_DATA_FORMAT = 0x31;
const uint8_t REG_DATAX0      = 0x32;
const uint8_t REG_FIFO_CTL    = 0x38;
const uint8_t REG_FIFO_STATUS = 0x39;

// ---------- Parámetros de adquisición ----------
const int   N_BLOQUE   = 8192;      // muestras por eje y bloque (≈ 2,2 s a 3664 Hz)
const int   WATERMARK  = 16;        // aviso por INT1 cada 16 muestras en la FIFO
const float G_POR_LSB  = 0.0039;    // 3,9 mg/LSB nominal (resolución completa)

// ---------- CALIBRACIÓN POR GRAVEDAD (prueba de las 6 posiciones) ----------
// desfase = (lectura hacia arriba + lectura hacia abajo) / 2      [g]
// sensibilidad = (lectura hacia arriba - lectura hacia abajo) / 2 [adimensional]
//            arriba     abajo
//   X:      +1,360 g   -1,154 g   ->  desfase +0,103 g   sensibilidad 1,257
//   Y:      +0,769 g   -1,680 g   ->  desfase -0,456 g   sensibilidad 1,225
//   Z:      +6,432 g   +4,338 g   ->  desfase +5,385 g   sensibilidad 1,047
const float DESFASE_X = 0.103,  SENS_X = 1.257;
const float DESFASE_Y = -0.456, SENS_Y = 1.225;
const float DESFASE_Z = 5.385,  SENS_Z = 1.047;

// true = sin calibrar (para repetir la prueba de las 6 posiciones a 3200 Hz)
const bool MOSTRAR_SIN_CALIBRAR = false;

// SPI a 2 MHz, modo 3
SPISettings ajustesSPI(2000000, MSBFIRST, SPI_MODE3);

// Memoria para un bloque (3 ejes x 8192 x 2 bytes = 48 KB), datos crudos del sensor
int16_t bufX[N_BLOQUE], bufY[N_BLOQUE], bufZ[N_BLOQUE];

uint32_t bloquesTotales = 0, bloquesConDesborde = 0;
bool enviarCSV = false;
bool botonAntes = false;

// ---------- Conversión de lectura cruda a g calibrados ----------
inline float aG(int16_t crudo, float desfase, float sens) {
  float g = crudo * G_POR_LSB;
  if (MOSTRAR_SIN_CALIBRAR) return g;
  return (g - desfase) / sens;
}
inline float gX(int16_t c) { return aG(c, DESFASE_X, SENS_X); }
inline float gY(int16_t c) { return aG(c, DESFASE_Y, SENS_Y); }
inline float gZ(int16_t c) { return aG(c, DESFASE_Z, SENS_Z); }

// ---------- Comunicación con el sensor ----------
void escribirRegistro(uint8_t reg, uint8_t valor) {
  SPI.beginTransaction(ajustesSPI);
  digitalWrite(PIN_CS, LOW);
  SPI.transfer(reg & 0x3F);
  SPI.transfer(valor);
  digitalWrite(PIN_CS, HIGH);
  SPI.endTransaction();
}

uint8_t leerRegistro(uint8_t reg) {
  SPI.beginTransaction(ajustesSPI);
  digitalWrite(PIN_CS, LOW);
  SPI.transfer(0x80 | (reg & 0x3F));
  uint8_t v = SPI.transfer(0x00);
  digitalWrite(PIN_CS, HIGH);
  SPI.endTransaction();
  return v;
}

// Lee una muestra (X, Y, Z) de la FIFO. Cada lectura de 6 bytes saca una muestra de la FIFO.
inline void leerMuestra(int16_t &x, int16_t &y, int16_t &z) {
  uint8_t b[6];
  SPI.beginTransaction(ajustesSPI);
  digitalWrite(PIN_CS, LOW);
  SPI.transfer(0xC0 | REG_DATAX0);            // lectura de varios bytes
  for (int i = 0; i < 6; i++) b[i] = SPI.transfer(0x00);
  digitalWrite(PIN_CS, HIGH);
  SPI.endTransaction();
  x = (int16_t)((b[1] << 8) | b[0]);
  y = (int16_t)((b[3] << 8) | b[2]);
  z = (int16_t)((b[5] << 8) | b[4]);
  delayMicroseconds(5);                        // pausa mínima entre lecturas de la FIFO (hoja de datos)
}

// Descarta lo que haya en la FIFO y limpia la marca de desborde
void vaciarFIFO() {
  int16_t x, y, z;
  for (int i = 0; i < 40; i++) {
    if ((leerRegistro(REG_FIFO_STATUS) & 0x3F) == 0) break;
    leerMuestra(x, y, z);
  }
  leerRegistro(REG_INT_SOURCE);
}

// Revisa el pulsador: solo cuenta el momento en que se aprieta (flanco)
void revisarBoton() {
  bool apretado = (digitalRead(PIN_BOTON) == LOW);
  if (apretado && !botonAntes) enviarCSV = true;
  botonAntes = apretado;
}

// ---------- Adquisición de un bloque ----------
// Devuelve false si INT1 no responde (problema de conexión en D4)
bool adquirirBloque(uint32_t &desbordes, float &fsMedida) {
  desbordes = 0;
  int n = 0;
  int nPrimerLote = 0;
  uint32_t tPrimero = 0, tUltimo = 0;
  uint32_t tEspera = millis();

  vaciarFIFO();

  while (n < N_BLOQUE) {
    if (digitalRead(PIN_INT1) == HIGH) {          // la FIFO alcanzó el watermark
      uint32_t ahora = micros();
      uint8_t fuente = leerRegistro(REG_INT_SOURCE);
      if (fuente & 0x01) desbordes++;               // bit Overrun: se perdieron muestras
      int disponibles = leerRegistro(REG_FIFO_STATUS) & 0x3F;
      int leidas = 0;
      for (int k = 0; k < disponibles && n < N_BLOQUE; k++) {
        leerMuestra(bufX[n], bufY[n], bufZ[n]);
        n++; leidas++;
      }
      if (tPrimero == 0) { tPrimero = ahora; nPrimerLote = leidas; }
      tUltimo = ahora;
      tEspera = millis();
      revisarBoton();
    } else if (millis() - tEspera > 200) {
      return false;                                 // 200 ms sin aviso de INT1
    }
  }
  // Frecuencia real: muestras leídas entre el primer y el último aviso / tiempo transcurrido
  fsMedida = (tUltimo > tPrimero) ? (float)(n - nPrimerLote) * 1e6 / (float)(tUltimo - tPrimero) : 0;
  return true;
}

// Promedio y desviación estándar (ruido) de un eje, ya calibrado
void estadistica(const int16_t *buf, float (*conv)(int16_t), float &mediaG, float &ruidoMg) {
  double s = 0, s2 = 0;
  for (int i = 0; i < N_BLOQUE; i++) { double v = conv(buf[i]); s += v; s2 += v * v; }
  double m = s / N_BLOQUE;
  mediaG = m;
  ruidoMg = sqrt(max(0.0, s2 / N_BLOQUE - m * m)) * 1000.0;
}

void apagarLeds() { digitalWrite(LED_VERDE, LOW); digitalWrite(LED_AMAR, LOW); digitalWrite(LED_ROJO, LOW); }

void errorFatal(const char *mensaje) {
  Serial.println(mensaje);
  while (true) { digitalWrite(LED_ROJO, !digitalRead(LED_ROJO)); delay(250); }
}

// ---------- Programa ----------
void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println();
  Serial.println("=== ISV: adquisicion a 3200 Hz con FIFO y calibracion por gravedad ===");

  pinMode(LED_VERDE, OUTPUT); pinMode(LED_AMAR, OUTPUT); pinMode(LED_ROJO, OUTPUT);
  pinMode(PIN_BOTON, INPUT_PULLUP);
  pinMode(PIN_INT1, INPUT);
  pinMode(PIN_CS, OUTPUT); digitalWrite(PIN_CS, HIGH);

  SPI.begin(PIN_SCK, PIN_MISO, PIN_MOSI, PIN_CS);
  delay(10);

  uint8_t id = leerRegistro(REG_DEVID);
  Serial.printf("DEVID leido: 0x%02X\n", id);
  if (id != 0xE5) errorFatal("ERROR: el ADXL345 no responde. Revisa las conexiones SPI.");

  // Configuración del sensor
  escribirRegistro(REG_POWER_CTL, 0x00);                // modo espera mientras se configura
  escribirRegistro(REG_DATA_FORMAT, 0x0B);              // SPI 4 hilos, INT activa en alto, resolución completa, ±16 g
  escribirRegistro(REG_BW_RATE, 0x0F);                  // 3200 Hz
  escribirRegistro(REG_FIFO_CTL, 0x80 | WATERMARK);     // FIFO modo continuo (stream), watermark 16
  escribirRegistro(REG_INT_MAP, 0x00);                  // todas las interrupciones hacia INT1
  escribirRegistro(REG_INT_ENABLE, 0x03);               // habilitar Watermark (bit 1) y Overrun (bit 0)
  escribirRegistro(REG_POWER_CTL, 0x08);                // modo medición
  delay(20);

  Serial.println("Sensor configurado: 3200 Hz nominal, +/-16 g, FIFO stream, watermark 16, SPI 2 MHz.");
  if (MOSTRAR_SIN_CALIBRAR) Serial.println("ATENCION: valores SIN calibrar (MOSTRAR_SIN_CALIBRAR = true).");
  else Serial.printf("Calibracion: X (%.3f g, %.3f)  Y (%.3f g, %.3f)  Z (%.3f g, %.3f)\n",
                     DESFASE_X, SENS_X, DESFASE_Y, SENS_Y, DESFASE_Z, SENS_Z);
  Serial.println("Con el sensor quieto, |a| debe dar 1,00 g en cualquier posicion.");
  Serial.println("Presiona el pulsador una vez para recibir el bloque siguiente en CSV.");
  Serial.println();
}

void loop() {
  revisarBoton();

  uint32_t desbordes; float fsMedida;
  apagarLeds();
  if (!adquirirBloque(desbordes, fsMedida))
    errorFatal("ERROR: INT1 no avisa. Revisa el cable INT1 -> D4.");

  bloquesTotales++;
  if (desbordes > 0) bloquesConDesborde++;

  float mx, rx, my, ry, mz, rz;
  estadistica(bufX, gX, mx, rx);
  estadistica(bufY, gY, my, ry);
  estadistica(bufZ, gZ, mz, rz);
  float total = sqrt(mx * mx + my * my + mz * mz);

  digitalWrite(desbordes == 0 ? LED_VERDE : LED_ROJO, HIGH);

  // Misma línea que el Paso 1, para que capturar_isv.py la siga reconociendo
  Serial.printf("Bloque %lu | fs = %.1f Hz | desbordes = %lu | ", bloquesTotales, fsMedida, desbordes);
  Serial.printf("X: %+.3f g, ruido %.1f mg | Y: %+.3f g, ruido %.1f mg | Z: %+.3f g, ruido %.1f mg\n",
                mx, rx, my, ry, mz, rz);
  Serial.printf("   |a| total = %.3f g | Bloques sin desborde: %lu de %lu\n",
                total, bloquesTotales - bloquesConDesborde, bloquesTotales);

  if (enviarCSV) {
    digitalWrite(LED_AMAR, HIGH);
    float fsCSV = (fsMedida > 0) ? fsMedida : 3200.0;
    Serial.println("INICIO_CSV");
    Serial.println("t_s,x_g,y_g,z_g");
    for (int i = 0; i < N_BLOQUE; i++) {
      Serial.printf("%.6f,%.4f,%.4f,%.4f\n", i / fsCSV, gX(bufX[i]), gY(bufY[i]), gZ(bufZ[i]));
    }
    Serial.println("FIN_CSV");
    enviarCSV = false;
  }
}
