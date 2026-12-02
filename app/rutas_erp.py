"""
rutas_erp.py - Endpoints del módulo ERP (órdenes de trabajo) y de integración.

- GET  /api/erp/ordenes            lista de órdenes (filtro opcional por estado)
- POST /api/erp/ordenes/{id}/avanzar  ABIERTA -> EN_PROCESO -> CERRADA
- GET  /api/erp/exportar.csv       exportación para cargar en un ERP externo (ej. SAP PM)
"""
import csv
import io

from fastapi import APIRouter, Depends, HTTPException
from fastapi.responses import StreamingResponse
from sqlalchemy import select
from sqlalchemy.orm import Session

from app import erp
from app.database import iso, obtener_db
from app.modelos import Colonia, OrdenTrabajo
from app.seguridad import usuario_actual

router = APIRouter(prefix="/api/erp", tags=["ERP (órdenes de trabajo)"])

ORDEN_PRIORIDAD = {"ALTA": 0, "MEDIA": 1, "BAJA": 2}
ORDEN_ESTADO = {"ABIERTA": 0, "EN_PROCESO": 1, "CERRADA": 2}


def orden_json(ot: OrdenTrabajo, nombres: dict) -> dict:
    return {"id": ot.id, "folio": erp.folio(ot), "tipo": ot.tipo, "origen": ot.origen,
            "colonia_id": ot.colonia_id, "colonia": nombres.get(ot.colonia_id), "sensor_id": ot.sensor_id,
            "descripcion": ot.descripcion, "prioridad": ot.prioridad, "cuadrilla": ot.cuadrilla,
            "estado": ot.estado, "creada": iso(ot.creada), "actualizada": iso(ot.actualizada),
            "cerrada_en": iso(ot.cerrada_en), "responsable": ot.responsable}


def _ordenes(db: Session, limite: int = 100) -> list[OrdenTrabajo]:
    """Abiertas primero, luego por prioridad y las más recientes arriba."""
    filas = db.scalars(select(OrdenTrabajo).order_by(OrdenTrabajo.id.desc()).limit(limite)).all()
    return sorted(filas, key=lambda o: (ORDEN_ESTADO[o.estado], ORDEN_PRIORIDAD[o.prioridad], -o.id))


@router.get("/ordenes")
def listar(estado: str | None = None, db: Session = Depends(obtener_db), _u: dict = Depends(usuario_actual)):
    nombres = {c.id: c.nombre for c in db.scalars(select(Colonia))}
    filas = [o for o in _ordenes(db) if not estado or o.estado == estado.upper()]
    return [orden_json(o, nombres) for o in filas]


@router.post("/ordenes/{orden_id}/avanzar")
def avanzar(orden_id: int, db: Session = Depends(obtener_db), usuario: dict = Depends(usuario_actual)):
    ot = db.get(OrdenTrabajo, orden_id)
    if ot is None:
        raise HTTPException(404, "Orden no encontrada")
    erp.avanzar(db, ot, usuario["usuario"])
    return orden_json(ot, {c.id: c.nombre for c in db.scalars(select(Colonia))})


@router.get("/exportar.csv")
def exportar(db: Session = Depends(obtener_db), _u: dict = Depends(usuario_actual)):
    """Las órdenes en CSV (UTF-8 con BOM para que Excel respete los acentos)."""
    nombres = {c.id: c.nombre for c in db.scalars(select(Colonia))}
    salida = io.StringIO()
    salida.write("﻿")
    escritor = csv.writer(salida)
    campos = ["folio", "tipo", "prioridad", "estado", "colonia", "sensor_id", "cuadrilla",
              "descripcion", "origen", "creada", "cerrada_en", "responsable"]
    escritor.writerow(campos)
    for ot in _ordenes(db, limite=1000):
        fila = orden_json(ot, nombres)
        # Evita "inyección de fórmulas" en Excel: ningún valor puede empezar con = + - @
        escritor.writerow(["'" + str(v) if str(v)[:1] in "=+-@" else ("" if v is None else v)
                           for v in (fila[c] for c in campos)])
    return StreamingResponse(iter([salida.getvalue()]), media_type="text/csv; charset=utf-8",
                             headers={"Content-Disposition": "attachment; filename=termomid_ordenes.csv"})
