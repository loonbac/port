# Blood 0.0.30 — upgrade de toolchain 0.0.29 → 0.0.30 (drop-in, sin re-vendor)

Trabajo grande de ODD por tracking, aunque el diff es chico: pines + lock, posible fix del borrow checker nuevo. Rama `chore/blood-0.0.30`, PR único a master. Base: `master` f879996 (0.0.29 + cierres).

## Specs

S1: "salió Blood v0.0.30 (detectada 2027-01-01T05:02:21Z por blood-version-watch; PORT ya está en 0.0.29 tras el merge del PR #96)"
S2: "SOLO haz el plan de actualización detallado 0.0.29 -> 0.0.30 y preséntaselo al usuario en esta sesión; no implementes sin su aprobación"
S3: "APROBADO por el usuario (vía sesión vigilante Ressy): implementa ya tu plan detallado PORT Blood 0.0.29 -> 0.0.30 que presentaste"

## Tasks

T1 | S1,S2 | Plan verificado contra archives e81cbcb/c28f090: 0 cambios en pkg/ui, satélites, pty/vt/gpu, regex/toml/image y std; version.blood solo cambia PATCH 29→30 | inline (sin commit) | —
T2 | S3 | Toolchain 0.0.30 en laptop (sha256 634709a5…); `BLOOD_TOOLCHAIN=local`: pkg update, rewrite --to 0.0.30 (esperado 0 reglas), pkg lock, blood load ., check (borrow checker nuevo = único candidato; fix mecánico de la hoja si marca) | inline | commit del hop
T3 | S3 | lint + test en laptop vía dev-pool; demo hot comparando sidecars contra 662d60f9… (0.0.29) | inline | commit del hop
T4 | S3 | Pines: flake.nix (tool/debs SRI + recibos cosechados), ci-blood.yml (paso ldconfig intacto), scripts, AGENTS.md §0, README, comentarios 0.0.29 | inline | commit del hop
T5 | S3 | nix build .#port-blood en sandbox, smoke build, ventana Niri | inline | commit del hop
T6 | S3 | Push + PR único, merge solo con CI verde; assess nativo ítem 5 + verificador independiente; reply final a la vigilante | inline | merge del PR

## Log

L1 — Aviso de la sesión vigilante (a6c86d5a): v0.0.30 detectada el 2027-01-01; revisión mínima en `~/.local/share/blood-watch/inbox/v0.0.30/RESUMEN.md`. Solo plan.
L2 — Plan detallado presentado al usuario y a la vigilante (verificado por diff de árboles: sin re-vendor; único candidato = borrow checker nuevo).
L3 — Usuario (vía vigilante): "APROBADO por el usuario... implementa ya tu plan detallado PORT Blood 0.0.29 -> 0.0.30". Implementación en `chore/blood-0.0.30`.

L4 — Hop implementado y verificado en laptop (toolchain /tmp/blood-inv/v0.0.30, sha256 634709a5… verificado contra el inbox): SIN re-vendor (diff vs archive e81cbcb: 0 archivos en pkg/ui, abi/color/gpu/motion/verify/vt/pty, regex/toml/image y std — confirmado también porque `git diff` del hop no lista nada bajo `blood/vendor/`); `blood pkg update` con `BLOOD_TOOLCHAIN=local` → lock refs/tags/v0.0.30 con blake3 idénticos (image 8aaa27, regex 42f843, toml e60990 — el contenido no cambió; lock verificado por sha256 8812cf06… contra el generado por blood); `blood rewrite --to 0.0.30 --from 0.0.29 --apply` → 0 archivos, 0 notas; `blood load .` ok; **`blood check` ok — la regla nueva del borrow checker no marcó ningún sitio** (ni propios ni del vendor). lint 0 errores; `blood test` 510/511 (único fallo `decode_png` por loader en el laptop, misma clase de entorno conocida; el CI con ldconfig es la señal autoritativa). Demo hot: sidecars iguales y hash idéntico al de 0.0.29 (`662d60f9…`) — ABI hot sin cambios confirmado, como anticipaba el diff de `version.blood` (solo PATCH 29→30). `nix build .#port-blood` OK en sandbox (store w0y8jl2l…; valida SRI/recibos 0.0.30). Smoke build ok + ventana en Niri (window id 10, screenshot 1902x1002, fastfetch+kitty+prompt; instancia propia con XDG temporal). Rueda en vivo: misma limitación sin sudo, declarada. Recibos cosechados en caché fresca (.git-44f3b6/57e552/a75213, .tag-141c3a, .ws-69ad62 toml/b81763 image/e08359 regex).

L5 — Merge y cierre: PR #98 mergeado a master (merge commit `2c4b60e`; verificado con `origin/master:blood/package.lock` en refs/tags/v0.0.30) con CI verde (`blood / ubuntu-24.04` pass 2m04s, run 53095078160; suite completa en ubuntu, incluido `decode_png` con el paso ldconfig heredado de 0.0.29). Revisión nativa COMPLETA por primera vez en un hop Blood: assess ítem 5 → high; al ser un diff chico (12 paths, ~120 líneas, sin vendor) el START entró en presupuesto (lineage `review-8380808ef0ff628d`, lentes risk+reliability) y cerró **approved** con acknowledgement quemado (`native-approved-acknowledgement-completed`). Verificador independiente (gentle-ai-verify): PASS sin issues sobre `f41090d`; unico advisory: AGENTS.md §0 dice «vendoreados desde v0.0.30» sin re-vendor en este hop — wording aceptado como exacto porque el diff upstream 0.0.29→0.0.30 en vendor es 0 archivos (verificado por diff de árboles). Pendientes fuera del hop (sin cambios): bump de `~/.nixos` directo a master ya en 0.0.30 + `sudo nixos-rebuild switch` (usuario); swap de `~/.local/blood` → 0.0.30 en pc/laptop; rebuild de plugins hot contra el host nuevo (port-plugins; el sidecar no cambió desde 0.0.29); verificaciones en vivo de rueda e issue #27 tras el despliegue.
