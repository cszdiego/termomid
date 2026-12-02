"""
rutas_seguridad.py - Bitácora de seguridad y alertas SIEM.
Mínimo privilegio: SOLO el rol supervisor puede ver esto o liberar un sensor en cuarentena.
"""
import time
from datetime import timedelta

from fastapi import APIRouter, Depends, HTTPException
from sqlalchemy import func, select
from sqlalchemy.orm import Session

from app import config
from app.database import ahora, iso, obtener_db
from app.modelos import AlertaSiem, EjecucionPlaybook, EventoSeguridad, Sensor, TokenRevocado
from app.seguridad import REGLAS, _ips_bloqueadas, solo_supervisor
from app.soar import PLAYBOOKS, ejecucion_json, mttr_ms

router = APIRouter(prefix="/api", tags=["Seguridad (supervisor)"])


@router.get("/seguridad/eventos")
def eventos(limite: int = 50, db: Session = Depends(obtener_db), _u: dict = Depends(solo_supervisor)):
    """Últimos eventos de seguridad: hora, IP, sensor, endpoint, tipo, motivo y severidad."""
    filas = db.scalars(select(EventoSeguridad).order_by(EventoSeguridad.id.desc()).limit(min(limite, 500)))
    return [{"id": e.id, "fecha": iso(e.fecha), "ip": e.ip, "sensor_id": e.sensor_id, "endpoint": e.endpoint,
             "tipo": e.tipo, "motivo": e.motivo, "severidad": e.severidad} for e in filas]


@router.get("/seguridad/siem")
def alertas_siem(limite: int = 20, db: Session = Depends(obtener_db), _u: dict = Depends(solo_supervisor)):
    """Incidentes detectados por las reglas de correlación, más las IPs bloqueadas ahora mismo."""
    filas = db.scalars(select(AlertaSiem).order_by(AlertaSiem.id.desc()).limit(min(limite, 200)))
    ahora = time.time()
    return {
        "alertas": [{"id": a.id, "fecha": iso(a.fecha), "regla": a.regla, "severidad": a.severidad,
                     "ip": a.ip, "sensor_id": a.sensor_id, "descripcion": a.descripcion, "accion": a.accion}
                    for a in filas],
        "ips_bloqueadas": [{"ip": ip, "segundos_restantes": int(hasta - ahora)}
                           for ip, hasta in _ips_bloqueadas.items() if hasta > ahora],
    }


@router.get("/seguridad/reglas")
def reglas(_u: dict = Depends(solo_supervisor)):
    """Las reglas SIEM activas en formato condición / umbral / ventana / severidad / acción."""
    return [{**r, "tipos": sorted(r["tipos"])} for r in REGLAS]


@router.post("/sensores/{sensor_id}/liberar")
def liberar_sensor(sensor_id: str, db: Session = Depends(obtener_db), _u: dict = Depends(solo_supervisor)):
    """Saca un sensor de cuarentena (después de que la cuadrilla lo revisó)."""
    sensor = db.get(Sensor, sensor_id)
    if sensor is None:
        raise HTTPException(404, "Sensor no encontrado")
    sensor.estado = "SIN_SENAL"  # vuelve a ACTIVO con su siguiente lectura válida
    db.commit()
    return {"id": sensor.id, "estado": sensor.estado}


@router.get("/soar/playbooks")
def playbooks(_u: dict = Depends(solo_supervisor)):
    """Los playbooks SOAR: qué regla los dispara y sus pasos."""
    return [{"regla": regla, **p} for regla, p in PLAYBOOKS.items()]


@router.get("/soar/ejecuciones")
def ejecuciones(limite: int = 20, db: Session = Depends(obtener_db), _u: dict = Depends(solo_supervisor)):
    """Bitácora de las ejecuciones automáticas de los playbooks, paso por paso."""
    filas = db.scalars(select(EjecucionPlaybook).order_by(EjecucionPlaybook.id.desc()).limit(min(limite, 100)))
    return [ejecucion_json(e) for e in filas]


@router.get("/seguridad/zero-trust")
def zero_trust(db: Session = Depends(obtener_db), _u: dict = Depends(solo_supervisor)):
    """Controles Zero Trust ("nunca confíes, siempre verifica") con su evidencia de las últimas 24 h."""
    desde = ahora() - timedelta(hours=24)

    def eventos(*tipos):
        return db.scalar(select(func.count()).select_from(EventoSeguridad).where(
            EventoSeguridad.tipo.in_(tipos), EventoSeguridad.fecha >= desde))

    mttr = mttr_ms(db)
    return [
        {"control": "Identidad única por dispositivo",
         "como": "Cada sensor firma con su propia llave (HMAC-SHA256); el nodo ESP32 además verifica el certificado del servidor",
         "evidencia": f"{db.scalar(select(func.count()).select_from(Sensor))} dispositivos con llave propia · "
                      f"{eventos('LLAVE_INCORRECTA', 'SENSOR_DESCONOCIDO')} intentos de suplantación rechazados (24 h)"},
        {"control": "Autenticación multifactor (MFA)",
         "como": "Contraseña + código TOTP de 6 dígitos (app autenticadora); un código no se puede reusar",
         "evidencia": f"MFA {'ACTIVO' if config.MFA_ACTIVO else 'DESACTIVADO'} · {eventos('MFA_FALLIDO')} códigos inválidos bloqueados (24 h)"},
        {"control": "Verificación continua de cada petición",
         "como": "Token firmado con vigencia de 8 h que se valida en CADA llamada; al cerrar sesión se revoca",
         "evidencia": f"{db.scalar(select(func.count()).select_from(TokenRevocado))} sesiones revocadas · "
                      f"{eventos('TOKEN_INVALIDO')} tokens inválidos o revocados rechazados (24 h)"},
        {"control": "Mínimo privilegio por rol",
         "como": "El operador opera alertas; solo el supervisor ve el SOC y libera sensores",
         "evidencia": f"{eventos('ACCESO_DENEGADO')} accesos denegados por rol (24 h)"},
        {"control": "Doble aprobación (cuatro ojos)",
         "como": "Una alerta roja exige firmas de dos personas distintas antes de emitirse",
         "evidencia": "Regla aplicada en el servidor: la misma persona no puede firmar dos veces (HTTP 409)"},
        {"control": "Microsegmentación de accesos",
         "como": "Sensores solo pueden escribir lecturas; el público solo lee su colonia; la demo usa otra credencial",
         "evidencia": "Cada tipo de cliente tiene su propio mecanismo de autenticación y sus propios endpoints"},
        {"control": "Validación de datos y detección de manipulación",
         "como": "Rangos físicos, saltos imposibles y comparación con sensores vecinos",
         "evidencia": f"{eventos('FUERA_DE_RANGO')} lecturas fuera de rango · {eventos('LECTURA_MANIPULADA')} lecturas manipuladas detectadas (24 h)"},
        {"control": "Monitoreo y respuesta automática",
         "como": "Reglas SIEM R1 y R2 disparan los playbooks SOAR PB-01 y PB-02",
         "evidencia": f"{db.scalar(select(func.count()).select_from(EjecucionPlaybook))} playbooks ejecutados · "
                      f"MTTR {('%.1f ms' % mttr) if mttr is not None else 'sin datos'}"},
    ]
