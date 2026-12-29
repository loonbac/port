#!/usr/bin/env bash
# Compila el binario de PORT escrito en Blood (`port.ui.main.main`) sin pasar
# por el paquete de Nix (`nix build .#port-blood`), usando la toolchain Blood
# 0.0.26 instalada en la máquina (por defecto `$HOME/.local/blood/blood`, o la
# ruta de `$BLOOD`).
#
# Uso:  scripts/build-blood.sh [SALIDA]
#       SALIDA por defecto: dist/port-blood
#
# Se compila sobre una copia temporal de `blood/` para no dejar `.blood/` en el
# repo. clang/lld se toman del sistema (o de `$BLOOD_CC` si está fijado); si
# faltan y hay nix, se usa `nix shell nixpkgs#clang nixpkgs#lld` como comodidad.
#
# Runtime: la vía recomendada es el tarball portable auto-contenido
# (`scripts/package-portable.sh`), que no necesita instalar nada del sistema
# salvo un ICD de Vulkan. Para correr este binario suelto hacen falta las libs
# del sistema (Debian/Ubuntu: `sudo apt install libwayland-client0
# libxkbcommon0 libxkbcommon-x11-0 libxcb1 libxcb-randr0 libharfbuzz0b
# libfontconfig1 libfreetype6 libvulkan1`) y, solo para `libwgpu_native.so`:
#   LD_LIBRARY_PATH=<repo>/blood/vendor/ui/pkg/ui/linux/third_party/libs
# Un ICD de Vulkan del sistema es obligatorio (los del sistema viven en
# `/usr/share/vulkan/icd.d/*.json`; sin GPU, lavapipe sirve para probar).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="${1:-dist/port-blood}"

# Ruta absoluta para poder cambiar de directorio sin perder el destino.
case "$OUT" in
  /*) ;;
  *) OUT="$ROOT/$OUT" ;;
esac

# clang/lld del sistema (o $BLOOD_CC); nix shell solo como comodidad si hay nix.
have_clang=0; have_lld=0
if [ -n "${BLOOD_CC:-}" ]; then
  # Un BLOOD_CC explícito inválido es error, no se descarta en silencio.
  resolved_cc="$(command -v "${BLOOD_CC}" 2>/dev/null || true)"
  if [ -z "$resolved_cc" ] || [ ! -x "$resolved_cc" ]; then
    echo "BLOOD_CC=${BLOOD_CC} no es un ejecutable válido (¿typo en el nombre o la ruta?)" >&2
    exit 1
  fi
  BLOOD_CC="$resolved_cc"
  have_clang=1
elif command -v clang >/dev/null 2>&1; then
  have_clang=1
fi
command -v ld.lld >/dev/null 2>&1 && have_lld=1
if [ "$have_clang" -eq 0 ] || [ "$have_lld" -eq 0 ]; then
  if [ "${BLOOD_BUILD_REEXEC:-0}" = "1" ]; then
    echo "falta clang o ld.lld en PATH (nix shell no los expuso)" >&2
    exit 1
  fi
  if command -v nix >/dev/null 2>&1; then
    export BLOOD_BUILD_REEXEC=1
    exec nix shell nixpkgs#clang nixpkgs#lld -c "$0" "$OUT"
  fi
  echo "falta clang o ld.lld en PATH; instalalos con tu gestor de paquetes:" >&2
  echo "  Debian/Ubuntu: sudo apt install clang lld" >&2
  echo "    (hace falta clang >= 19 por #embed C23; Ubuntu 24.04 trae clang 18:" >&2
  echo "     instala clang-20 desde apt.llvm.org como en .github/workflows/ci-blood.yml)" >&2
  echo "  Fedora:        sudo dnf install clang lld" >&2
  echo "  Arch:          sudo pacman -S clang lld" >&2
  exit 1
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
export BLOOD_CC="$(command -v "${BLOOD_CC:-clang}")"
mkdir -p "$(dirname "$OUT")"
TMP_OUT="$OUT.tmp.$$"
TMP_SIDECAR="$TMP_OUT.state-abi.json"
trap 'chmod -R u+w "$WORK" 2>/dev/null; rm -rf "$WORK"; rm -f "$TMP_OUT" "$TMP_SIDECAR"' EXIT
(
  cd "$WORK/blood/ui"
  "$BLOOD_BIN" build -o "$TMP_OUT" --export-rt --state-type port.hot_plugins.PluginState
)
mv -f "$TMP_OUT" "$OUT"
# El sidecar del host (<salida>.state-abi.json) es lo que activa el chequeo de
# hash de las dylibs hot; el binario lo busca junto a /proc/self/exe.
if [ -f "$TMP_SIDECAR" ]; then
  mv -f "$TMP_SIDECAR" "$OUT.state-abi.json"
else
  echo "aviso: blood no emitió $TMP_SIDECAR; el binario queda sin sidecar de host" >&2
fi
echo "==> $OUT"
