# Limpieza de CI: hallazgos de revisión + cuota de cachés

El humano: "dale hay que arreglar los hallazgos no bloqueantes ya que
quiero tenerlo todo bien". Sobre la unidad fast-ci y la anterior quedaron:

## Specs

S1 — R2-001 (fast-ci): el setup del substituter Cachix estaba duplicado en
`ci.yml` y `cache.yml`. Script compartido `ci/cachix-substituter.sh`.

S2 — El snippet "Instalar Nix" (75 líneas) estaba duplicado idéntico en
ambos workflows (R2-001 de la unidad 26.11). Script compartido
`ci/install-nix.sh`, cuerpo verbatim.

S3 — R2-002/R3-002 (26.11): "Comprobar el sandbox" solo imprimía el valor.
Ahora aserta `sandbox == "true"` o falla el job.

S4 — R2-003 (26.11): `NIXPKGS_REV` era segunda copia del pin. El rev del
CLI de cachix se lee de `flake.lock` (`jq .nodes.nixpkgs.locked.rev`).

S5 — Cuota de `actions/cache` rebasada (11.86 GB de 10 GB; fallos
"Failed to restore: tar exit 2"). `/nix/store` sale de `actions/cache` en
ambos workflows: el substituter de Cachix lo cubre. Limpieza manual de 2
cachés viejas ya hecha el 2026-12-09 (quedan ~6.2 GiB). Sin workflow de
limpieza programado: GitHub expulsa por LRU y a los 7 días sin uso; con el
store fuera (~4.3 GB de cargo) la cuota deja de ser un problema.

S6 — R2-002 (fast-ci, comentario `_internal`): ya corregido por el fix del
PR #33 (el comentario actual describe los `crane-*` planos con exactitud).
Sin cambio en esta unidad.

## Tasks

- T1 (S1-S5) — `ci/install-nix.sh` + `ci/cachix-substituter.sh` compartidos;
  workflows los llaman; assert de sandbox; rev desde el lock; sin
  `/nix/store` en `actions/cache`. PR, CI verde, merge, run de caché.

## Log

- L1 — Hallazgos fuente: revisión línea review-48b70014339c80e3 (unidad
  26.11, R2-001 duplicación install, R2-002/R3-002 sandbox, R2-003 doble
  pin) y review-eeac1af6026dadce (fast-ci, R2-001 substituter duplicado,
  R2-002 comentario _internal ya resuelto por PR #33).
- L2 — Evidencia de cuota: captura del humano 2026-12-09 (11.86/10 GB) y
  dos `Failed to restore` en runs reales. Cachés borradas a mano:
  nix-cachix-d19d33d… (1.14 GiB) y nix-ubuntu-24.04-4f7e98d… (1.11 GiB).
- L3 — Revisión del PR #34 (aprobada, lineage review-26cfb900a706a254) dejó
  tres avisos: R2-001 (assert de sandbox duplicado en vez de script
  compartido) y R3-001/R3-002 (clave de caché sin cambiar: los archivos
  viejos con /nix/store seguían restaurables). Se arreglan en el PR #35:
  `ci/check-sandbox.sh` compartido y claves con sufijo 2 (`nix2-`,
  `nix-cachix2-`) en ambos workflows.
- L4 — Aceleración pedida por el humano tras ver 13m16s en el PR #34:
  (a) el job `linux-nix` ya no corre `cargo test` (el perfil dev no se
  cachea en Cachix; la suite la cubre `linux-native`); (b) la fuente Nix
  pasa de árbol completo a `commonCargoSources` + `assets/`, para que los
  cambios de CI/docs no invaliden los crates. Verificado en el código de
  crane fijado: `commonCargoSources` = Cargo.toml/lock + .rs + todo .toml
  (cubre `agent-detection/*.toml` de `include_str!`).
