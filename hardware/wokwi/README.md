# Nodo IIoT piloto TMID-W01 (ESP32 en Wokwi)

**Simulación en línea:** https://wokwi.com/projects/482263042519823361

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
3. Publica la lectura por **MQTT** (protocolo estándar del IoT industrial) en el broker
   `broker.hivemq.com`, tema `termomid-anahuac/v1/TMID-W01/telemetria`. La nube de TermoMID está
   suscrita y responde en `.../ack`; la pantalla OLED muestra esa respuesta (por ejemplo `OK IC 51.6`).
   Es el mismo camino de los datos LoRaWAN en producción: gateway → Network Server → MQTT → nube.
4. **Zero Trust en un canal no confiable:** el nodo **nunca envía su llave**. Firma cada mensaje con
   **HMAC-SHA256** (como el MIC de LoRaWAN) e incluye la hora real (NTP). La nube rechaza mensajes con
   firma inválida, viejos (más de 5 min) o repetidos (*replay*) y los registra en la bitácora (regla R1).

Formato del mensaje: `{"temperatura":..,"humedad":..,"globo_negro":..,"ic_borde":..,"ts":..}|<firma HMAC hex>`

La llave **no está en el código** porque el proyecto es público. Se *aprovisiona* al arrancar:
se pega en el Monitor Serie (64 caracteres) y se presiona Enter. Sin llave, el nodo trabaja en
modo local (OLED y semáforo).

> Nota de diseño: primero se probó HTTPS directo a la API, pero la negociación TLS desde el chip
> simulado de Wokwi hacia el borde de Cloudflare/Render era inestable. MQTT con mensajes firmados es
> el patrón real de IIoT y fue estable. En producción se usaría MQTT sobre TLS (puerto 8883) con
> certificado X.509 por dispositivo (por ejemplo, Azure IoT Hub), además de la firma por mensaje.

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
