"""
erp.py - Integración con el sistema empresarial (ERP de operación de Protección Civil).

Los eventos del sistema se convierten en ÓRDENES DE TRABAJO (OT) para las cuadrillas,
igual que en un ERP/MES real (por ejemplo, el módulo de mantenimiento PM de SAP):

  Origen                         -> Tipo de OT
  Alerta emitida                 -> RESPUESTA_ALERTA      (brigada, refugio, llamadas)
  Playbook SOAR PB-01 (intrusión)-> INCIDENTE_SEGURIDAD   (equipo SOC)
  Playbook SOAR PB-02 (sensor)   -> MANTENIMIENTO_SENSOR  (cuadrilla de campo)
  Reporte ciudadano              -> REPORTE_CIUDADANO

Flujo de cada OT: ABIERTA -> EN_PROCESO -> CERRADA (queda quién y cuándo).
Las OT se pueden exportar en CSV para cargarlas en un ERP externo (ver rutas_erp.py).
"""
from fastapi import HTTPException
from sqlalchemy import select
from sqlalchemy.orm import Session

from app.database import ahora
from app.modelos import Colonia, OrdenTrabajo

SIGUIENTE_ESTADO = {"ABIERTA": "EN_PROCESO", "EN_PROCESO": "CERRADA"}


def folio(ot: OrdenTrabajo) -> str:
    """Folio legible de la orden, ej. OT-0007."""
    return f"OT-{ot.id:04d}"


def cuadrilla_para(db: Session, colonia_id: str | None, tipo: str) -> str:
    """Asigna la cuadrilla según el tipo de trabajo y la zona de la ciudad (norte/sur)."""
    if tipo == "INCIDENTE_SEGURIDAD":
        return "Equipo SOC (seguridad)"
    colonia = db.get(Colonia, colonia_id) if colonia_id else None
    zona = "Sur" if colonia and colonia.lat < 20.975 else "Norte"
    if tipo == "MANTENIMIENTO_SENSOR":
        return f"Cuadrilla técnica {zona}"
    return f"Brigada de Protección Civil {zona}"


def crear_orden(db: Session, *, tipo: str, origen: str, descripcion: str, prioridad: str,
                colonia_id: str | None = None, sensor_id: str | None = None) -> OrdenTrabajo:
    """Crea una OT (no hace commit: lo hace quien la llama, junto con el resto de su trabajo)."""
    momento = ahora()
    ot = OrdenTrabajo(tipo=tipo, origen=origen[:40], colonia_id=colonia_id, sensor_id=sensor_id,
                      descripcion=descripcion[:300], prioridad=prioridad,
                      cuadrilla=cuadrilla_para(db, colonia_id, tipo),
                      estado="ABIERTA", creada=momento, actualizada=momento)
    db.add(ot)
    db.flush()  # para tener el id (folio) de inmediato
    return ot


def avanzar(db: Session, ot: OrdenTrabajo, usuario: str) -> OrdenTrabajo:
    """ABIERTA -> EN_PROCESO -> CERRADA."""
    if ot.estado not in SIGUIENTE_ESTADO:
        raise HTTPException(409, f"La orden {folio(ot)} ya está {ot.estado}")
    ot.estado = SIGUIENTE_ESTADO[ot.estado]
    ot.actualizada = ahora()
    ot.responsable = usuario
    if ot.estado == "CERRADA":
        ot.cerrada_en = ot.actualizada
    db.commit()
    return ot


def cerrar_por_origen(db: Session, origen: str, usuario: str) -> None:
    """Cierra las OT abiertas de un origen (ej. al atender el reporte ciudadano que la generó)."""
    for ot in db.scalars(select(OrdenTrabajo).where(OrdenTrabajo.origen == origen,
                                                    OrdenTrabajo.estado != "CERRADA")):
        ot.estado = "CERRADA"
        ot.cerrada_en = ot.actualizada = ahora()
        ot.responsable = usuario
