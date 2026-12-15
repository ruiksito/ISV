// Configuración de la app web del ISV.
// Completa firebaseConfig con los datos de TU app web de Firebase
// (Configuración del proyecto → Tus apps → SDK setup and configuration).
export const firebaseConfig = {
  apiKey: "TU_API_KEY",
  authDomain: "TU-PROYECTO.firebaseapp.com",
  databaseURL: "https://TU-PROYECTO-default-rtdb.firebaseio.com",
  projectId: "TU-PROYECTO",
  appId: "TU_APP_ID"
};

// Máquina monitoreada (debe coincidir con MAQUINA_ID del ESP32)
export const MAQUINA_PATH = "isv/torno_skand_motor";
export const MAQUINA_NOMBRE = "Torno SKAND 330×1000T";
export const MAQUINA_PUNTO = "Motor 2 HP · lado polea";

// Motor del torno (placa): 1450 r/min a 50 Hz -> 1x = 24,2 Hz
export const RPM_MOTOR = 1450;

// Línea base del motor (mm/s, mayor eje radial). Medición del 23-11-2026, lado flecha.
// Cámbiala cuando registres una nueva línea base. null = sin línea base.
export const LINEA_BASE_MM_S = 0.764;

// Alerta por tendencia: aumento mayor al 25 % del límite B/C (0,25 × 1,8 = 0,45 mm/s)
export const ALERTA_TENDENCIA_MM_S = 0.45;

// Límites ISO 10816-1, Clase I (mm/s)
export const LIMITES = { AB: 0.71, BC: 1.8, CD: 4.5 };

// Cantidad de mediciones del historial que se cargan en vivo (la exportación descarga todo)
export const HISTORIAL_MAX = 500;
