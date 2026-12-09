#!/usr/bin/env bash
# Aserta que el sandbox de Nix está activo (hallazgo R2-002/R3-002).
# Compartido por ci.yml y cache.yml: antes el assert estaba duplicado en
# ambos (R2-001 de esta revisión) y antes de eso solo se imprimía el valor.

set -euo pipefail
rm -rf /homeless-shelter 2>/dev/null || true
val="$(nix config show sandbox)"
[ "$val" = "true" ] || { echo "::error::sandbox no activo (sandbox = $val)"; exit 1; }
