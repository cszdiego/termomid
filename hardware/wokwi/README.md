# Nodo IIoT piloto TMID-W01 (ESP32 en Wokwi)

Hardware **simulado** que representa un nodo de campo de TermoMID instalado en el campus
(colonia "Campus Anáhuac (nodo piloto)" en el centro de mando).

| Componente | Variable física | Pin ESP32 |
|---|---|---|
| DHT22 | Temperatura del aire y humedad relativa | GPIO 15 |
| DS18B20 (+ resistencia 4.7 kΩ) | Temperatura de globo negro (radiación) | GPIO 4 |
| Fotorresistencia (módulo) | Nivel de luz solar | GPIO 34 (analógico) |
| OLED SSD1306 (I2C) | Pantalla local | SDA 21 · SCL 22 |
| LEDs verde/amarillo/naranja/rojo | Semáforo de riesgo local | GPIO 25/26/27/14 |
| Zumbador | Aviso sonoro en rojo | GPIO 13 |

## Qué hace

1. Cada 5 s lee los tres sensores.
2. Calcula el índice de calor **en el borde** (fórmula de Rothfusz, igual que el servidor) y
   enciende el LED del nivel aunque no haya internet.
3. Manda la telemetría en JSON por **HTTPS** a `https://termomid.onrender.com/api/lecturas`.
4. **Zero Trust en ambos sentidos:** el nodo verifica el certificado del servidor
   (autoridades raíz de Google Trust Services y Let's Encrypt) y el servidor verifica al nodo
   con su **llave única** (encabezado `X-Sensor-Key`).

La llave **no está en el código** porque el proyecto es público. Se *aprovisiona* al arrancar:
se pega en el Monitor Serie (64 caracteres) y se presiona Enter. Sin llave, el nodo trabaja en
modo local (OLED y semáforo) y el servidor lo rechazaría con 401.

## Cómo crear el proyecto en Wokwi

1. En https://wokwi.com → **New Project → ESP32**.
2. Reemplaza el contenido de `sketch.ino` y `diagram.json` por los de esta carpeta.
3. Pestaña **Library Manager** (o archivo `libraries.txt`): agrega las librerías listadas.
4. **Save** y **Share** para obtener el enlace público.
5. ▶ Iniciar la simulación, pegar la llave en el Monitor Serie y Enter.

## Demostración

- Mover el control de temperatura del DHT22 a ~38 °C y la humedad a ~55 %: el índice pasa a
  **rojo** en el nodo (LED + zumbador) y en el centro de mando la colonia del campus cambia de color
  y el modelo propone una alerta.
- Subir la temperatura de golpe (por ejemplo de 30 a 55 °C): el servidor lo detecta como
  **salto imposible** (sensor manipulado). Tres lecturas así disparan la regla SIEM **R2** y el
  playbook SOAR pone el nodo en cuarentena.
