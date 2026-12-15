"""
ISV - Captura de datos del ESP32 a archivos para Excel

Uso (en la terminal de Windows, con el Monitor serie del Arduino IDE CERRADO):
    py capturar_isv.py            (usa COM4, el puerto del ESP32)
    py capturar_isv.py COM5       (si el ESP32 aparece en otro puerto)

Qué hace:
  - Escucha el puerto serie del ESP32 a 115200 baudios.
  - Guarda todas las líneas de resumen ("Bloque N | fs = ...") en resumen_bloques.csv,
    con columnas separadas, listo para Excel.
  - Con el programa de velocidad (ISV_velocidad_rms), guarda cada medición
    ("Medicion N | ...") en resumen_mediciones.csv: velocidad RMS de cada eje en mm/s,
    frecuencia dominante, velocidad radial y zona.
  - Cada vez que presionas el pulsador del ISV, guarda el bloque completo (8192 muestras)
    en un archivo bloque_AAAAMMDD_HHMMSS.csv.
  - Los archivos usan punto y coma (;) como separador y coma decimal, el formato de
    Excel en español: se abren con doble clic.
  - Para terminar, presiona Ctrl + C.

Requisito: pip install pyserial
"""
import csv
import re
import sys
from datetime import datetime

import serial

PUERTO_POR_DEFECTO = "COM4"   # puerto del ESP32 en este computador

PATRON = re.compile(
    r"Bloque (\d+) \| fs = ([\d.]+) Hz \| desbordes = (\d+) \| "
    r"X: ([+-][\d.]+) g, ruido ([\d.]+) mg \| Y: ([+-][\d.]+) g, ruido ([\d.]+) mg \| "
    r"Z: ([+-][\d.]+) g, ruido ([\d.]+) mg"
)


PATRON_MED = re.compile(
    r"Medicion (\d+) \| fs = ([\d.]+) Hz \| desbordes = (\d+) \| "
    r"vX = ([\d.]+) mm/s \(([\d.]+) Hz\) \| vY = ([\d.]+) mm/s \(([\d.]+) Hz\) \| "
    r"vZ = ([\d.]+) mm/s \(([\d.]+) Hz\) \| v_radial = ([\d.]+) mm/s \| zona = ([ABCD])"
)


def a_excel(valor):
    """Convierte '0.0123' en '0,0123' para Excel en español."""
    return valor.replace(".", ",")


def main():
    # Puerto por defecto: COM4. Si algún día cambia, se puede indicar al ejecutar:
    #   py capturar_isv.py COM5
    puerto = sys.argv[1] if len(sys.argv) > 1 else PUERTO_POR_DEFECTO
    print(f"Abriendo {puerto} a 115200 baudios... (Ctrl + C para terminar)")
    with serial.Serial(puerto, 115200, timeout=1) as esp, \
            open("resumen_bloques.csv", "a", newline="", encoding="utf-8-sig") as f_res:
        res = csv.writer(f_res, delimiter=";")
        if f_res.tell() == 0:
            res.writerow(["fecha_hora", "bloque", "fs_Hz", "desbordes",
                          "x_media_g", "x_ruido_mg", "y_media_g", "y_ruido_mg",
                          "z_media_g", "z_ruido_mg"])
        f_med = open("resumen_mediciones.csv", "a", newline="", encoding="utf-8-sig")
        med = csv.writer(f_med, delimiter=";")
        if f_med.tell() == 0:
            med.writerow(["fecha_hora", "medicion", "fs_Hz", "desbordes",
                          "vX_mm_s", "fX_Hz", "vY_mm_s", "fY_Hz", "vZ_mm_s", "fZ_Hz",
                          "v_radial_mm_s", "zona"])
        archivo_bloque = None
        escritor_bloque = None
        filas = 0
        while True:
            linea = esp.readline().decode("utf-8", errors="ignore").strip()
            if not linea:
                continue
            mm = PATRON_MED.search(linea)
            m = PATRON.search(linea)
            if mm:
                med.writerow([datetime.now().strftime("%Y-%m-%d %H:%M:%S")] +
                             [a_excel(v) for v in mm.groups()])
                f_med.flush()
                print(linea)
            elif m:
                res.writerow([datetime.now().strftime("%Y-%m-%d %H:%M:%S")] +
                             [a_excel(v) for v in m.groups()])
                f_res.flush()
                print(linea)
            elif linea == "INICIO_CSV":
                nombre = datetime.now().strftime("bloque_%Y%m%d_%H%M%S.csv")
                archivo_bloque = open(nombre, "w", newline="", encoding="utf-8-sig")
                escritor_bloque = csv.writer(archivo_bloque, delimiter=";")
                filas = 0
                print(f"Recibiendo bloque completo en {nombre} ...")
            elif linea == "FIN_CSV" and archivo_bloque:
                archivo_bloque.close()
                print(f"Bloque guardado ({filas} muestras).")
                archivo_bloque = None
            elif archivo_bloque:
                partes = linea.split(",")
                if partes[0] == "t_s":
                    escritor_bloque.writerow(partes)
                elif len(partes) == 4:
                    escritor_bloque.writerow([a_excel(p) for p in partes])
                    filas += 1
            else:
                print(linea)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        print("\nCaptura terminada.")
    except serial.SerialException as e:
        print(f"No se pudo abrir el puerto: {e}\n¿Está cerrado el Monitor serie del Arduino IDE?")
