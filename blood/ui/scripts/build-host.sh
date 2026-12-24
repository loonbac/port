#!/usr/bin/env bash
# Builds the PORT window host so it can load hot dylib plugins: the host is
# linked with --export-rt (exports the Blood runtime so `--emit dylib`
# generations import its @__blood_rt_root root/TLS and share the std.hot
# slot table) and --state-type sharing the prototype's PluginState layout,
# so generations built with
#   blood build <gen> --emit dylib --state-type port.hot_plugins.PluginState
# compare sidecars with the host and carry state across reloads. Mirrors the
# host invocation in hot-plugins/scripts/run-demo.sh. Native build: run on
# nixos-laptop with clang/lld available (nix shell nixpkgs#clang
# nixpkgs#lld).
set -euo pipefail
here="$(cd "$(dirname "$0")/.." && pwd)"
out="${1:-/tmp/port_ui_bin}"
export PATH="$HOME/.local/blood:$PATH"
export BLOOD_CC="$(command -v clang)"
cd "$here"
blood build -o "$out" --export-rt --state-type port.hot_plugins.PluginState
