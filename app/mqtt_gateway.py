"""
mqtt_gateway.py - Entrada de telemetría por MQTT (el protocolo estándar del IoT industrial).

Así llegan los datos de los nodos de campo en producción: los gateways LoRaWAN entregan
los mensajes a un "Network Server" que los publica por MQTT, y la nube se suscribe.
Aquí el nodo ESP32 (Wokwi) publica directo en un broker MQTT público.

Seguridad (Zero Trust en un canal que NO es de confianza):
  - El nodo NUNCA manda su llave. Firma cada mensaje con HMAC-SHA256 usando su llave única
    (equivalente al MIC con el que LoRaWAN autentica cada paquete).
  - Formato del mensaje:  <JSON con la lectura y su hora 'ts'>|<firma HMAC en hexadecimal>
  - Se rechaza: firma inválida, mensaje viejo (más de 5 min) o repetido/no más nuevo que el anterior ("replay").
  - Lo aceptado pasa por la MISMA ingesta que la API (rangos, manipulación, SIEM y SOAR).
  - Se responde al nodo en el tema .../ack para que muestre el resultado en su pantalla.

En producción: MQTT sobre TLS (puerto 8883) con certificado X.509 por dispositivo
(por ejemplo, Azure IoT Hub), además de la firma por mensaje.
"""
import hashlib
import hmac
import json
import threading
import time

import paho.mqtt.client as mqtt
from fastapi import HTTPException

from app import config
from app.database import SessionLocal
from app.ingesta import recibir_lectura
from app.llaves import llave_sensor
from app.modelos import Sensor
from app.seguridad import registrar_evento

VENTANA_SEG = 300                 # antigüedad máxima aceptada (holgura: el reloj de un chip simulado se atrasa)
_ultimo_ts: dict[str, int] = {}   # último 'ts' aceptado por sensor (anti-replay)
_estado = {"conectado": False, "recibidos": 0, "aceptados": 0, "rechazados": 0}
_cliente: mqtt.Client | None = None


def tema_telemetria(sensor_id: str = "+") -> str:
    return f"{config.MQTT_PREFIJO}/{sensor_id}/telemetria"


def tema_ack(sensor_id: str) -> str:
    return f"{config.MQTT_PREFIJO}/{sensor_id}/ack"


def firma_valida(sensor_id: str, cuerpo: str, firma: str) -> bool:
    esperada = hmac.new(llave_sensor(config.SENSOR_MASTER_KEY, sensor_id).encode(),
                        cuerpo.encode(), hashlib.sha256).hexdigest()
    return hmac.compare_digest(esperada, firma.strip().lower())


def procesar_mensaje(sensor_id: str, payload: str) -> str:
    """Valida y procesa un mensaje. Devuelve el texto de resultado que se manda al nodo."""
    _estado["recibidos"] += 1
    origen = f"mqtt:{sensor_id}"[:64]
    endpoint = tema_telemetria(sensor_id)[:100]
    db = SessionLocal()
    try:
        cuerpo, _separador, firma = payload.rpartition("|")
        sensor = db.get(Sensor, sensor_id)
        if sensor is None:
            registrar_evento(db, ip=origen, endpoint=endpoint, tipo="SENSOR_DESCONOCIDO", sensor_id=sensor_id,
                             motivo=f"Mensaje MQTT de un sensor que no está en el catálogo: '{sensor_id}'", severidad="MEDIA")
            return "rechazada: sensor desconocido"
        if not cuerpo or not firma_valida(sensor_id, cuerpo, firma):
            registrar_evento(db, ip=origen, endpoint=endpoint, tipo="LLAVE_INCORRECTA", sensor_id=sensor_id,
                             motivo="Mensaje MQTT con firma HMAC inválida o ausente (posible suplantación)", severidad="ALTA")
            return "rechazada: firma invalida"
        datos = json.loads(cuerpo)
        ts = int(datos.get("ts", 0))
        if abs(time.time() - ts) > VENTANA_SEG or ts <= _ultimo_ts.get(sensor_id, 0):
            registrar_evento(db, ip=origen, endpoint=endpoint, tipo="LLAVE_INCORRECTA", sensor_id=sensor_id,
                             motivo=f"Mensaje MQTT viejo o repetido (ts={ts}): posible ataque de replay", severidad="ALTA")
            return "rechazada: replay/viejo"
        _ultimo_ts[sensor_id] = ts
        datos["sensor_id"] = sensor_id
        # La firma ya demostró la identidad del sensor: entra como lectura autenticada
        r = recibir_lectura(db, datos, ip=origen, endpoint=endpoint, confiable=True)
        _estado["aceptados"] += 1
        return "SOSPECHOSA" if r["sospechosa"] else f"OK IC {r['indice_calor']}"
    except HTTPException as e:
        return f"rechazada {e.status_code}"
    except (ValueError, KeyError, TypeError):
        return "rechazada: formato"
    finally:
        db.close()


def _al_conectar(cliente, _datos, _banderas, codigo, _props=None):
    _estado["conectado"] = not codigo.is_failure
    if _estado["conectado"]:
        cliente.subscribe(tema_telemetria(), qos=1)
        print(f"[mqtt] Conectado a {config.MQTT_BROKER}:{config.MQTT_PUERTO} · suscrito a {tema_telemetria()}")
    else:
        print(f"[mqtt] No se pudo conectar: {codigo}")


def _al_desconectar(_cliente, _datos, _banderas, codigo, _props=None):
    _estado["conectado"] = False
    print(f"[mqtt] Desconectado ({codigo}); paho reintentará solo")


def _al_recibir(cliente, _datos, mensaje):
    partes = mensaje.topic.split("/")
    sensor_id = partes[-2] if len(partes) >= 2 else "?"
    try:
        resultado = procesar_mensaje(sensor_id, mensaje.payload.decode("utf-8", "replace"))
    except Exception as error:  # un mensaje malo nunca debe tumbar el puente
        resultado = f"error {type(error).__name__}"
    if resultado.startswith(("rechazada", "error")):
        _estado["rechazados"] += 1
    cliente.publish(tema_ack(sensor_id), resultado[:40], qos=0)


def iniciar() -> None:
    """Arranca el cliente MQTT en un hilo de fondo (lo llama main.py al iniciar)."""
    global _cliente
    if not config.MQTT_ACTIVO or _cliente is not None:
        return
    _cliente = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2,
                           client_id=f"termomid-nube-{int(time.time())}", clean_session=True)
    _cliente.on_connect = _al_conectar
    _cliente.on_disconnect = _al_desconectar
    _cliente.on_message = _al_recibir
    _cliente.reconnect_delay_set(min_delay=2, max_delay=30)
    try:
        _cliente.connect_async(config.MQTT_BROKER, config.MQTT_PUERTO, keepalive=30)
        _cliente.loop_start()
    except Exception as error:
        print(f"[mqtt] No se pudo iniciar: {error}")


def detener() -> None:
    if _cliente is not None:
        _cliente.loop_stop()
        _cliente.disconnect()


def estado() -> dict:
    return {**_estado, "broker": config.MQTT_BROKER, "tema": tema_telemetria(), "activo": config.MQTT_ACTIVO}
