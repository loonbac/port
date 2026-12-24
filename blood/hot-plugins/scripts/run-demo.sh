#!/usr/bin/env bash
# Builds the hot-plugin host (--export-rt) and two dylib generations
# (--emit dylib --state-type) with the nixos-laptop toolchain, checks their
# state ABI sidecars agree, and runs the demo end to end.
set -euo pipefail
here="$(cd "$(dirname "$0")/.." && pwd)"
workspace="$(cd "$here/.." && pwd)"
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT
nix shell nixpkgs#clang nixpkgs#lld -c bash -c '
set -euo pipefail
export PATH="$HOME/.local/blood:$PATH"
export BLOOD_CC="$(command -v clang)"
cd "'"$workspace"'"
blood build port.hot_plugins.v1.plugin_hook --emit dylib --state-type port.hot_plugins.PluginState -o "'"$out"'/v1.dylib"
blood build port.hot_plugins.v2.plugin_hook --emit dylib --state-type port.hot_plugins.PluginState -o "'"$out"'/v2.dylib"
blood build port.hot_plugins.host.main --export-rt --state-type port.hot_plugins.PluginState -o "'"$out"'/host"
'
cmp "$out/v1.dylib.state-abi.json" "$out/v2.dylib.state-abi.json"
cmp "$out/v1.dylib.state-abi.json" "$out/host.state-abi.json"
echo "state-abi: $(cat "$out/v1.dylib.state-abi.json")"
"$out/host" "$out/v1.dylib" "$out/v2.dylib"
