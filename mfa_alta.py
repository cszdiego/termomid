"""
mfa_alta.py - Alta del segundo factor (MFA) en la app autenticadora del celular.

Muestra, para cada usuario, la clave que se escribe en Google Authenticator o
Microsoft Authenticator ("Agregar cuenta" -> "Introducir clave de configuración",
tipo "Basada en tiempo"), y el enlace otpauth:// equivalente (lo que contendría un código QR).

Uso (con el entorno virtual activado):
    python mfa_alta.py                     # usa el .env local
    python mfa_alta.py --env .env.render   # usa los secretos de la nube (copiados de Render)

IMPORTANTE: lo que imprime es secreto. No lo compartas ni lo subas al repositorio.
"""
import argparse
import os
import sys
from urllib.parse import quote

from dotenv import dotenv_values


def main():
    parser = argparse.ArgumentParser(description="Alta de MFA (TOTP) para los usuarios de TermoMID")
    parser.add_argument("--env", default=".env", help="archivo con MFA_SEMILLA")
    args = parser.parse_args()

    semilla = (dotenv_values(args.env).get("MFA_SEMILLA") or "").strip()
    if not semilla:
        sys.exit(f"No encontré MFA_SEMILLA en {args.env}")
    os.environ["MFA_SEMILLA"] = semilla  # antes de importar la app, para que use esta semilla

    from app.seguridad import secreto_totp

    print(f"Secretos MFA derivados de {args.env}\n")
    for usuario in ("operador", "supervisor"):
        secreto = secreto_totp(usuario)
        agrupado = " ".join(secreto[i:i + 4] for i in range(0, len(secreto), 4))
        uri = (f"otpauth://totp/{quote('TermoMID:' + usuario)}?secret={secreto}"
               f"&issuer=TermoMID&algorithm=SHA1&digits=6&period=30")
        print(f"Usuario: {usuario}")
        print(f"  Clave para la app: {agrupado}")
        print(f"  Enlace otpauth:    {uri}\n")


if __name__ == "__main__":
    main()
