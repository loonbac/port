# Publicar port 26.11 en Cachix loon-flakes desde el CI de port

Orden de trabajo de la sesión loon-flakes (repo `loon-flakes`): el CI de port
debe compilar y publicar la derivación exacta que pide un consumidor con
nixpkgs nixos-26.11, para que `nixos-rebuild build` la descargue en vez de
compilarla. Rama de trabajo: `feat/cache-2611`.

## Specs

S1 — nixpkgs de port pasa a nixos-26.11 fijado al rev exacto del consumidor:
"rev c8885d2a398f53541d10ffc942829889bb43c941, 2026-12-05;
narHash sha256-XLk/3XG8HewsCup96zvoSelliDgIY5J/uQJTBHFRLLk=".

S2 — "el CI de port (GitHub Actions) compile y publique la derivación exacta
que pide un consumidor con nixpkgs nixos-26.11@c8885d2
(`port.packages.x86_64-linux.default` con nixpkgs siguiendo ese rev), en la
caché binaria que loon-flakes ya usa (Cachix loon-flakes), de modo que nuestro
build DESCARGUE en vez de compilar".

S3 — "EFICIENCIA (exigencia explícita del humano): nada de compilaciones
redundantes. Solo x86_64-linux. Reutilizar la infra de CI/caché existente;
no duplicar en dos CIs lo mismo si se puede evitar; no romper el CI normal
de port".

S4 — "Si para lograrlo hay que mover el nixpkgs de port al 26.11 o fijar
temporalmente el rev, está autorizado por esta orden (documentarlo en tu
respuesta)".

S5 — Verificación del consumidor: "`nixos-rebuild build --flake .#nixos-pc`
en nixos-pc con nuestro lock: el paquete port debe venir de la caché
(0 compilación local de port)". Cierre con "URL del run de Actions, caché y
derivation path publicado (nix store path del `port` 26.11), decisiones
deliberadas (qué dejaste sin hacer y por qué) y trampas".

S6 — Límites: "El repo loon-flakes: es de esta sesión; cualquier cambio
necesario de nuestro lado lo hacemos aquí". "loon-launch: será una orden
separada, no lo toques". "Sin cambios de comportamiento/API de port".
"Sin permisos nuevos: si hiciera falta un NUEVO destino de publicación,
secreto o credencial que hoy no existe en tu repo, NO lo crees: detén y
repórtalo como bloqueador".

## Tasks

- T1 (S1, S4, S6) — `flake.nix`: `inputs.nixpkgs.url` a nixos-26.11 fijado al
  rev c8885d2; `flake.lock` relockeado a ese rev. Sin tocar `port-plugins`
  (ya coincide: a41de0b en ambos locks). Commit.
- T2 (S2, S3, S6) — `.github/workflows/cache.yml` NUEVO (aditivo, sin tocar
  `ci.yml`): triggers `push[master]` + `workflow_dispatch` (sin `schedule`:
  loon-flakes ya publica a diario; un segundo programado duplicaría builds);
  un solo job en `ubuntu-24.04` (= x86_64-linux); reutiliza el snippet de
  instalación Nix y `actions/cache` existentes; `nix build .#port` y push a
  `loon-flakes` con el secreto EXISTENTE `CACHIX_AUTH_TOKEN`; cachix CLI vía
  nix del propio rev fijado (sin acciones de terceros, respeta el hardening
  `actions/*` del repo). Mismo commit que T1 (cambio acoplado: el workflow
  referencia el rev fijado).
- T3 (S5) — Rama + PR; `workflow_dispatch` sobre la rama para probar el push
  antes del merge; run de master tras el merge; reporte a loon-flakes con
  run URL, store path, decisiones y trampas. Sin commit.

## Log

- L1 — Orden verbatim de loon-flakes (2026-12-09): "compilar port en GitHub
  Actions, de forma eficiente, para no compilarlo en local. [...] loon-flakes
  sube nixpkgs de nixos-26.05 (rev a033e66, 2026-10-13) a nixos-26.11
  (rev c8885d2a398f53541d10ffc942829889bb43c941, 2026-12-05;
  narHash sha256-XLk/3XG8HewsCup96zvoSelliDgIY5J/uQJTBHFRLLk=). Rama:
  feat/nixos-26-11. [...] port se consume como input `github:loonbac/port`
  con `inputs.nixpkgs.follows = "nixpkgs"`; el sistema usa
  `port.packages.x86_64-linux.default` [...] Con el stdenv nuevo cambia el
  store path: en nixos-pc el `nixos-rebuild build` quiere recompilar port
  entero en local."
- L2 — Hallazgo: loon-flakes YA tiene `.github/workflows/cache.yml` que
  publica `.#port` con SU lock (push master + schedule diario + dispatch).
  No cubre la rama feat (solo master), de ahí la necesidad del push
  lado-port hasta que se mergee. Push duplicado posterior = no-op por
  deduplicación de contenido (mismo store path).
- L3 — Decisión: pin de `inputs.nixpkgs.url` al SHA c8885d2 (no a la rama
  flotante `nixos-26.11`): `nix flake update` futuro no puede moverlo por
  accidente; cada bump es un cambio de una línea revisable + relock.
  Sincronizar con el consumidor en cada bump de nixpkgs (trampa: si sus
  revs divergen, el path publicado no sirve).
- L4 — Decisión: `CACHIX_AUTH_TOKEN` ya existe en este repo (2026-10-28);
  no se crea ningún secreto nuevo (S6). Si el push da 403, se reporta como
  bloqueador a loon-flakes en vez de inventar credenciales.
- L5 — Decisión: solo se publica `.#port` (default). `port-herdr` se copia
  DENTRO del output de `port` (postInstall), no es una referencia del
  cierre: no necesita push separado.
