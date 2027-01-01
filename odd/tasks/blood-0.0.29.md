# Blood 0.0.29 — upgrade de toolchain 0.0.28 → 0.0.29 (un hop)

Trabajo grande de ODD: un solo hop directo, re-vendorización acotada a `pkg/ui` + satélites cambiados, un cambio propio mínimo (`pub layer`), pines y verificación completa. Rama `chore/blood-0.0.29`, un commit de hop + PR único a master. Base: `master` 345324d (incluye LICENSE).

## Specs

S1: "salió una nueva versión de Blood, v0.0.29"
S2: "SOLO deja el plan de actualización detallado de PORT 0.0.28 -> 0.0.29 y preséntale el resumen al usuario en esta sesión. No implementes el upgrade sin aprobación del usuario"
S3: "dale implementalo"

## Tasks

T1 | S1,S2 | Plan verificado contra el archive e81cbcb: alcance (ui 237, abi 6, color 6, motion 9, verify 9; pty/vt/gpu/image 0), patch sites intactos, sin package.blood nuevos; candidatos CStr/from_raw/pub-layer revisados por lectura | inline (sin commit) | —
T2 | S3 | Toolchain 0.0.29 en laptop (/tmp/blood-inv/v0.0.29, sha256 9b79537d…); con `BLOOD_TOOLCHAIN=local`: `blood pkg update`, `blood rewrite --to 0.0.29 --from 0.0.28` preview+`--apply --allow-dirty`, lock cosechado por hash | inline | commit del hop
T3 | S3 | Fix propio: quitar `pub` a `PluginHook.Base`/`PluginHook.Compat` en `blood/hot-plugins/src/compat.blood` (0.0.29 rechaza `pub` en layers) | inline | commit del hop
T4 | S3 | Re-vendor `pkg/ui`+`abi`/`color`/`motion`/`verify` desde archive e81cbcb con parches locales (third_party preservado); NO tocar pty/vt/gpu/image | inline | commit del hop
T5 | S3 | Verificación: check/lint/test en laptop vía dev-pool, demo hot ABI v15, `nix build .#port-blood`, smoke build + ventana en Niri | inline | commit del hop
T6 | S3 | Pines: flake.nix (tool+deps SRI, recibos cosechados), CI, scripts/build-blood.sh, AGENTS.md §0, README, comentarios 0.0.28 en fuentes propias | inline | commit del hop
T7 | S3 | Push + PR único a master, CI verde antes de mergear; assess nativo + verificador independiente; aviso a la sesión vigilante | inline | merge del PR

## Log

L1 — Aviso de la nueva sesión vigilante de Blood (a6c86d5a, reemplaza a f3e7c5b3 desde el 2026-12-31): salió v0.0.29 el 2026-12-31; revisión mínima en `~/.local/share/blood-watch/inbox/v0.0.29/RESUMEN.md`. Solo plan, sin implementar.
L2 — Plan presentado al usuario y a la vigilante (verificado: compat.blood:18/25 únicos `pub layer` propios — confirmado con grep; sitios `from_raw` del vendor pty dentro de funciones que ya declaran `needs { std.os.Libc }`; usos `CStr` propios locales y sin escape, con `Arena` ya en `needs`).
L3 — Usuario: "dale implementalo". Implementación del plan en la rama `chore/blood-0.0.29`.
L4 — Hop implementado y verificado en laptop (toolchain /tmp/blood-inv/v0.0.29, sha256 9b79537d… verificado contra el inbox): re-vendor acotado a pkg/ui+abi/color/motion/verify desde archive e81cbcb (204 *_tests.blood omitidos, third_party/headers+libs preservados, parches reaplicados — diff vs upstream solo en los 3 archivos conocidos; pty/vt/gpu/image intactos, 0 cambios de upstream); `blood pkg update` con `BLOOD_TOOLCHAIN=local` → lock refs/tags/v0.0.29 (image blake3 8aaa27 sin cambio, regex 42f843 y toml e60990 nuevos; lock verificado por sha256 contra el generado por blood); `blood rewrite --to 0.0.29 --from 0.0.28 --apply --allow-dirty` → 0 archivos, 9 notas (regex.CompileOptions/agent_manifest, CStr en firmas extern de loader/sysinfo, from_raw en vendor pty — ninguna rompió: CStr no escapa y los sitios from_raw ya están bajo funciones con `needs { std.os.Libc }`). Fix propio aplicado antes del rewrite: fuera `pub` en `PluginHook.Base`/`PluginHook.Compat` (compat.blood:18,25). `blood check` ok; lint 0 errores (warnings preexistentes); `blood test` 510/511 — único fallo `decode_png` por loader `libwayland-client.so.0` en el laptop: el runner 0.0.29 ya no propaga `LD_LIBRARY_PATH` a los binarios nativos de test (verificado con y sin `nix shell` y con el path de wayland primero); es fallo de entorno, no de aserción — la señal autoritativa es el CI en ubuntu. Demo hot ABI v15: sidecars iguales, hash `662d60f9…`, salida demo idéntica (valida el fix de layers). `nix build .#port-blood` OK en sandbox (store p2v5r2v2…; valida SRI/recibos 0.0.29). Smoke build ok + ventana en Niri (window id 4, screenshot 1902x1002, instancia propia con XDG temporal, fastfetch+kitty+prompt renderizan); rueda en vivo sigue no inyectable sin sudo (misma limitación declarada en 0.0.28). Pines cosechados con pkg fetch en caché fresca (.git-711c9f/b30dae/cf638b, .tag-0a5deb, .ws-1a9962 toml/1c73ab image/d78cea regex).

L5 — CI del PR #96 en rojo y corrección: en ubuntu (`blood test`) el mismo test `decode_png` cayó con el loader sin encontrar `libwgpu_native.so` (510/511): el runner de test de 0.0.29 no propaga `LD_LIBRARY_PATH` a los binarios nativos (en el laptop pasaba igual con `libwayland-client.so.0`; la hoja oficial no documenta el cambio). Corrección en este mismo PR: el step «Validar workspace Blood» de `ci-blood.yml` registra el dir de libs vendorizadas en `/etc/ld.so.conf.d/port-blood-vendor.conf` + `sudo ldconfig`, de modo que el loader resuelve por la caché del sistema sin depender del entorno del proceso de test. No se toca ningún test ni se debilita ninguna aserción: el mismo test corre igual que en 0.0.28.

L6 — Segundo fallo de CI (26s, en `blood check`): el primer fix (`cdc8008`) registraba el dir vendorizado in-situ y `ldconfig` creó symlinks soname dentro del paquete (`libfontconfig.so.1`), que el check de 0.0.29 rechaza («a load reads only a package's own regular files»). Corrección: copiar las libs a `$RUNNER_TEMP/port-libs` (fuera del workspace), registrar esa copia en ld.so.conf.d y recién ahí `sudo ldconfig`. El workspace queda sin symlinks nuevos.
