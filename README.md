# ISV · Indicador de Severidad Vibratoria

Prototipo de bajo costo que mide la vibración del motor de un torno, la clasifica según la norma **ISO 10816-1** y la muestra en vivo en una aplicación web.

El ISV usa un **ESP32 DevKit** y un acelerómetro **ADXL345 (GY-291)**. El ESP32 calcula la velocidad de vibración (mm/s RMS, 10–1000 Hz), enciende un semáforo LED y envía los resultados a **Firebase Realtime Database**. La app web los lee y los muestra en gráficos que se actualizan solos.

> Proyecto de título · Ingeniería en Mecatrónica · INACAP Valdivia, 2026
> Autores: Álvaro García Segura y Sebastián Garrios Garrios

---

## Contenido

1. [Cómo funciona](#cómo-funciona)
2. [Hardware y conexiones](#hardware-y-conexiones)
3. [Procesamiento de la señal](#procesamiento-de-la-señal)
4. [Calibración del sensor](#calibración-del-sensor)
5. [Datos en Firebase](#datos-en-firebase)
6. [Aplicación web](#aplicación-web)
7. [Puesta en marcha](#puesta-en-marcha)
8. [Estructura del repositorio](#estructura-del-repositorio)
9. [Seguridad](#seguridad)
10. [Limitaciones](#limitaciones)

---

## Cómo funciona

```mermaid
flowchart LR
    A["ADXL345<br/>aceleración X, Y, Z<br/>≈ 3650 muestras/s"] -- SPI 2 MHz --> B["ESP32<br/>calibración + FFT<br/>velocidad RMS 10–1000 Hz"]
    B --> C["Semáforo LED<br/>zona ISO A/B, C o D"]
    B -- "Wi-Fi · HTTPS cada ≈ 3 s" --> D[("Firebase<br/>Realtime Database")]
    D -- "tiempo real" --> E["App web<br/>semáforo, tendencia,<br/>espectro, historial"]
    B -- "USB" --> F["capturar_isv.py<br/>archivos CSV"]
```

1. El **ADXL345** mide la aceleración en tres ejes. Las muestras se acumulan en su memoria interna (FIFO) y el ESP32 las lee por SPI cada vez que hay 16 listas.
2. El **ESP32** junta bloques de 8192 muestras (≈ 2,2 s), corrige cada eje con su calibración y calcula la **velocidad RMS** en la banda de 10 a 1000 Hz con una FFT.
3. Con el mayor de los ejes radiales clasifica la vibración en la **zona ISO** (A, B, C o D) y **enciende el LED** correspondiente.
4. Después de cada bloque envía el valor en vivo a **Firebase**. Cada 4 bloques guarda una **medición completa** en el historial, junto con su espectro.
5. La **app web** recibe los cambios al instante y actualiza el semáforo y los gráficos, sin recargar la página.

---

## Hardware y conexiones

| Componente | Detalle |
|---|---|
| Microcontrolador | ESP32 DevKit (ESP-WROOM-32) |
| Acelerómetro | ADXL345, módulo GY-291, ±16 g, resolución completa (3,9 mg/LSB) |
| Semáforo | LED verde, amarillo y rojo, con resistencias de 330 Ω |
| Pulsador | Guarda un bloque de señal cruda en CSV (por USB) |
| Montaje | Imán de neodimio con hilo, sobre el motor del torno |
| Alimentación | USB del computador o cargador de 5 V |

![Circuito completo del prototipo](imagenes/circuito_completo.png)

| ADXL345 | ESP32 | | Otros | ESP32 |
|---|---|---|---|---|
| VCC | 3V3 | | LED verde (+330 Ω) | GPIO25 |
| GND | GND | | LED amarillo (+330 Ω) | GPIO26 |
| CS | GPIO5 | | LED rojo (+330 Ω) | GPIO27 |
| SDO | GPIO19 (MISO) | | Pulsador (a GND) | GPIO32 (pull-up interno) |
| SDA | GPIO23 (MOSI) | | | |
| SCL | GPIO18 (SCK) | | | |
| INT1 | GPIO4 | | | |

### Qué indica el semáforo

| LED | Significado |
|---|---|
| Verde | Zona A o B: vibración aceptable |
| Amarillo | Zona C: vibración insatisfactoria, planificar revisión |
| Rojo | Zona D: vibración que puede causar daño |
| Amarillo + rojo | Medición no válida (se perdieron muestras) |
| Rojo parpadeando | Error: el ESP32 no encuentra el sensor |

---

## Procesamiento de la señal

| Paso | Qué se hace | Valor |
|---|---|---|
| Adquisición | ADXL345 por SPI, modo 3, FIFO en modo stream con aviso por INT1 | 2 MHz, aviso cada 16 muestras |
| Muestreo | Frecuencia nominal 3200 Hz; se usa la **medida** en cada bloque | ≈ 3650–3664 Hz |
| Bloque | Muestras por eje | 8192 (≈ 2,2 s) |
| Calibración | `valor (g) = (lectura − desfase) / sensibilidad` | ver tabla de calibración |
| Ventana | Hann, para reducir la fuga espectral | — |
| FFT | Radix-2 de señal real, con la mitad de la memoria | 8192 puntos |
| Integración | Aceleración → velocidad, dividiendo cada línea por 2πf | — |
| Banda | La misma del vibrómetro de referencia y de la norma | 10–1000 Hz |
| RMS | Teorema de Parseval sobre el espectro | mm/s RMS |
| Ruido propio | Se resta en cuadratura el ruido medido con el sensor quieto | X 0,149 · Y 0,150 · Z 0,255 mm/s |
| Promedio | Promedio móvil de los últimos 4 bloques | ≈ 9 s de señal |
| Clasificación | Mayor eje **radial** (el eje axial X no se usa para clasificar) | ISO 10816-1, Clase I |

**Límites ISO 10816-1, Clase I** (máquinas pequeñas, hasta 15 kW; el motor del torno es de 1,5 kW):

| Zona | Velocidad RMS | Interpretación |
|---|---|---|
| A | < 0,71 mm/s | Máquina nueva o recién reparada |
| B | 0,71 – 1,8 mm/s | Aceptable para operar sin límite de tiempo |
| C | 1,8 – 4,5 mm/s | Insatisfactoria; operar por tiempo limitado |
| D | > 4,5 mm/s | Puede causar daño |

Además de la zona, la app avisa cuando la vibración sube más de **0,45 mm/s** sobre la **línea base** del motor (0,764 mm/s, medida el 23-11-2026). Ese valor es el 25 % del límite B/C.

**Motor medido:** 2 HP (1,5 kW), 1450 r/min, por lo que la frecuencia de giro (1x) es 24,2 Hz.

---

## Calibración del sensor

La calibración es **estática por gravedad** (prueba de las 6 posiciones, 18-11-2026). Cada eje se pone una vez hacia arriba (+1 g) y una vez hacia abajo (−1 g):

- `desfase = (lectura arriba + lectura abajo) / 2`
- `sensibilidad = (lectura arriba − lectura abajo) / 2`

| Eje | Lectura a +1 g | Lectura a −1 g | Desfase (g) | Sensibilidad |
|---|---|---|---|---|
| X | +1,360 | −1,154 | +0,103 | 1,257 |
| Y | +0,769 | −1,680 | −0,456 | 1,225 |
| Z | +6,432 | +4,338 | +5,385 | 1,047 |

Después de calibrar, el sensor quieto marca una aceleración total |a| de 1,000 a 1,002 g a 100 Hz, y de 0,996 a 0,998 g a 3200 Hz.

Para repetir la calibración, usa el programa `ISV_adquisicion_3200Hz_calibrado` con `MOSTRAR_SIN_CALIBRAR = true` y copia los nuevos valores en las constantes `DESFASE_*` y `SENS_*` de ambos programas.

---

## Datos en Firebase

El ESP32 escribe en **Realtime Database** con peticiones HTTPS (API REST) y una conexión que se mantiene abierta. Inicia sesión con un usuario de **Authentication** (correo y contraseña) y renueva su token solo.

```
isv/
└── torno_skand_motor/          ← MAQUINA_ID en el ESP32 = MAQUINA_PATH en la app
    ├── vivo                    promedio móvil de 4 bloques, cada ≈ 3 s
    ├── ultima                  última medición completa
    ├── espectro                {f0, df, x[99], y[99], z[99]}: mm/s RMS por banda de 10 Hz
    └── mediciones/
        └── <hora en ms>        historial (una medición completa cada ≈ 9–12 s)
```

Campos de cada medición (`vivo`, `ultima` y `mediciones/...`):

| Campo | Significado | Unidad |
|---|---|---|
| `t` | Hora de la medición (Unix) | ms |
| `fecha` | Hora legible, zona horaria de Chile | texto |
| `n` | Número de medición desde el encendido | — |
| `fs_Hz` | Frecuencia de muestreo medida | Hz |
| `desbordes` | Veces que se llenó la FIFO (debe ser 0) | — |
| `vX`, `vY`, `vZ` | Velocidad RMS de cada eje, 10–1000 Hz | mm/s |
| `fX`, `fY`, `fZ` | Frecuencia de la mayor componente de cada eje | Hz |
| `v_radial` | Mayor velocidad de los ejes radiales | mm/s |
| `zona` | Zona ISO 10816-1 | A, B, C o D |
| `valida` | `false` si se perdieron muestras | — |
| `eje_axial` | Eje paralelo al eje del motor | X, Y o Z |

Si se corta el Wi-Fi, el ESP32 sigue midiendo y encendiendo el LED. Las mediciones completas quedan en una cola (hasta 30) y se envían con su hora original cuando vuelve la conexión.

---

## Aplicación web

Página estática (HTML, CSS y JavaScript, sin servidor propio). Usa **Firebase JS SDK 11** y **Chart.js 4**, cargados desde CDN.

| Sección | Qué muestra |
|---|---|
| Semáforo ISV | Velocidad radial, zona ISO, acción recomendada y posición en la escala 0–6 mm/s |
| Velocidad por eje | X, Y y Z con su frecuencia dominante (el eje axial aparece atenuado) |
| Tendencia vs línea base | Diferencia con la línea base y alerta si supera +0,45 mm/s |
| Enlace y adquisición | Hace cuánto llegó el último dato, frecuencia de muestreo y desbordes |
| Gráfico de tendencia | Historial con las zonas ISO de fondo. Rangos: Sesión, 1 h, 24 h y Todo |
| Espectro | Velocidad por bandas de 10 Hz, con marcas en 1x, 2x y 3x del giro y en 100 Hz |
| Frecuencia dominante | Frecuencia principal de cada eje en el tiempo |
| Tabla | Últimas 12 mediciones completas |
| Exportar CSV | Historial completo, separado por `;` y con coma decimal (Excel en español) |

Para que sea rápida, la app escucha solo los cambios. Carga las últimas 500 mediciones una vez y después recibe solo las nuevas. Los gráficos se dibujan sin animaciones, como máximo una vez por cuadro.

**Modo demostración:** agrega `?demo=1` a la dirección (o usa el botón de la pantalla de acceso) para ver la app con datos simulados, sin Firebase y sin iniciar sesión. Funciona aunque `js/firebase-config.js` tenga los valores de ejemplo. Aparece un aviso para no confundirlos con mediciones reales.

---

## Puesta en marcha

### 1. Firebase

1. Crea un proyecto en [Firebase](https://console.firebase.google.com) y agrega una **app web**. Copia su `firebaseConfig`.
2. Crea una **Realtime Database** (no Firestore).
3. En **Authentication → Método de acceso**, activa **Correo electrónico/contraseña** y crea dos usuarios: uno para el ESP32 y otro para ver la app.
4. Pega estas reglas en **Realtime Database → Reglas** (ver también [Seguridad](#seguridad)):

```json
{
  "rules": {
    "isv": {
      ".read": "auth != null",
      ".write": "auth != null"
    }
  }
}
```

### 2. Firmware del ESP32

1. Instala el [Arduino IDE](https://www.arduino.cc/en/software) y el paquete de placas **esp32 de Espressif** (Herramientas → Placa → Gestor de placas).
2. Abre `firmware/ISV_firebase_v2/ISV_firebase_v2.ino` y completa los datos de conexión:

```cpp
const char *WIFI_SSID    = "NOMBRE_DE_TU_RED";          // red de 2,4 GHz
const char *WIFI_PASS    = "CLAVE_DE_TU_RED";
const char *API_KEY      = "TU_API_KEY_DE_FIREBASE";    // apiKey de firebaseConfig
const char *DATABASE_URL = "https://TU-PROYECTO-default-rtdb.firebaseio.com";  // sin "/" final
const char *USER_EMAIL   = "correo_del_esp32@ejemplo.cl";
const char *USER_PASS    = "CLAVE_DEL_USUARIO_ESP32";
const char *MAQUINA_ID   = "torno_skand_motor";
```

3. Placa: **ESP32 Dev Module**. Sube el programa y abre el Monitor serie a **115200 baudios**. Deberías ver `DEVID leido: 0xE5`, la conexión Wi-Fi y una línea `Medicion N | ...` cada ≈ 10 s.

> El ESP32 solo usa redes de **2,4 GHz**. El nombre de la red debe ser exacto, con mayúsculas y espacios. Si no conecta, prueba con `firmware/ISV_prueba_wifi`, que muestra las redes visibles y el motivo de la desconexión.

### 3. App web

La app usa módulos de JavaScript, así que **no funciona abriendo `index.html` con doble clic**. Tiene que servirse desde una dirección web:

- **GitHub Pages:** Settings → Pages → rama `main`, carpeta `/ (root)`. Queda en `https://<usuario>.github.io/<repositorio>/`. En repositorios privados requiere plan pagado.
- **Firebase Hosting:** gratis en el plan Spark (`firebase init hosting` y `firebase deploy`).
- **En el PC:** extensión *Live Server* de VS Code.

Antes de usarla:

1. Edita `js/firebase-config.js` con el `firebaseConfig` de tu proyecto (viene con valores de ejemplo) y revisa `MAQUINA_PATH`, `RPM_MOTOR` y `LINEA_BASE_MM_S`. Si publicas la app con GitHub Pages, la configuración queda visible en la página: publícala desde un repositorio propio y no desde la copia que entregas.
2. En Firebase, ve a **Authentication → Configuración → Dominios autorizados** y agrega el dominio donde publicaste la app (por ejemplo `usuario.github.io`).

### 4. Captura a CSV (opcional)

`herramientas/capturar_isv.py` guarda lo que el ESP32 envía por USB en archivos CSV listos para Excel:

```bash
pip install pyserial
py capturar_isv.py COM4      # tu puerto COM; cierra antes el Monitor serie del Arduino IDE
```

- Cada línea `Medicion N | ...` queda en `resumen_mediciones.csv`.
- Cada vez que presionas el pulsador, el bloque completo de señal cruda (8192 muestras por eje) queda en `bloque_AAAAMMDD_HHMMSS.csv`.

---

## Estructura del repositorio

```
.
├── index.html                       app web
├── css/styles.css
├── js/
│   ├── app.js                       Firebase, gráficos, semáforo, tabla y exportación
│   └── firebase-config.js           proyecto Firebase, máquina, línea base y límites ISO
├── firmware/
│   ├── ISV_firebase_v2/             programa principal: medición + LED + Firebase
│   ├── ISV_adquisicion_3200Hz_calibrado/   señal cruda calibrada (prueba de calibración y golpe)
│   └── ISV_prueba_wifi/             diagnóstico de la conexión Wi-Fi
├── herramientas/
│   └── capturar_isv.py              captura por USB a CSV
└── imagenes/
    └── circuito_completo.png
```

---

## Seguridad

Este repositorio **no contiene datos de acceso**. Todos los valores de conexión son de ejemplo (`TU_...`, `NOMBRE_DE_TU_RED`, `CLAVE_...`) y hay que reemplazarlos en una copia local:

| Archivo | Qué completar |
|---|---|
| `firmware/ISV_firebase_v2/ISV_firebase_v2.ino` | Red Wi-Fi, apiKey, URL de la base de datos y usuario del ESP32 |
| `firmware/ISV_prueba_wifi/ISV_prueba_wifi.ino` | Red Wi-Fi |
| `js/firebase-config.js` | `firebaseConfig` de la app web de Firebase |

Recomendaciones:

- No hagas *commit* de los archivos con tus datos reales. El `.gitignore` ya excluye archivos de claves (`*firebase-adminsdk*.json`, `secretos.h`, `.env`) y los CSV de mediciones.
- Lo que protege los datos en Firebase son las **reglas** y los **usuarios**. Con la regla `auth != null`, cualquier usuario con sesión puede leer y escribir. Para cerrarlo más:
  - en **Authentication → Configuración → Acciones del usuario**, desactiva la creación de cuentas desde la app, para que solo existan los usuarios que tú creas;
  - o limita la escritura al usuario del ESP32 con su UID: `".write": "auth.uid === 'UID_DEL_ESP32'"`.
- El ESP32 usa `setInsecure()` (no verifica el certificado del servidor). Es aceptable en un prototipo; en una versión final conviene cargar el certificado raíz de Google.

---

## Limitaciones

- Se mide **solo en el motor** del torno, con el torno en vacío.
- El montaje usa un **separador de plástico** entre el imán y el sensor. Eso baja la frecuencia de resonancia del montaje y puede alterar las componentes altas. Se recomienda un montaje metálico rígido según **ISO 5348**.
- El ADXL345 tiene un ruido propio de ≈ 0,15–0,26 mm/s, aceptable para clasificar zonas en máquinas Clase I, pero alto para detectar vibraciones muy pequeñas.
- La resolución en frecuencia es de ≈ 0,45 Hz por línea (≈ 3650 Hz / 8192). El espectro se envía a la app en bandas de 10 Hz.
- Para enviar datos a la app necesita Wi-Fi de 2,4 GHz. Sin conexión mide y enciende el LED, pero deja en espera como máximo 30 mediciones.
- Los resultados se validaron con un vibrómetro **Adash A4900 Vibrio** (velocidad RMS 10–1000 Hz); la comparación completa está en el informe del proyecto.

---

## Licencia

Proyecto académico. Puedes usar y adaptar el código citando a los autores.
