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

  Telemetría: cada 5 s manda un JSON por HTTPS a la API de TermoMID.
  Zero Trust:
    - El nodo verifica al servidor: cadena de certificados contra autoridades raíz y, como
      respaldo, fijación de la huella SHA-256 del certificado (pinning). Nunca confía a ciegas.
    - El servidor verifica al nodo con su llave única (encabezado X-Sensor-Key).
    - La llave NO está en el código (el proyecto es público): se aprovisiona escribiéndola
      en el Monitor Serie. Sin llave, el nodo funciona solo en modo local.

  Datos simulados: los valores se mueven con los controles de cada sensor en Wokwi.
*/
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <Wire.h>
#include <DHT.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <math.h>
#include <time.h>

// ---------------- Configuración ----------------
const char* WIFI_RED      = "Wokwi-GUEST";   // red WiFi del simulador (sin contraseña)
const char* URL_API       = "https://termomid.onrender.com/api/lecturas";
const char* ID_SENSOR     = "TMID-W01";
const unsigned long CADA_MS = 5000;          // intervalo de telemetría

// ---------------- Pines ----------------
const int PIN_DHT     = 15;
const int PIN_GLOBO   = 4;
const int PIN_LUZ     = 34;
const int PIN_VERDE   = 25;
const int PIN_AMARILLO = 26;
const int PIN_NARANJA = 27;
const int PIN_ROJO    = 14;
const int PIN_ZUMBADOR = 13;

// Autoridades raíz en las que confía el nodo (Google Trust Services y Let's Encrypt).
// Render usa un certificado emitido por Google Trust Services (WE1 -> GTS Root R4).
const char* RAICES =
  // GTS Root R1
  "-----BEGIN CERTIFICATE-----\n"
  "MIIFVzCCAz+gAwIBAgINAgPlk28xsBNJiGuiFzANBgkqhkiG9w0BAQwFADBHMQsw\n"
  "CQYDVQQGEwJVUzEiMCAGA1UEChMZR29vZ2xlIFRydXN0IFNlcnZpY2VzIExMQzEU\n"
  "MBIGA1UEAxMLR1RTIFJvb3QgUjEwHhcNMTYwNjIyMDAwMDAwWhcNMzYwNjIyMDAw\n"
  "MDAwWjBHMQswCQYDVQQGEwJVUzEiMCAGA1UEChMZR29vZ2xlIFRydXN0IFNlcnZp\n"
  "Y2VzIExMQzEUMBIGA1UEAxMLR1RTIFJvb3QgUjEwggIiMA0GCSqGSIb3DQEBAQUA\n"
  "A4ICDwAwggIKAoICAQC2EQKLHuOhd5s73L+UPreVp0A8of2C+X0yBoJx9vaMf/vo\n"
  "27xqLpeXo4xL+Sv2sfnOhB2x+cWX3u+58qPpvBKJXqeqUqv4IyfLpLGcY9vXmX7w\n"
  "Cl7raKb0xlpHDU0QM+NOsROjyBhsS+z8CZDfnWQpJSMHobTSPS5g4M/SCYe7zUjw\n"
  "TcLCeoiKu7rPWRnWr4+wB7CeMfGCwcDfLqZtbBkOtdh+JhpFAz2weaSUKK0Pfybl\n"
  "qAj+lug8aJRT7oM6iCsVlgmy4HqMLnXWnOunVmSPlk9orj2XwoSPwLxAwAtcvfaH\n"
  "szVsrBhQf4TgTM2S0yDpM7xSma8ytSmzJSq0SPly4cpk9+aCEI3oncKKiPo4Zor8\n"
  "Y/kB+Xj9e1x3+naH+uzfsQ55lVe0vSbv1gHR6xYKu44LtcXFilWr06zqkUspzBmk\n"
  "MiVOKvFlRNACzqrOSbTqn3yDsEB750Orp2yjj32JgfpMpf/VjsPOS+C12LOORc92\n"
  "wO1AK/1TD7Cn1TsNsYqiA94xrcx36m97PtbfkSIS5r762DL8EGMUUXLeXdYWk70p\n"
  "aDPvOmbsB4om3xPXV2V4J95eSRQAogB/mqghtqmxlbCluQ0WEdrHbEg8QOB+DVrN\n"
  "VjzRlwW5y0vtOUucxD/SVRNuJLDWcfr0wbrM7Rv1/oFB2ACYPTrIrnqYNxgFlQID\n"
  "AQABo0IwQDAOBgNVHQ8BAf8EBAMCAYYwDwYDVR0TAQH/BAUwAwEB/zAdBgNVHQ4E\n"
  "FgQU5K8rJnEaK0gnhS9SZizv8IkTcT4wDQYJKoZIhvcNAQEMBQADggIBAJ+qQibb\n"
  "C5u+/x6Wki4+omVKapi6Ist9wTrYggoGxval3sBOh2Z5ofmmWJyq+bXmYOfg6LEe\n"
  "QkEzCzc9zolwFcq1JKjPa7XSQCGYzyI0zzvFIoTgxQ6KfF2I5DUkzps+GlQebtuy\n"
  "h6f88/qBVRRiClmpIgUxPoLW7ttXNLwzldMXG+gnoot7TiYaelpkttGsN/H9oPM4\n"
  "7HLwEXWdyzRSjeZ2axfG34arJ45JK3VmgRAhpuo+9K4l/3wV3s6MJT/KYnAK9y8J\n"
  "ZgfIPxz88NtFMN9iiMG1D53Dn0reWVlHxYciNuaCp+0KueIHoI17eko8cdLiA6Ef\n"
  "MgfdG+RCzgwARWGAtQsgWSl4vflVy2PFPEz0tv/bal8xa5meLMFrUKTX5hgUvYU/\n"
  "Z6tGn6D/Qqc6f1zLXbBwHSs09dR2CQzreExZBfMzQsNhFRAbd03OIozUhfJFfbdT\n"
  "6u9AWpQKXCBfTkBdYiJ23//OYb2MI3jSNwLgjt7RETeJ9r/tSQdirpLsQBqvFAnZ\n"
  "0E6yove+7u7Y/9waLd64NnHi/Hm3lCXRSHNboTXns5lndcEZOitHTtNCjv0xyBZm\n"
  "2tIMPNuzjsmhDYAPexZ3FL//2wmUspO8IFgV6dtxQ/PeEMMA3KgqlbbC1j+Qa3bb\n"
  "bP6MvPJwNQzcmRk13NfIRmPVNnGuV/u3gm3c\n"
  "-----END CERTIFICATE-----\n"
  // GTS Root R3
  "-----BEGIN CERTIFICATE-----\n"
  "MIICCTCCAY6gAwIBAgINAgPluILrIPglJ209ZjAKBggqhkjOPQQDAzBHMQswCQYD\n"
  "VQQGEwJVUzEiMCAGA1UEChMZR29vZ2xlIFRydXN0IFNlcnZpY2VzIExMQzEUMBIG\n"
  "A1UEAxMLR1RTIFJvb3QgUjMwHhcNMTYwNjIyMDAwMDAwWhcNMzYwNjIyMDAwMDAw\n"
  "WjBHMQswCQYDVQQGEwJVUzEiMCAGA1UEChMZR29vZ2xlIFRydXN0IFNlcnZpY2Vz\n"
  "IExMQzEUMBIGA1UEAxMLR1RTIFJvb3QgUjMwdjAQBgcqhkjOPQIBBgUrgQQAIgNi\n"
  "AAQfTzOHMymKoYTey8chWEGJ6ladK0uFxh1MJ7x/JlFyb+Kf1qPKzEUURout736G\n"
  "jOyxfi//qXGdGIRFBEFVbivqJn+7kAHjSxm65FSWRQmx1WyRRK2EE46ajA2ADDL2\n"
  "4CejQjBAMA4GA1UdDwEB/wQEAwIBhjAPBgNVHRMBAf8EBTADAQH/MB0GA1UdDgQW\n"
  "BBTB8Sa6oC2uhYHP0/EqEr24Cmf9vDAKBggqhkjOPQQDAwNpADBmAjEA9uEglRR7\n"
  "VKOQFhG/hMjqb2sXnh5GmCCbn9MN2azTL818+FsuVbu/3ZL3pAzcMeGiAjEA/Jdm\n"
  "ZuVDFhOD3cffL74UOO0BzrEXGhF16b0DjyZ+hOXJYKaV11RZt+cRLInUue4X\n"
  "-----END CERTIFICATE-----\n"
  // GTS Root R4
  "-----BEGIN CERTIFICATE-----\n"
  "MIICCTCCAY6gAwIBAgINAgPlwGjvYxqccpBQUjAKBggqhkjOPQQDAzBHMQswCQYD\n"
  "VQQGEwJVUzEiMCAGA1UEChMZR29vZ2xlIFRydXN0IFNlcnZpY2VzIExMQzEUMBIG\n"
  "A1UEAxMLR1RTIFJvb3QgUjQwHhcNMTYwNjIyMDAwMDAwWhcNMzYwNjIyMDAwMDAw\n"
  "WjBHMQswCQYDVQQGEwJVUzEiMCAGA1UEChMZR29vZ2xlIFRydXN0IFNlcnZpY2Vz\n"
  "IExMQzEUMBIGA1UEAxMLR1RTIFJvb3QgUjQwdjAQBgcqhkjOPQIBBgUrgQQAIgNi\n"
  "AATzdHOnaItgrkO4NcWBMHtLSZ37wWHO5t5GvWvVYRg1rkDdc/eJkTBa6zzuhXyi\n"
  "QHY7qca4R9gq55KRanPpsXI5nymfopjTX15YhmUPoYRlBtHci8nHc8iMai/lxKvR\n"
  "HYqjQjBAMA4GA1UdDwEB/wQEAwIBhjAPBgNVHRMBAf8EBTADAQH/MB0GA1UdDgQW\n"
  "BBSATNbrdP9JNqPV2Py1PsVq8JQdjDAKBggqhkjOPQQDAwNpADBmAjEA6ED/g94D\n"
  "9J+uHXqnLrmvT/aDHQ4thQEd0dlq7A/Cr8deVl5c1RxYIigL9zC2L7F8AjEA8GE8\n"
  "p/SgguMh1YQdc4acLa/KNJvxn7kjNuK8YAOdgLOaVsjh4rsUecrNIdSUtUlD\n"
  "-----END CERTIFICATE-----\n"
  // ISRG Root X1
  "-----BEGIN CERTIFICATE-----\n"
  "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\n"
  "-----END CERTIFICATE-----\n";

DHT dht(PIN_DHT, DHT22);
OneWire bus(PIN_GLOBO);
DallasTemperature globo(&bus);
Adafruit_SSD1306 pantalla(128, 64, &Wire, -1);

String llave = "";               // llave única del sensor (se escribe en el Monitor Serie)
String estadoNube = "sin enviar";
unsigned long ultimoEnvio = 0;
const char* NIVELES[] = {"VERDE", "AMARILLO", "NARANJA", "ROJO"};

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

// ---------------- Aprovisionamiento de la llave por el Monitor Serie ----------------
void revisarLlave() {
  if (!Serial.available()) return;
  String texto = Serial.readStringUntil('\n');
  texto.trim();
  if (texto.length() == 64) {
    llave = texto;
    Serial.println(">> Llave recibida. El nodo ya puede enviar a la nube.");
  } else if (texto.length() > 0) {
    Serial.println(">> Llave inválida: debe tener 64 caracteres hexadecimales.");
  }
}

// ---------------- Conexión segura: dos formas de verificar al servidor ----------------
// Modo A (preferido): validar la cadena de certificados contra las autoridades raíz.
// Modo B (respaldo):  "fijación de certificado" (pinning): comparar la huella SHA-256 exacta del
//                     certificado del servidor. Es más ligera para el chip y sigue garantizando
//                     que hablamos con NUESTRO servidor. El nodo cambia solo a B si A falla 2 veces.
const char* HOST_API = "termomid.onrender.com";
const char* HUELLAS[] = {   // certificados de *.onrender.com (ECDSA y RSA), vigentes hasta el 17-feb-2027
  "CE:FB:D8:EB:1A:68:4F:D7:89:6E:27:AF:39:69:1D:F9:5B:96:7F:89:68:1F:FD:DE:02:89:51:4A:B0:A5:8C:EA",
  "07:E5:B5:90:0D:51:39:59:CC:3B:90:F8:5F:4F:6E:72:E5:66:0B:CC:72:D9:64:EE:00:D0:61:D0:1C:C0:E4:D1",
};
bool modoFijacion = false;
int fallosCadena = 0;

bool conectarSeguro(WiFiClientSecure& cliente) {
  cliente.setHandshakeTimeout(30);   // el chip simulado es más lento que uno real (segundos)
  if (!modoFijacion) {
    cliente.setCACert(RAICES);
    return cliente.connect(HOST_API, 443);
  }
  cliente.setInsecure();             // no valida la cadena... pero SÍ la huella exacta (abajo)
  if (!cliente.connect(HOST_API, 443)) return false;
  for (const char* huella : HUELLAS) {
    if (cliente.verify(huella, HOST_API)) return true;
  }
  Serial.println("   ¡La huella del servidor NO coincide! Conexión cortada (posible intermediario).");
  cliente.stop();
  return false;
}

// ---------------- Envío por HTTPS ----------------
void enviar(float t, float hr, float g, float ic) {
  if (WiFi.status() != WL_CONNECTED) { estadoNube = "sin WiFi"; return; }
  if (llave.length() == 0) { estadoNube = "sin llave: local"; return; }

  WiFiClientSecure cliente;
  if (!conectarSeguro(cliente)) {
    char error[120];
    cliente.lastError(error, sizeof(error));
    Serial.printf("   error TLS (modo %s): %s\n", modoFijacion ? "fijacion" : "cadena CA", error);
    if (!modoFijacion && ++fallosCadena >= 2) {
      modoFijacion = true;
      Serial.println(">> Cambio a modo FIJACION DE CERTIFICADO (pinning SHA-256)");
    }
    estadoNube = "error TLS/red";
    return;
  }
  HTTPClient http;
  http.setTimeout(20000);             // Render puede tardar si estaba dormido
  http.begin(cliente, URL_API);       // reutiliza la conexión segura ya verificada
  http.addHeader("Content-Type", "application/json");
  http.addHeader("X-Sensor-Key", llave);

  char cuerpo[200];
  snprintf(cuerpo, sizeof(cuerpo),
           "{\"sensor_id\":\"%s\",\"temperatura\":%.2f,\"humedad\":%.1f,\"globo_negro\":%.2f,\"ic_borde\":%.1f}",
           ID_SENSOR, t, hr, g, ic);
  int codigo = http.POST(cuerpo);
  String respuesta = codigo > 0 ? http.getString() : "";
  if (codigo < 0) {                   // diagnóstico: por qué falló la conexión segura
    char error[120];
    cliente.lastError(error, sizeof(error));
    Serial.printf("   error HTTPS: %s | TLS: %s\n", http.errorToString(codigo).c_str(), error);
  }
  http.end();

  if (codigo == 201) estadoNube = String(respuesta.indexOf("\"sospechosa\":true") >= 0 ? "201 SOSPECHOSA" : "201 OK")
                                  + (modoFijacion ? " pin" : " CA");
  else if (codigo == 401) estadoNube = "401 llave rechazada";
  else if (codigo == 422) estadoNube = "422 fuera de rango";
  else if (codigo == 429) estadoNube = "429 bloqueado";
  else if (codigo < 0)    estadoNube = "error TLS/red";
  else                    estadoNube = String(codigo);

  Serial.printf("   nube -> HTTP %d %s\n", codigo, respuesta.c_str());
}

void dibujar(float t, float hr, float g, float lux, float ic, int nivel) {
  pantalla.clearDisplay();
  pantalla.setTextColor(SSD1306_WHITE);
  pantalla.setTextSize(1);
  pantalla.setCursor(0, 0);   pantalla.printf("TermoMID  %s", ID_SENSOR);
  pantalla.setCursor(0, 11);  pantalla.printf("T %.1fC   HR %.0f%%", t, hr);
  pantalla.setCursor(0, 21);  pantalla.printf("Glb %.1fC Luz %.0f", g, lux);
  pantalla.setTextSize(2);
  pantalla.setCursor(0, 32);  pantalla.printf("IC %.1f", ic);
  pantalla.setTextSize(1);
  pantalla.setCursor(0, 50);  pantalla.printf("%s", NIVELES[nivel]);
  pantalla.setCursor(0, 57);  pantalla.printf("%s", estadoNube.c_str());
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

  // Hora real por NTP: sin ella el ESP32 cree que es 1970 y no puede validar
  // las fechas de vigencia del certificado del servidor.
  configTime(0, 0, "pool.ntp.org", "time.google.com");
  Serial.print("Sincronizando hora (NTP)");
  for (int i = 0; i < 40 && time(nullptr) < 1700000000; i++) { delay(250); Serial.print("."); }
  Serial.println(time(nullptr) >= 1700000000 ? " listo" : " sin hora (el TLS podría fallar)");
}

void loop() {
  revisarLlave();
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
  Serial.printf("T=%.1fC HR=%.0f%% Globo=%.1fC Luz=%.0flx -> IC=%.1fC (%s)\n", t, hr, g, lux, ic, NIVELES[nivel]);
  enviar(t, hr, g, ic);
  dibujar(t, hr, g, lux, ic, nivel);
}
