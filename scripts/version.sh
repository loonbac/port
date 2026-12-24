#!/usr/bin/env bash
# Fuente unica de la version del proyecto.
#
# El workspace Rust (Cargo.toml) se retiro tras la reescritura a Blood; la
# version de Blood vive en `blood/app/src/cli.blood` (`VERSION`) y se replica
# aqui para que los scripts de empaquetado no dependan de Cargo.toml.
#
# Uso:  source scripts/version.sh ; $PORT_VERSION
PORT_VERSION="0.1.13"
: "${PORT_VERSION:?version vacia}"
