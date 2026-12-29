#!/usr/bin/env bash
# Regresión: BLOOD_CC como nombre pelado (clang-20) se resuelve vía PATH;
# un BLOOD_CC explícito inválido (typo) debe fallar, no descartarse en
# silencio ni dejar BLOOD_CC vacío con exit 0. Extrae el bloque have_clang
# real de scripts/build-blood.sh para probarlo sin construir nada.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
src="$root/scripts/build-blood.sh"
snippet="$(sed -n '/^have_clang=0; have_lld=0/,/^fi$/p; /^export BLOOD_CC=/p' "$src")"
d="$(mktemp -d)"
trap 'rm -rf "$d"' EXIT
printf '#!/bin/sh\nexit 0\n' > "$d/clang-20"
chmod +x "$d/clang-20"

out="$(printf '%s\n%s\n' "$snippet" 'echo "$have_clang|${BLOOD_CC:-}"' | env PATH="$d:/usr/bin:/bin" BLOOD_CC=clang-20 bash)"
[ "$out" = "1|$d/clang-20" ] || { echo "FAIL bare-name: $out (esperado 1|$d/clang-20)"; exit 1; }

if printf '%s\n%s\n' "$snippet" 'echo "$have_clang|${BLOOD_CC:-}"' | env PATH="$d:/usr/bin:/bin" BLOOD_CC=no-such-cc bash >/dev/null 2>&1; then
  echo "FAIL typo-nope: aceptado en silencio"
  exit 1
fi

# Con clang del sistema presente, un BLOOD_CC explícito inválido igual falla
# (antes el export quedaba vacío con exit 0 y el build seguía sin compilador).
if printf '%s\n%s\n' "$snippet" 'echo "$have_clang|${BLOOD_CC:-}"' | env PATH="$d:/usr/bin:/bin" BLOOD_CC=typo-nope bash >/dev/null 2>&1; then
  echo "FAIL typo-nope con clang de sistema: aceptado en silencio"
  exit 1
fi

echo "build-blood-cc OK"
