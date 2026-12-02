"""
soar.py - Playbooks SOAR (Security Orchestration, Automation and Response).

El SIEM DETECTA (reglas R1 y R2 en seguridad.py) y el SOAR RESPONDE solo, siguiendo un
playbook: una receta fija de pasos que en un SOC real haría una persona a mano.
Cada ejecución queda guardada paso por paso (tabla playbook_ejecuciones) con su resultado
y su duración, para auditarla y medir el tiempo de respuesta (MTTR).

  PB-01 Contención de intrusión      (se dispara con R1 · fuerza bruta)
  PB-02 Aislamiento de sensor        (se dispara con R2 · sensor manipulado)

Pasos de ambos: 1 Detectar · 2 Enriquecer · 3 Contener · 4 Notificar · 5 Ticket ERP · 6 Verificar
"""
import ipaddress
import json
import time
from datetime import timedelta

from sqlalchemy import func, select
from sqlalchemy.orm import Session

from app import erp
from app.database import ahora, iso
from app.modelos import AlertaSiem, EjecucionPlaybook, EventoSeguridad, Lectura, Sensor

PLAYBOOKS = {
    "R1 - Posible intrusión (fuerza bruta)": {
        "id": "PB-01", "nombre": "Contención de intrusión",
        "pasos": ["Detectar", "Enriquecer", "Contener", "Notificar", "Ticket ERP", "Verificar"],
        "descripcion": "Bloquea la IP atacante, avisa al SOC y abre un incidente en el ERP.",
    },
    "R2 - Sensor manipulado": {
        "id": "PB-02", "nombre": "Aislamiento de sensor manipulado",
        "pasos": ["Detectar", "Enriquecer", "Contener", "Notificar", "Ticket ERP", "Verificar"],
        "descripcion": "Pone el sensor en cuarentena (sus datos ya no cuentan) y manda una cuadrilla técnica.",
    },
}


def clasificar_ip(ip: str) -> str:
    """Enriquecimiento: qué tipo de IP es (en un SOC real se consultaría reputación y país)."""
    try:
        direccion = ipaddress.ip_address(ip)
    except ValueError:
        return "no es una IP válida"
    if direccion in ipaddress.ip_network("203.0.113.0/24"):
        return "IP de documentación (ataque SIMULADO de la demo)"
    if direccion.is_private or direccion.is_loopback:
        return "IP privada/interna"
    return "IP pública externa"


class Bitacora:
    """Acumula los pasos del playbook con su resultado y el tiempo transcurrido."""

    def __init__(self):
        self.inicio = time.perf_counter()
        self.pasos = []

    def paso(self, nombre: str, resultado: str, ok: bool = True) -> None:
        self.pasos.append({"paso": nombre, "resultado": resultado[:240], "ok": ok,
                           "ms": round((time.perf_counter() - self.inicio) * 1000, 1)})


def _pb01_intrusion(db: Session, alerta: AlertaSiem, ip: str, b: Bitacora) -> None:
    from app.seguridad import bloquear_ip, ip_bloqueada
    b.paso("Detectar", f"Regla R1: {alerta.descripcion}")

    desde = ahora() - timedelta(minutes=5)
    eventos = db.scalars(select(EventoSeguridad).where(EventoSeguridad.ip == ip,
                                                       EventoSeguridad.fecha >= desde)).all()
    tipos = sorted({e.tipo for e in eventos})
    endpoints = sorted({e.endpoint for e in eventos})
    b.paso("Enriquecer", f"{clasificar_ip(ip)} · {len(eventos)} eventos en 5 min · tipos {tipos} · endpoints {endpoints}")

    bloquear_ip(ip)
    b.paso("Contener", f"IP {ip} bloqueada 5 minutos: sus peticiones reciben 429")

    b.paso("Notificar", f"Aviso (simulado) al responsable de seguridad: 'Intrusión contenida desde {ip}'")

    ot = erp.crear_orden(db, tipo="INCIDENTE_SEGURIDAD", origen=f"SIEM #{alerta.id}", prioridad="ALTA",
                         descripcion=f"Investigar intento de intrusión desde {ip} ({len(eventos)} eventos). "
                                     f"Revisar si hubo accesos válidos y rotar credenciales si aplica.")
    b.paso("Ticket ERP", f"Orden {erp.folio(ot)} creada para {ot.cuadrilla}")

    bloqueada = ip_bloqueada(ip)
    b.paso("Verificar", "Contención confirmada: la IP está en la lista de bloqueo" if bloqueada
           else "¡La IP NO quedó bloqueada!", ok=bloqueada)


def _pb02_sensor(db: Session, alerta: AlertaSiem, sensor_id: str, b: Bitacora) -> None:
    from app.seguridad import poner_en_cuarentena
    b.paso("Detectar", f"Regla R2: {alerta.descripcion}")

    sensor = db.get(Sensor, sensor_id)
    temps = db.scalars(select(Lectura.temperatura).where(Lectura.sensor_id == sensor_id)
                       .order_by(Lectura.id.desc()).limit(5)).all()
    colonia = sensor.colonia_id if sensor else "desconocida"
    b.paso("Enriquecer", f"Sensor {sensor_id} en {colonia} · últimas temperaturas {[round(t, 1) for t in temps]} °C")

    ok = poner_en_cuarentena(db, sensor_id)
    b.paso("Contener", "Sensor en CUARENTENA: sus lecturas ya no cuentan en el índice de la colonia" if ok
           else "No se encontró el sensor", ok=ok)

    b.paso("Notificar", f"Aviso (simulado) al supervisor: 'Posible manipulación del sensor {sensor_id}'")

    ot = erp.crear_orden(db, tipo="MANTENIMIENTO_SENSOR", origen=f"SIEM #{alerta.id}", prioridad="ALTA",
                         colonia_id=sensor.colonia_id if sensor else None, sensor_id=sensor_id,
                         descripcion=f"Inspección física del sensor {sensor_id}: lecturas imposibles. "
                                     f"Revisar carcasa, ubicación y certificado; liberar solo tras verificarlo.")
    b.paso("Ticket ERP", f"Orden {erp.folio(ot)} creada para {ot.cuadrilla}")

    db.flush()
    estado = db.get(Sensor, sensor_id).estado if sensor else "?"
    b.paso("Verificar", f"Estado del sensor: {estado}", ok=estado == "CUARENTENA")


def ejecutar_playbook(db: Session, regla: dict, alerta: AlertaSiem, objetivo: str) -> EjecucionPlaybook | None:
    """Corre el playbook que corresponde a la regla y guarda la bitácora (no hace commit)."""
    definicion = PLAYBOOKS.get(regla["nombre"])
    if definicion is None:
        return None
    b = Bitacora()
    try:
        if definicion["id"] == "PB-01":
            _pb01_intrusion(db, alerta, objetivo, b)
        else:
            _pb02_sensor(db, alerta, objetivo, b)
        estado = "COMPLETADO" if all(p["ok"] for p in b.pasos) else "FALLIDO"
    except Exception as error:  # un playbook nunca debe tumbar la API
        b.paso("Error", str(error), ok=False)
        estado = "FALLIDO"
    ejecucion = EjecucionPlaybook(
        playbook=definicion["id"], nombre=definicion["nombre"], alerta_siem_id=alerta.id,
        objetivo=objetivo[:64], inicio=ahora(), estado=estado,
        duracion_ms=int((time.perf_counter() - b.inicio) * 1000), pasos=json.dumps(b.pasos, ensure_ascii=False),
    )
    db.add(ejecucion)
    print(f"[SOAR] {definicion['id']} {definicion['nombre']} -> {estado} en {ejecucion.duracion_ms} ms")
    return ejecucion


def ejecucion_json(e: EjecucionPlaybook) -> dict:
    return {"id": e.id, "playbook": e.playbook, "nombre": e.nombre, "alerta_siem_id": e.alerta_siem_id,
            "objetivo": e.objetivo, "inicio": iso(e.inicio), "duracion_ms": e.duracion_ms,
            "estado": e.estado, "pasos": json.loads(e.pasos)}


def mttr_ms(db: Session) -> float | None:
    """Tiempo medio de respuesta automática (de la detección a la contención verificada)."""
    return db.scalar(select(func.avg(EjecucionPlaybook.duracion_ms)))
