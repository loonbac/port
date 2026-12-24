#!/usr/bin/env bash
# Compila el binario de PORT escrito en Blood (`port.ui.main.main`) sin pasar
# por el paquete de Nix (`nix build .#port-blood`), usando la toolchain Blood
# 0.0.19 instalada en la máquina (por defecto `$HOME/.local/blood/blood`, o la
# ruta de `$BLOOD`).
#
# Uso:  scripts/build-blood.sh [SALIDA]
#       SALIDA por defecto: dist/port-blood
#
# Se compila sobre una copia temporal de `blood/` para no dejar `.blood/` en el
# repo. clang y lld salen de `nix shell nixpkgs#clang nixpkgs#lld` si no están
# ya en el PATH (`BLOOD_CC` apunta al clang encontrado).
#
# Entorno en runtime (el binario enlaza contra las libs vendorizadas de
# `blood/vendor/ui/pkg/ui/linux/third_party/libs` y libs de nix):
#   LD_LIBRARY_PATH=<repo>/blood/vendor/ui/pkg/ui/linux/third_party/libs:
#     $(nix eval --raw nixpkgs#wayland)/lib:
#     $(nix eval --raw nixpkgs#libxkbcommon)/lib:
#     $(nix eval --raw nixpkgs#libxcb)/lib:
#     $(nix eval --raw nixpkgs#harfbuzz)/lib:
#     $(nix eval --raw nixpkgs#fontconfig.lib)/lib:
#     $(nix eval --raw nixpkgs#freetype)/lib:
#     $(nix eval --raw nixpkgs#vulkan-loader)/lib:
#     $(nix eval --raw nixpkgs#stdenv.cc.cc.lib)/lib
#   VK_ICD_FILENAMES=/run/current-system/sw/share/vulkan/icd.d/lvp_icd.x86_64.json
#   WAYLAND_DISPLAY=wayland-1 XDG_RUNTIME_DIR=/run/user/1000
# (Un ICD de Vulkan es obligatorio; lavapipe sirve en las máquinas de prueba.)
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="${1:-dist/port-blood}"

# Ruta absoluta para poder cambiar de directorio sin perder el destino.
case "$OUT" in
  /*) ;;
  *) OUT="$ROOT/$OUT" ;;
esac

# clang/lld vía nix shell si no están instalados en el sistema.
if ! command -v clang >/dev/null 2>&1 || ! command -v ld.lld >/dev/null 2>&1; then
  if [ "${BLOOD_BUILD_REEXEC:-0}" = "1" ]; then
    echo "falta clang o ld.lld en PATH (nix shell no los expuso)" >&2
    exit 1
  fi
  if ! command -v nix >/dev/null 2>&1; then
    echo "falta clang/ld.lld y nix no está instalado" >&2
    exit 1
  fi
  export BLOOD_BUILD_REEXEC=1
  exec nix shell nixpkgs#clang nixpkgs#lld -c "$0" "$OUT"
fi

BLOOD_BIN="${BLOOD:-}"
if [ -z "$BLOOD_BIN" ]; then
  if command -v blood >/dev/null 2>&1; then
    BLOOD_BIN="$(command -v blood)"
  else
    BLOOD_BIN="$HOME/.local/blood/blood"
  fi
fi
if [ ! -x "$BLOOD_BIN" ]; then
  echo "blood no encontrado (probé $BLOOD_BIN); exportá BLOOD=/ruta/a/blood" >&2
  exit 1
fi

# Copia de trabajo: Blood crea `.blood/` al lado del workspace.
WORK="$(mktemp -d)"
cp -a "$ROOT/blood" "$WORK/blood"
chmod -R u+w "$WORK/blood"

export HOME="${HOME:-$WORK}"
export BLOOD_CC="$(command -v clang)"
mkdir -p "$(dirname "$OUT")"
TMP_OUT="$OUT.tmp.$$"
trap 'chmod -R u+w "$WORK" 2>/dev/null; rm -rf "$WORK"; rm -f "$TMP_OUT"' EXIT
(
  cd "$WORK/blood/ui"
  "$BLOOD_BIN" build -o "$TMP_OUT" --export-rt --state-type port.hot_plugins.PluginState
)
mv -f "$TMP_OUT" "$OUT"
echo "==> $OUT"
