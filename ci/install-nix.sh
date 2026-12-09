#!/usr/bin/env bash
# Instala Nix (usuario único, sin daemon) para los jobs de CI.
# Extraído de los steps gemelos de ci.yml y cache.yml tras la revisión
# (hallazgos R2-001/R3-002): una sola copia que mantener.
# La explicación de cada rama sigue siendo la del step original.

# `pipefail` no es decorativo: sin el, `curl ... | sh` devuelve el
# estado de `sh` (0) aunque curl no exista o falle, y el instalador
# se traga su propio error. Asi se perdia la instalacion entera en
# silencio y el fallo aparecia dos pasos mas tarde como
# "nix: not found", sin relacion aparente.
set -euo pipefail
if [ "$(id -u)" = "0" ]; then
  HOME_DIR=/root
else
  HOME_DIR="$HOME"
fi
export HOME="$HOME_DIR"
export NIX_INSTALL_DIR="$HOME_DIR/.nix"

# El config debe existir ANTES del instalador: en las imagenes
# single-user de Fedora, Debian y Arch el grupo `nixbld` no existe, y
# la instalacion aborta si intenta usarlo.
mkdir -p "$HOME_DIR/.config/nix"
printf '%s\n' \
  'experimental-features = nix-command flakes' \
  'build-users-group =' \
  'sandbox = true' \
  > "$HOME_DIR/.config/nix/nix.conf"

# El instalador single-user intenta crear /nix con sudo. Las
# imagenes base de los contenedores no traen sudo, y sin el la
# instalacion aborta. Crear el directorio de antemano hace que el
# instalador se lo salte.
if [ "$(id -u)" = "0" ]; then
  mkdir -p /nix && chown root /nix
elif ! command -v sudo >/dev/null 2>&1; then
  apt-get update && apt-get install -y --no-install-recommends sudo
fi

# Las imagenes minimas no traen curl ni xz. Sin curl, la tuberia de
# abajo se traga el fallo y Nix nunca se instala; sin xz, el propio
# instalador aborta al desempaquetar su tarball. Ambos errores
# aparecen lejos de su causa, asi que se resuelven aqui de una vez.
# Se deja un espacio final: la sustitucion de abajo busca "xz " y sin
# el no encontraria el ultimo de la lista.
packages=""
command -v curl >/dev/null 2>&1 || packages="$packages curl ca-certificates "
command -v xz >/dev/null 2>&1 || packages="$packages xz "

if [ -n "$packages" ]; then
  if command -v apt-get >/dev/null 2>&1; then
    # En Debian el descompresor se llama xz-utils, no xz.
    packages="${packages//xz /xz-utils }"
    apt-get update -qq
    # shellcheck disable=SC2086
    apt-get install -y -qq --no-install-recommends $packages
  elif command -v dnf >/dev/null 2>&1; then
    dnf install -y -q $packages
  else
    echo "::error::faltan herramientas basicas: $packages"
    exit 1
  fi
fi

# Solo https: nunca curl sobre http en una imagen de CI.
curl -fsSL --proto '=https' --tlsv1.2 https://nixos.org/nix/install \
  | sh -s -- --no-daemon

# GITHUB_PATH solo afecta a los pasos SIGUIENTES, asi que aqui `nix`
# todavia no esta en el PATH de esta shell: se comprueba la ruta del
# perfil, no `command -v`.
#
# No se exporta HOME por GITHUB_ENV: HOME es una de las variables que
# GitHub no permite redefinir ahi, y hacerlo rompe el procesado del
# entorno de todos los pasos siguientes.
echo "$HOME_DIR/.nix-profile/bin" >> "$GITHUB_PATH"

[ -x "$HOME_DIR/.nix-profile/bin/nix" ] \
  || { echo "::error::nix no quedo instalado en $HOME_DIR"; exit 1; }

