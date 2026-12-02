/*
  TermoMID · Nodo IIoT piloto (ESP32 simulado en Wokwi)
  ------------------------------------------------------
  Representa un nodo de campo real:
    - DHT22      -> temperatura del aire y humedad relativa
    - DS18B20    -> temperatura de globo negro (calor por radiación solar)
    - Fotorresistencia -> nivel de luz (aprox. radiación solar)
    - OLED       -> pantalla local del nodo
    - Semáforo LED + zumbador -> alerta local, aunque no haya internet

  Cómputo en el borde (edge): el nodo calcula el índice de calor con la misma fórmula
  de Rothfusz (NWS) que el servidor y prende el LED del nivel sin esperar a la nube.

  Telemetría por MQTT (el protocolo estándar del IoT industrial): cada 5 s publica la
  lectura en un broker; la nube de TermoMID está suscrita y responde en el tema "ack".
  Es el mismo camino que siguen los datos LoRaWAN: gateway -> Network Server -> MQTT -> nube.

  Zero Trust en un canal que NO es de confianza (broker público):
    - El nodo NUNCA envía su llave: FIRMA cada mensaje con HMAC-SHA256 usando su llave
      única (como el MIC con el que LoRaWAN autentica cada paquete).
    - Cada mensaje lleva la hora real (NTP): la nube rechaza mensajes viejos o repetidos (replay).
    - La llave no está en el código (el proyecto es público): se aprovisiona escribiéndola
      en el Monitor Serie. Sin llave, el nodo funciona solo en modo local.

  Datos simulados: los valores se mueven con los controles de cada sensor en Wokwi.
*/
#include <WiFi.h>
#include <PubSubClient.h>
#include <Wire.h>
#include <DHT.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <math.h>
#include <time.h>
#include "mbedtls/md.h"

// ---------------- Configuración ----------------
const char* WIFI_RED    = "Wokwi-GUEST";            // red WiFi del simulador (sin contraseña)
const char* BROKER      = "broker.hivemq.com";      // broker MQTT público
const int   PUERTO      = 1883;
const char* ID_SENSOR   = "TMID-W01";
const char* TEMA_DATOS  = "termomid-anahuac/v1/TMID-W01/telemetria";
const char* TEMA_ACK    = "termomid-anahuac/v1/TMID-W01/ack";
const unsigned long CADA_MS = 5000;                 // intervalo de telemetría

// ---------------- Pines ----------------
const int PIN_DHT      = 15;
const int PIN_GLOBO    = 4;
const int PIN_LUZ      = 34;
const int PIN_VERDE    = 25;
const int PIN_AMARILLO = 26;
const int PIN_NARANJA  = 27;
const int PIN_ROJO     = 14;
const int PIN_ZUMBADOR = 13;

DHT dht(PIN_DHT, DHT22);
OneWire bus(PIN_GLOBO);
DallasTemperature globo(&bus);
Adafruit_SSD1306 pantalla(128, 64, &Wire, -1);
WiFiClient red;
PubSubClient mqtt(red);

String llave = "";                    // llave única del sensor (se escribe en el Monitor Serie)
String estadoNube = "sin enviar";     // última respuesta de la nube (tema ack)
unsigned long ultimoEnvio = 0, ultimoIntentoMqtt = 0, ultimaHora = 0;
const char* NIVELES[] = {"VERDE", "AMARILLO", "NARANJA", "ROJO"};
float uT = 0, uHR = 0, uG = 0, uLux = 0, uIC = 0;   // últimos valores (para redibujar)
int uNivel = 0;
bool redibujar = false;

// ---------------- Índice de calor (Rothfusz / NWS), igual que app/calculos.py ----------------
float indiceCalor(float tC, float hr) {
  float t = tC * 9.0 / 5.0 + 32.0;
  float simple = 0.5 * (t + 61.0 + (t - 68.0) * 1.2 + hr * 0.094);
  float hi;
  if ((simple + t) / 2.0 < 80.0) {
    hi = simple;
  } else {
    hi = -42.379 + 2.04901523 * t + 10.14333127 * hr - 0.22475541 * t * hr
         - 0.00683783 * t * t - 0.05481717 * hr * hr + 0.00122874 * t * t * hr
         + 0.00085282 * t * hr * hr - 0.00000199 * t * t * hr * hr;
    if (hr < 13 && t >= 80 && t <= 112) hi -= ((13 - hr) / 4) * sqrt((17 - fabs(t - 95)) / 17);
    else if (hr > 85 && t >= 80 && t <= 87) hi += ((hr - 85) / 10) * ((87 - t) / 5);
  }
  return (hi - 32.0) * 5.0 / 9.0;
}

// Verde < 32 · Amarillo 32-39 · Naranja 39-51 · Rojo >= 51 (°C)
int nivelDe(float ic) {
  if (ic >= 51) return 3;
  if (ic >= 39) return 2;
  if (ic >= 32) return 1;
  return 0;
}

void semaforo(int nivel) {
  digitalWrite(PIN_VERDE, nivel == 0);
  digitalWrite(PIN_AMARILLO, nivel == 1);
  digitalWrite(PIN_NARANJA, nivel == 2);
  digitalWrite(PIN_ROJO, nivel == 3);
  if (nivel == 3) tone(PIN_ZUMBADOR, 1500, 150);   // pitido corto en rojo
}

// Lux aproximados a partir del módulo fotorresistor (fórmula de la documentación de Wokwi)
float luxDe(int lectura) {
  const float GAMMA = 0.7, RL10 = 50;
  float voltaje = lectura / 4095.0 * 3.3;
  if (voltaje >= 3.29) return 0;
  float resistencia = 2000 * voltaje / (1 - voltaje / 3.3);
  return pow(RL10 * 1e3 * pow(10, GAMMA) / resistencia, 1 / GAMMA);
}

// ---------------- Firma HMAC-SHA256 del mensaje (el nodo nunca envía su llave) ----------------
String firmar(const String& mensaje) {
  byte resumen[32];
  mbedtls_md_context_t ctx;
  mbedtls_md_init(&ctx);
  mbedtls_md_setup(&ctx, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1);   // 1 = modo HMAC
  mbedtls_md_hmac_starts(&ctx, (const unsigned char*)llave.c_str(), llave.length());
  mbedtls_md_hmac_update(&ctx, (const unsigned char*)mensaje.c_str(), mensaje.length());
  mbedtls_md_hmac_finish(&ctx, resumen);
  mbedtls_md_free(&ctx);
  char hex[65];
  for (int i = 0; i < 32; i++) sprintf(hex + 2 * i, "%02x", resumen[i]);
  return String(hex);
}

// ---------------- Aprovisionamiento de la llave por el Monitor Serie ----------------
void revisarLlave() {
  if (!Serial.available()) return;
  String texto = Serial.readStringUntil('\n');
  texto.trim();
  if (texto.length() == 64) {
    llave = texto;
    Serial.println(">> Llave recibida. El nodo ya firma y envía sus lecturas a la nube.");
  } else if (texto.length() > 0) {
    Serial.println(">> Llave inválida: debe tener 64 caracteres hexadecimales.");
  }
}

// ---------------- MQTT ----------------
void alRecibir(char* tema, byte* datos, unsigned int largo) {   // respuesta de la nube
  estadoNube = "";
  for (unsigned int i = 0; i < largo; i++) estadoNube += (char)datos[i];
  Serial.printf("   nube -> %s\n", estadoNube.c_str());
  redibujar = true;
}

void mantenerMqtt() {
  if (WiFi.status() != WL_CONNECTED || mqtt.connected()) return;
  if (millis() - ultimoIntentoMqtt < 3000) return;
  ultimoIntentoMqtt = millis();
  String idCliente = String("termomid-") + ID_SENSOR + "-" + String((uint32_t)esp_random(), HEX);
  if (mqtt.connect(idCliente.c_str())) {
    mqtt.subscribe(TEMA_ACK);
    Serial.println("MQTT conectado al broker");
  } else {
    Serial.printf("MQTT sin conexión (estado %d), reintentando...\n", mqtt.state());
  }
}

void enviar(float t, float hr, float g, float ic) {
  if (WiFi.status() != WL_CONNECTED) { estadoNube = "sin WiFi"; return; }
  if (llave.length() == 0)           { estadoNube = "sin llave: local"; return; }
  if (time(nullptr) < 1700000000)     { estadoNube = "esperando hora NTP"; return; }
  if (!mqtt.connected())              { estadoNube = "sin MQTT"; return; }

  char cuerpo[200];
  snprintf(cuerpo, sizeof(cuerpo),
           "{\"temperatura\":%.2f,\"humedad\":%.1f,\"globo_negro\":%.2f,\"ic_borde\":%.1f,\"ts\":%ld}",
           t, hr, g, ic, (long)time(nullptr));
  String mensaje = String(cuerpo) + "|" + firmar(cuerpo);   // <lectura>|<firma HMAC>
  bool ok = mqtt.publish(TEMA_DATOS, mensaje.c_str());
  Serial.printf("   publicado (%s): %s\n", ok ? "ok" : "FALLO", cuerpo);
}

void dibujar() {
  pantalla.clearDisplay();
  pantalla.setTextColor(SSD1306_WHITE);
  pantalla.setTextSize(1);
  pantalla.setCursor(0, 0);   pantalla.printf("TermoMID  %s", ID_SENSOR);
  pantalla.setCursor(0, 11);  pantalla.printf("T %.1fC   HR %.0f%%", uT, uHR);
  pantalla.setCursor(0, 21);  pantalla.printf("Glb %.1fC Luz %.0f", uG, uLux);
  pantalla.setTextSize(2);
  pantalla.setCursor(0, 32);  pantalla.printf("IC %.1f", uIC);
  pantalla.setTextSize(1);
  pantalla.setCursor(0, 49);  pantalla.printf("%s", NIVELES[uNivel]);
  pantalla.setCursor(0, 57);  pantalla.printf("%s", estadoNube.substring(0, 21).c_str());
  pantalla.display();
}

void setup() {
  Serial.begin(115200);
  pinMode(PIN_VERDE, OUTPUT); pinMode(PIN_AMARILLO, OUTPUT);
  pinMode(PIN_NARANJA, OUTPUT); pinMode(PIN_ROJO, OUTPUT); pinMode(PIN_ZUMBADOR, OUTPUT);
  dht.begin();
  globo.begin();
  Wire.begin(21, 22);
  pantalla.begin(SSD1306_SWITCHCAPVCC, 0x3C);
  pantalla.clearDisplay(); pantalla.setTextColor(SSD1306_WHITE);
  pantalla.setCursor(0, 0); pantalla.println("TermoMID"); pantalla.println("Conectando WiFi...");
  pantalla.display();

  Serial.println("\n=== TermoMID · nodo IIoT TMID-W01 ===");
  Serial.println("Para enviar a la nube, pega la llave del sensor (64 caracteres) y presiona Enter.");
  WiFi.begin(WIFI_RED, "", 6);
  for (int i = 0; i < 120 && WiFi.status() != WL_CONNECTED; i++) { delay(250); Serial.print("."); }  // hasta 30 s
  Serial.println(WiFi.status() == WL_CONNECTED ? "\nWiFi conectado" : "\nSin WiFi por ahora (seguirá intentando)");

  // Hora real por NTP: cada mensaje lleva su hora para que la nube rechace repeticiones
  configTime(0, 0, "pool.ntp.org", "time.google.com");
  Serial.print("Sincronizando hora (NTP)");
  for (int i = 0; i < 40 && time(nullptr) < 1700000000; i++) { delay(250); Serial.print("."); }
  Serial.println(time(nullptr) >= 1700000000 ? " listo" : " todavía no (se reintentará)");

  mqtt.setServer(BROKER, PUERTO);
  mqtt.setCallback(alRecibir);
  mqtt.setBufferSize(512);
  // La simulación corre más lento que el tiempo real: señal de vida ("keepalive") amplia
  // para que el broker no dé por muerto al nodo entre publicaciones.
  mqtt.setKeepAlive(60);
  mqtt.setSocketTimeout(20);
}

void loop() {
  revisarLlave();
  // Resincroniza la hora cada 30 s: el reloj de un chip simulado se atrasa respecto al real
  if (WiFi.status() == WL_CONNECTED && millis() - ultimaHora > 30000) {
    ultimaHora = millis();
    configTime(0, 0, "pool.ntp.org", "time.google.com");
  }
  mantenerMqtt();
  mqtt.loop();
  if (redibujar) { dibujar(); redibujar = false; }
  if (millis() - ultimoEnvio < CADA_MS) return;
  ultimoEnvio = millis();

  float t = dht.readTemperature();
  float hr = dht.readHumidity();
  globo.requestTemperatures();
  float g = globo.getTempCByIndex(0);
  float lux = luxDe(analogRead(PIN_LUZ));
  if (isnan(t) || isnan(hr)) { Serial.println("Error leyendo DHT22"); return; }

  float ic = indiceCalor(t, hr);
  int nivel = nivelDe(ic);
  semaforo(nivel);                       // la alerta local funciona aunque no haya red
  uT = t; uHR = hr; uG = g; uLux = lux; uIC = ic; uNivel = nivel;
  Serial.printf("T=%.1fC HR=%.0f%% Globo=%.1fC Luz=%.0flx -> IC=%.1fC (%s)\n", t, hr, g, lux, ic, NIVELES[nivel]);
  enviar(t, hr, g, ic);
  dibujar();
}
