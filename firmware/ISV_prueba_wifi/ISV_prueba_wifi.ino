/*
  ISV - Prueba de Wi-Fi
  1. Busca las redes Wi-Fi cercanas y muestra su nombre, señal, canal y tipo de seguridad.
  2. Intenta conectarse a la red configurada y explica la razón si no lo logra.
  Monitor serie: 115200 baudios.
*/
#include <WiFi.h>

const char *WIFI_SSID = "NOMBRE_DE_TU_RED";   // igual que en el programa del ISV
const char *WIFI_PASS = "CLAVE_DE_TU_RED";

const char *seguridad(wifi_auth_mode_t m) {
  switch (m) {
    case WIFI_AUTH_OPEN: return "abierta";
    case WIFI_AUTH_WEP: return "WEP";
    case WIFI_AUTH_WPA_PSK: return "WPA";
    case WIFI_AUTH_WPA2_PSK: return "WPA2";
    case WIFI_AUTH_WPA_WPA2_PSK: return "WPA/WPA2";
    case WIFI_AUTH_WPA2_ENTERPRISE: return "WPA2-Enterprise (usuario y clave)";
    case WIFI_AUTH_WPA3_PSK: return "WPA3";
    case WIFI_AUTH_WPA2_WPA3_PSK: return "WPA2/WPA3";
    default: return "otra";
  }
}

const char *explicarRazon(int r) {
  switch (r) {
    case 201: return "no encuentra la red (nombre distinto, red apagada o en 5 GHz)";
    case 15:  return "clave incorrecta (falla el saludo de 4 pasos)";
    case 202: return "autenticacion rechazada (clave o tipo de seguridad)";
    case 203: return "la red rechazo la asociacion (limite de equipos o filtro)";
    case 2:   return "la autenticacion expiro";
    case 204: return "falla el saludo de seguridad (revisa la clave o usa WPA2)";
    default:  return "otra razon";
  }
}

void alDesconectar(WiFiEvent_t evento, WiFiEventInfo_t info) {
  int r = info.wifi_sta_disconnected.reason;
  Serial.printf("   Desconectado. Razon %d: %s\n", r, explicarRazon(r));
}

void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\n=== ISV: prueba de Wi-Fi ===");
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  delay(100);

  Serial.println("Buscando redes...");
  int n = WiFi.scanNetworks();
  bool vista = false;
  for (int i = 0; i < n; i++) {
    bool esLaMia = (WiFi.SSID(i) == String(WIFI_SSID));
    if (esLaMia) vista = true;
    Serial.printf("%2d) [%s]  senal %d dBm  canal %d  %s%s\n", i + 1, WiFi.SSID(i).c_str(), WiFi.RSSI(i),
                  WiFi.channel(i), seguridad(WiFi.encryptionType(i)), esLaMia ? "   <-- ESTA ES LA CONFIGURADA" : "");
  }
  Serial.printf("Red configurada: [%s]\n", WIFI_SSID);
  if (!vista) Serial.println("ATENCION: el ESP32 NO ve la red configurada. Revisa el nombre exacto y que este en 2,4 GHz.");

  WiFi.onEvent(alDesconectar, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  Serial.println("Intentando conectar (20 s)...");
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) delay(500);
  if (WiFi.status() == WL_CONNECTED)
    Serial.printf("CONECTADO. IP %s, senal %d dBm\n", WiFi.localIP().toString().c_str(), WiFi.RSSI());
  else
    Serial.printf("NO CONECTADO (estado %d).\n", WiFi.status());
}

void loop() {}
