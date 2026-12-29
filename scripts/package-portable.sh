#!/usr/bin/env bash
# Empaqueta PORT (Blood, `port.ui.main.main`) como tarball portable Linux
# x86_64 auto-contenido: bin/port + lib/ con las librerías no-glibc resueltas
# (vendorizadas primero, luego el sistema vía ldconfig) y rpath $ORIGIN, más
# share/ con el .desktop y el ícono. No requiere nix ni instalar nada del
# sistema salvo un ICD de Vulkan (driver del sistema) y glibc >= 2.38.
#
# Uso:  scripts/package-portable.sh [SALIDA.tar.gz]
#       Salida por defecto: dist/port-<version>-linux-x86_64.tar.gz
# Entorno:
#   PORTABLE_BIN  binario ya construido a empaquetar (alias: BLOOD_BIN; si
#                 no se pasa, se construye con scripts/build-blood.sh)
#   PORTABLE_ALLOW_NIXSTORE=1   permite resolver librerías desde /nix/store
#                 (sube el baseline de glibc al de esta máquina; por defecto
#                 se rechaza para que el tarball sea el de la distro de CI)
#
# Requiere: patchelf, readelf, ldconfig, tar (errores con hints si faltan).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# shellcheck source=scripts/version.sh
source "$ROOT/scripts/version.sh"

OUT="${1:-$ROOT/dist/port-${PORT_VERSION}-linux-x86_64.tar.gz}"
case "$OUT" in
  /*) ;;
  *) OUT="$ROOT/$OUT" ;;
esac

for tool in patchelf readelf ldconfig tar; do
  if ! command -v "$tool" >/dev/null 2>&1; then
    echo "falta $tool en PATH; instalalo con tu gestor de paquetes:" >&2
    echo "  Debian/Ubuntu: sudo apt install patchelf binutils libc-bin tar" >&2
    echo "  Fedora:        sudo dnf install patchelf binutils glibc tar" >&2
    echo "  Arch:          sudo pacman -S patchelf binutils glibc tar" >&2
    exit 1
  fi
done

VENDOR_LIBS="$ROOT/blood/vendor/ui/pkg/ui/linux/third_party/libs"
PKG_NAME="port-${PORT_VERSION}-linux-x86_64"

STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT
PKG="$STAGE/$PKG_NAME"
mkdir -p "$PKG/bin" "$PKG/lib" \
  "$PKG/share/applications" \
  "$PKG/share/icons/hicolor/256x256/apps" \
  "$PKG/share/pixmaps"

# --- Binario -----------------------------------------------------------------
BIN_SRC="${PORTABLE_BIN:-${BLOOD_BIN:-}}"
if [ -z "$BIN_SRC" ]; then
  BIN_SRC="$STAGE/port-build"
  "$ROOT/scripts/build-blood.sh" "$BIN_SRC"
fi
cp -aL "$BIN_SRC" "$PKG/bin/port"
chmod +x "$PKG/bin/port"
# Sidecar del host junto al binario: sin él el gate de hash de las dylibs hot
# degrada a solo-schema y una imagen vieja puede crashear al primer tick.
SIDECAR_SRC="$BIN_SRC.state-abi.json"
if [ -f "$SIDECAR_SRC" ]; then
  cp -aL "$SIDECAR_SRC" "$PKG/bin/port.state-abi.json"
else
  echo "aviso: no se encontró $SIDECAR_SRC; el tarball queda sin sidecar de host" >&2
fi
# Un binario construido por Nix trae el intérprete parcheado al store: el
# tarball no arrancaría fuera de Nix. Se rechaza salvo ALLOW explícito.
INTERP="$(readelf -l "$PKG/bin/port" 2>/dev/null | grep Requesting | awk -F'interpreter: ' '{print $2}' | tr -d '] ' | head -1)"
case "$INTERP" in /nix/store/*) [ "${PORTABLE_ALLOW_NIXSTORE:-0}" = "1" ] || { echo "el binario trae intérprete del store de nix ($INTERP): reconstruilo con scripts/build-blood.sh o exportá PORTABLE_ALLOW_NIXSTORE=1" >&2; exit 1; } ;; esac

# --- Librerías bundleadas -----------------------------------------------------
# Sonames no-glibc que necesita el binario (directas + transitivas): las
# excluidas a propósito son las del sistema glibc (libc, libm, libdl,
# libpthread, ld-linux, libgcc_s).
SONAMES=(
  libwayland-client.so.0
  libxkbcommon.so.0
  libxcb.so.1
  libxcb-randr.so.0
  libharfbuzz.so.0
  libfontconfig.so.1
  libfreetype.so.6
  libffi.so.8
  libXau.so.6
  libXdmcp.so.6
  libglib-2.0.so.0
  libgraphite2.so.3
  libexpat.so.1
  libz.so.1
  libbz2.so.1
  libpng16.so.16
  libbrotlidec.so.1
  libbrotlicommon.so.1
  libpcre2-8.so.0
  libvulkan.so.1
)

resolve_lib() {
  local soname="$1" f candidate dir
  # 1) Vendorizadas: match por SONAME interno (el nombre de archivo es el dev).
  for f in "$VENDOR_LIBS"/*.so; do
    [ -f "$f" ] || continue
    if [ "$(readelf -d "$f" 2>/dev/null | grep SONAME | sed -n 's/.*\[\(.*\)\].*/\1/p' | head -1)" = "$soname" ]; then
      echo "$f"
      return 0
    fi
  done
  # 2) Sistema vía ldconfig.
  candidate="$(ldconfig -p 2>/dev/null | awk -v s="$soname" '($1 == s || (s == "libbz2.so.1" && $1 == "libbz2.so.1.0")) && $2 ~ /x86-64/ {print $NF; exit}')"
  if [ -n "$candidate" ]; then
    echo "$candidate"
    return 0
  fi
  # 3) Directorios de librerías del entorno (p. ej. NIX_LD_LIBRARY_PATH en un
  #    nix shell, donde el ldconfig de nixpkgs no siempre tiene caché usable).
  if [ -n "${NIX_LD_LIBRARY_PATH:-}" ]; then
    local IFS=:
    for dir in $NIX_LD_LIBRARY_PATH; do
      if [ -f "$dir/$soname" ]; then echo "$dir/$soname"; return 0; fi
    done
  fi
  # 4) Rutas estándar de las distros (y el perfil del sistema en NixOS).
  for dir in /usr/lib/x86_64-linux-gnu /usr/lib64 /usr/lib /lib/x86_64-linux-gnu /run/current-system/sw/lib /run/opengl-driver/lib; do
    if [ -f "$dir/$soname" ]; then echo "$dir/$soname"; return 0; fi
  done
  # 4b) Match por SONAME dentro de las rutas estándar (p. ej. libbz2.so.1.0
  #     de Ubuntu, sin symlink -dev): cubre lo que ldconfig no liste.
  for dir in /usr/lib/x86_64-linux-gnu /usr/lib64 /usr/lib /lib/x86_64-linux-gnu /run/current-system/sw/lib /run/opengl-driver/lib; do
    [ -d "$dir" ] || continue
    for f in "$dir"/*.so*; do
      [ -f "$f" ] || continue
      actual="$(readelf -d "$f" 2>/dev/null | grep SONAME | sed -n 's/.*\[\(.*\)\].*/\1/p' | head -1)"
      if [ "$actual" = "$soname" ] || { [ "$soname" = "libbz2.so.1" ] && [ "$actual" = "libbz2.so.1.0" ]; }; then echo "$f"; return 0; fi
    done
  done
  # 5) Store de nix (solo dev machines con PORTABLE_ALLOW_NIXSTORE=1): el
  #    ldconfig de nixpkgs no siempre tiene caché usable fuera de un build.
  if [ "${PORTABLE_ALLOW_NIXSTORE:-0}" = "1" ]; then
    local pat f
    case "$soname" in
      libpng16.so.16) pat='*libpng*/lib/'"$soname" ;;
      libbrotlidec.so.1|libbrotlicommon.so.1) pat='*brotli*/lib/'"$soname" ;;
      libpcre2-8.so.0) pat='*pcre2*/lib/'"$soname" ;;
      libvulkan.so.1) pat='*vulkan-loader*/lib/'"$soname" ;;
      libffi.so.8) pat='*libffi-*/lib/'"$soname" ;;
      libXau.so.6) pat='*libxau-*/lib/'"$soname" ;;
      libXdmcp.so.6) pat='*libxdmcp-*/lib/'"$soname" ;;
      libglib-2.0.so.0) pat='*glib-*/lib/'"$soname" ;;
      libgraphite2.so.3) pat='*graphite2-*/lib/'"$soname" ;;
      libexpat.so.1) pat='*expat-*/lib/'"$soname" ;;
      libz.so.1) pat='*zlib-*/lib/'"$soname" ;;
      libbz2.so.1) pat='*bzip2*/lib/libbz2.so.1.0*' ;;
      *) pat='*/lib/'"$soname" ;;
    esac
    for f in /nix/store/$pat; do
      if [ -f "$f" ]; then echo "$f"; return 0; fi
    done
  fi
  return 1
}

missing=0
for soname in "${SONAMES[@]}"; do
  src="$(resolve_lib "$soname" || true)"
  if [ -z "$src" ]; then
    echo "no se encontró la librería $soname (ni vendorizada ni en el sistema)" >&2
    missing=1
    continue
  fi
  resolved="$(readlink -f "$src" 2>/dev/null || echo "$src")"
  case "$resolved" in
    /nix/store/*)
      if [ "${PORTABLE_ALLOW_NIXSTORE:-0}" != "1" ]; then
        echo "la librería $soname resuelve a $resolved (store de nix): el tarball" >&2
        echo "quedaría atado al glibc de esta máquina. Empaquetá en un entorno" >&2
        echo "genérico (CI Ubuntu) o exportá PORTABLE_ALLOW_NIXSTORE=1." >&2
        exit 1
      fi
      ;;
  esac
  cp -aL "$src" "$PKG/lib/$soname"
  # Verificación: el SONAME interno de la copia debe ser el pedido (un
  # resolver roto copió una vez libxcb disfrazada de libXau).
  actual="$(readelf -d "$PKG/lib/$soname" 2>/dev/null | grep SONAME | sed -n 's/.*\[\(.*\)\].*/\1/p' | head -1)"
  if [ -n "$actual" ] && [ "$actual" != "$soname" ]; then
    if [ "$soname" = "libbz2.so.1" ] && [ "$actual" = "libbz2.so.1.0" ]; then
      # Ubuntu/Debian: SONAME libbz2.so.1.0; el DT_NEEDED puede ser cualquiera
      # de los dos nombres según cómo enlazó freetype, así que van ambos.
      ln -s "$soname" "$PKG/lib/$actual"
    else
      echo "la copia de $soname desde $src tiene SONAME $actual" >&2
      exit 1
    fi
  fi
done
[ "$missing" -eq 0 ] || exit 1

# libwgpu_native.so no tiene SONAME: se copia tal cual, con su nombre de archivo.
cp -aL "$VENDOR_LIBS/libwgpu_native.so" "$PKG/lib/libwgpu_native.so"

# --- Desktop e íconos ----------------------------------------------------------
cp -a "$ROOT/assets/port.desktop" "$PKG/share/applications/port.desktop"
cp -a "$ROOT/assets/icon-256.png" "$PKG/share/icons/hicolor/256x256/apps/port.png"
cp -a "$ROOT/assets/icon-256.png" "$PKG/share/pixmaps/port.png"

# --- rpath $ORIGIN --------------------------------------------------------------
# Las copias desde el store de nix llegan read-only (444): patchelf necesita escribir.
chmod u+w "$PKG/bin/port" "$PKG"/lib/*.so*
patchelf --set-rpath '$ORIGIN/../lib' "$PKG/bin/port"
for f in "$PKG"/lib/*.so*; do
  [ -f "$f" ] || continue
  patchelf --set-rpath '$ORIGIN' "$f"
done

# --- Autochequeo: sin LD_LIBRARY_PATH no debe faltar ninguna librería ----------
LDD_BIN="$(env -u LD_LIBRARY_PATH ldd "$PKG/bin/port" 2>/dev/null || true)"
LDD_WGPU="$(env -u LD_LIBRARY_PATH ldd "$PKG/lib/libwgpu_native.so" 2>/dev/null || true)"
if [ -z "$LDD_BIN" ] || [ -z "$LDD_WGPU" ]; then echo "error: ldd no pudo analizar el binario o libwgpu_native.so empaquetados" >&2; exit 1; fi
LDD_OUT="$LDD_BIN
$LDD_WGPU"
# libvulkan entra por dlopen de libwgpu_native (no aparece en ldd del binario):
# se verifica por presencia + SONAME dentro del bundle.
if [ ! -f "$PKG/lib/libvulkan.so.1" ] || [ "$(readelf -d "$PKG/lib/libvulkan.so.1" 2>/dev/null | grep SONAME | sed -n 's/.*\[\(.*\)\].*/\1/p' | head -1)" != "libvulkan.so.1" ]; then
  echo "error: libvulkan.so.1 ausente o con SONAME incorrecto en el bundle" >&2
  exit 1
fi
if printf '%s\n' "$LDD_OUT" | grep -q "not found"; then
  echo "error: quedan librerías sin resolver tras empaquetar:" >&2
  printf '%s\n' "$LDD_OUT" | grep "not found" >&2 || true
  exit 1
fi
for soname in "${SONAMES[@]}" libwgpu_native.so; do
  line="$(printf '%s\n' "$LDD_OUT" | grep -F "$soname =>" | head -1 || true)"
  case "$line" in
    *"$PKG/lib/$soname"*|*"/../lib/$soname"*) ;;
    ""|*"not found"*) [ -n "$line" ] && { echo "error: $soname no resolvió dentro del bundle: $line" >&2; exit 1; } ;;
    *) echo "error: $soname resolvió fuera del bundle: $line" >&2; exit 1 ;;
  esac
done

# --- Tarball ---------------------------------------------------------------------
mkdir -p "$(dirname "$OUT")"
TMP_OUT="$OUT.tmp.$$"
trap 'rm -rf "$STAGE"; rm -f "$TMP_OUT"' EXIT
tar --sort=name --owner=0 --group=0 --numeric-owner -czf "$TMP_OUT" -C "$STAGE" "$PKG_NAME"
mv -f "$TMP_OUT" "$OUT"
echo "==> $OUT"
du -h "$OUT"
