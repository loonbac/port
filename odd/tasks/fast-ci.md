# CI rápido: Crane + substituter Cachix + matriz Nix a 1 leg

El humano publica versiones seguido y los 15-22 min por PR son inaceptables.
Causa raíz: `buildRustPackage` recompila TODAS las crates en una derivación
(una rama nueva no ve la caché de otra por el aislamiento de `actions/cache`
de GitHub) y la matriz `linux-nix` compila la misma derivación 3 veces.

## Specs

S1 — Migrar la build de `.#port` a Crane (input `github:ipetkov/crane`
fijado a rev): cada crate como derivación separada; las dependencias sin
cambios se descargan de Cachix loon-flakes. Objetivo: PRs en ~2-4 min.

S2 — `ci.yml`: job `linux-nix` a 1 leg (`ubuntu-24.04`, sin matriz ni
contenedores). La build Nix es hermética: la distro del runner no cambia la
derivación. El binario portable multi-distro lo sigue cubriendo
`packages.yml` (contenedor Debian 12 + tests en Debian/Ubuntu/Fedora).

S3 — Substituter público de lectura `https://loon-flakes.cachix.org` (+ su
clave pública) en los jobs Nix de `ci.yml` y en `cache.yml`, sin acciones de
terceros (paso shell que añade a `nix.conf`; repo policy: solo `actions/*`).
Sin secretos nuevos: la lectura es pública.

S4 — Sin cambios de comportamiento/API de port. `cache.yml` sigue
publicando `.#port` en cada push a master con el mismo mecanismo.

S5 — TRAMPA ASUMIDA: Crane cambia el grafo de derivaciones → el store path
de `.#port` cambia aunque el nixpkgs sea el mismo. Coordinar con loon-flakes:
tras el merge, su `cache.yml` publica el path nuevo y su sistema lo descarga
(una recompilación o una descarga, después rápido para siempre).

## Tasks

- T1 (S1) — flake.nix: crane como input fijado; `port` (y `port-herdr` si
  aplica) con artefactos por crate; `checks`/`devShells` intactos. Commit.
- T2 (S2, S3) — ci.yml: matriz a 1 leg + paso de substituter; cache.yml:
  paso de substituter. Commits separados de T1. PR, CI verde, merge.
- T3 — Medir y reportar tiempos antes/después por job en el PR.

## Log

- L1 — El humano: "yo voy a publicar nuevas versiones y no deberia durar
  tanto las compilaciones, hay que trabajar en una manera mas rapida".
  Eligió "Crane por crates" entre crane / runner en laptop / nix-solo-master.
- L2 — Evidencia del problema: PR #30 CI 16m42s, PR #31 CI 22m21s, ambos en
  frío por aislamiento de caché entre ramas (`nix-ubuntu-24.04-*` de un PR no
  visible desde otro).
- L3 — Decisión: no publicar builds de PR en Cachix (contaminaría la caché
  con derivaciones sin mergear y los forks no tienen el secreto).
- L4 — Decisión: no `sccache`/Garnix/runner propio en esta unidad (secretos
  o servicios nuevos); Crane usa la infra existente (Nix + Cachix).
- L5 — T1 implementado: `crane` como input fijado a rev
  `5b11710bb76ad7a97764dc630775a89d34d8c019`. La cadena de `.#port` es
  `buildDepsOnly` → `cargoBuild` por crate (`term-core`, `plugin-sdk`,
  `plugin-api`, binario `port`) → `buildPackage`, encadenadas por
  `cargoArtifacts`. `src` sigue con `cleanSourceWith` (no
  `fileset.commonCargoSources`) porque el `installPhase` necesita `assets/`.
  El parche de GPUI se movió de `preBuild` (sobre `/build`) al vendor
  (`overrideVendorCargoPackage` para `gpui` y `blade-graphics`): con una
  derivación por crate ya no hay un `/build` único, y así los artefactos
  cacheados salen del mismo código parcheado.
- L6 — Corregido: las claves de `outputHashes` en `vendorCargoDeps` son la
  fuente completa del lock (`git+https://…?branch=master#<rev>`), no el nombre
  del paquete. Detectado por `nix eval` con dos avisos
  "No output hash provided for git+…".
- L7 — T2 implementado: `ci.yml` `linux-nix` sin matriz ni contenedores (una
  leg `ubuntu-24.04`), `actions/cache` con clave derivada de
  `flake.nix`+`flake.lock`+`Cargo.lock`; paso shell `Substituter Cachix`
  (append a `nix.conf`) en `ci.yml` y `cache.yml`, sin acciones de terceros.
  Clave pública tomada de la API pública de Cachix:
  `loon-flakes.cachix.org-1:xsVkmne14tAk2SnsB2PMh9G79tahiPEdytxugEDFoCE=`.
- L8 — `cache.yml` publica además `packages.<sys>._internal.{depsArtifacts,
  termCoreArtifacts,pluginSdkArtifacts,pluginApiArtifacts,binArtifacts}`: no
  están en el closure de `.#port` (son dependencias de build) y sin
  publicarlas el PR seguiría compilando desde cero. `_internal` es un atributo
  aparte para no ensuciar `packages` público ni `.#port`.
- L9 — Sin verificación local (política de la unidad: nada de `nix build`).
  Validado solo con `nix flake lock`, `nix flake metadata` y `nix eval` de
  `drvPath` de `.#port`, de los cinco intermedios, de `.#checks.default`,
  de `.#devShells.default` y de `.#packages.aarch64-linux.port`. CI es el
  verificador: debe confirmar que la cadena compila de verdad, que el parche
  de GPUI se aplica en el vendor de `gpui`/`blade-graphics` y que el binario
  arranca.
- L10 — `scripts/patch-gpui.py` reconoce el crate por el nombre de un
  directorio ANCESTRO (`"blade-graphics" in root`) y dentro de la derivación
  de un crate vendido ese ancestro no existe. El `postPatch` copia el crate a
  `$TMP/${pname}`, parchea ahí y devuelve el resultado; además falla el build si
  no aparece la marca del parche (`pub image_index` / `frame.image_index.is_none()`),
  porque el script por sí solo sólo avisa. `HOME=/tmp/port-home` se crea en
  `preConfigure` y no en `preBuild`: `buildDepsOnly` corre configure pero
  ignora los hooks de build del llamador.
- L11 — Slice de entrega en un solo PR (431 líneas authored > ~400): T1 y T2
  están acoplados (cache.yml referencia `_internal` de Crane); partirlos
  dejaría un PR intermedio con la matriz 3x compilando la cadena nueva.
- L12 — FALLO EN CI (PR #32, run 48322997528, job linux/nix, derivación
  `port-deps`): `buildDepsOnly` compilaba `port-plugin-herdr` y
  `port-plugin-smooth-cursor` y fallaba con "unresolved import
  `port_term_core::frame`". Causa: `mkDummySrc` sustituye el código de las
  crates del workspace por stubs vacíos, y esos dos plugins son dependencias
  git SÓLO del binario `port` (ver Cargo.lock) que usan `port_term_core::frame`
  y `port_term_core::pty` de verdad; los stubs satisfacen el grafo de cargo
  pero no los símbolos.
  Arreglo: `depsArtifacts` pasa `cargoExtraArgs = "--locked --workspace
  --exclude port"`. Verificado en la fuente de crane del store
  (`lib/buildDepsOnly.nix`): `cargoExtraArgs` se interpola tal cual en las TRES
  invocaciones de la fase de build (`cargoWithProfile check`, `cargoWithProfile
  build`, `cargoWithProfile test`), así que `--exclude` (que exige
  `--workspace`, y se pasa) surte efecto en las tres. Por qué funciona: al
  excluir el binario, los dos plugins git dejan de estar en el grafo de esa
  derivación —no son dependencias de `port-term-core`/`port-plugin-sdk`/
  `port-plugin-api`— y se compilan en `binArtifacts` (`--locked -p port`,
  fuentes reales) quedando cacheados ahí. `depsArtifacts` sigue dependiendo sólo
  de `Cargo.lock`, que es lo que hace reutilizable la caché entre PRs; se pierde
  únicamente cachear las compilaciones de los dos plugins en el paso de deps,
  coste que se paga una vez por cambio de Cargo.lock en `binArtifacts`.
