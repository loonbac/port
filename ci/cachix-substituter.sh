#!/usr/bin/env bash
# Añade Cachix loon-flakes como substituter público de lectura.
# Compartido por ci.yml y cache.yml (antes duplicado en ambos).

set -euo pipefail
conf="$HOME/.config/nix/nix.conf"
mkdir -p "$(dirname "$conf")"
printf '%s\n' \
  'extra-substituters = https://loon-flakes.cachix.org' \
  'extra-trusted-public-keys = loon-flakes.cachix.org-1:xsVkmne14tAk2SnsB2PMh9G79tahiPEdytxugEDFoCE=' \
  >> "$conf"
nix config show | grep -E 'substituters|trusted-public-keys'

