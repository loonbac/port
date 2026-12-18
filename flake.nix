# Empaquetado y distribución de PORT.
#
# Este flake produce un binario de PORT instalable en cualquier distribución de
# Linux y macOS, sin compilar a mano.
#
# El punto clave: GPUI enlaza contra xcb y xkbcommon al compilar, y carga
# Wayland y Vulkan por `dlopen` al ejecutar. Si el binario depende de las
# librerías del sistema, no funciona igual en todas las distros. Nix las
# guarda en el store y las mete en el RPATH, así que el resultado es el mismo
# venga de donde venga.
#
# Uso:
#   nix build .#port           # binario en result/bin/port
#   nix run .#port             # compila y ejecuta
#   nix develop -- cargo test  # entorno de desarrollo
#
# El binario de `result/bin/port` también funciona fuera de Nix en cualquier
# distro que tenga una sesión Wayland o X11 y Vulkan.

{
  description = "PORT: Plugin-Oriented Rust Terminal";

  # Fijado al rev exacto que usa el consumidor loon-flakes (rama
  # feat/nixos-26-11), para que `nix build .#port` en CI publique el mismo
  # store path que evalúa el sistema con `inputs.nixpkgs.follows`.
  # Al moverlo, avisar a loon-flakes: si sus revs divergen, la caché no sirve.
  inputs.nixpkgs.url = "github:NixOS/nixpkgs/c8885d2a398f53541d10ffc942829889bb43c941";

  # Crane construye cada crate como derivación propia y reutiliza los
  # artefactos ya compilados (`target/`) entre derivaciones. Con
  # `buildRustPackage` todo el workspace era UNA derivación: cualquier cambio
  # recompilaba las 700+ crates, y como el `actions/cache` de cada rama es
  # aislado, cada PR pagaba la compilación completa (16-22 min por PR).
  # Con Crane, cache.yml publica en Cachix las derivaciones intermedias
  # (dependencias, vendor, artefactos por crate) y un PR nuevo las descarga.
  #
  # Fijado a rev, no a rama: la rama master de crane rompe la API de `lib` de
  # vez en cuando y un PR no debe cambiar de comportamiento por eso.
  inputs.crane.url = "github:ipetkov/crane/5b11710bb76ad7a97764dc630775a89d34d8c019";

  # Los plugins viven en su propio repositorio. Se traen como fuente (no como
  # flake) porque PORT no los consume como paquete, pero sí tiene que construir
  # e instalar el ejecutable compatible junto a su propio binario.
  inputs.port-plugins = {
    url = "github:loonbac/port-plugins";
    flake = false;
  };

  outputs = { self, nixpkgs, crane, port-plugins }:
    let
      lib = (import nixpkgs { system = "x86_64-linux"; }).lib;

      # `x86_64-darwin` no esta en nixpkgs: lo retiraron al dejar de dar soporte
      # a Intel macOS. La cobertura de macOS la da el job nativo del CI.
      systems = [ "x86_64-linux" "aarch64-linux" "aarch64-darwin" ];
      forAllSystems = f:
        lib.genAttrs systems (system: f (import nixpkgs {
          inherit system;
        }));
    in
    {
      packages = forAllSystems (pkgs:
        let
          craneLib = crane.mkLib pkgs;

          # Enlazadas al compilar y cargadas por dlopen al ejecutar.
          # GPUI enlaza de forma explicita contra `libxkbcommon-x11`. En
          # nixpkgs ese `.so` va DENTRO del paquete `libxkbcommon`, asi que no
          # hay un atributo separado que declarar. En Debian, en cambio, si es
          # un paquete aparte: de ahi que el CI lo instale explicitly.
          runtimeLibs = with pkgs; [
            libxcb
            libxkbcommon
            freetype
            wayland
            vulkan-loader
            fontconfig.lib
            stdenv.cc.cc.lib
          ];

          # concatStringsSep trabaja con strings, no con derivaciones: de ahi
          # el `toString` en cada rama.
          libPaths = lib.concatMapStringsSep ":" (p: "${p}/lib") runtimeLibs;
          libNames = lib.concatMapStringsSep " " (p: toString p) runtimeLibs;

          # Ejecutable compatible con la CLI de herdr. Lo llama la aplicación
          # que corre dentro de un panel, así que tiene que quedar junto al
          # binario de PORT: el plugin lo busca ahí primero y de ese modo la
          # intercepción no depende del `PATH` de quien arranca la terminal.
          #
          # Sigue con `buildRustPackage`: es un crate suelto con su propio
          # `Cargo.lock` y su única dependencia es serde_json. Pasarlo a Crane
          # añadiría una cadena de derivaciones para una compilación de segundos.
          portHerdr = pkgs.rustPlatform.buildRustPackage {
            pname = "port-herdr";
            version = "0.1.0";
            # Sólo el crate, no el repositorio entero: el vendorizado es una
            # derivación de salida fija y lee el `Cargo.lock` que encuentra en la
            # raíz de la fuente. Con el repositorio completo leía el lock del
            # workspace, que arrastra dependencias git (y con ellas git, curl y
            # hasta gmp en el cierre), y Nix rechazaba la derivación por
            # referenciar rutas del store. Este crate tiene su propio lock, sin
            # más dependencia que serde_json.
            src = "${port-plugins}/plugins/herdr-cli";
            cargoHash = "sha256-tbnx+2iqoy1gIRojEOaSBWtCpHKytB9I8c0J6VZcEQ0=";
            meta = {
              description = "Compatible herdr CLI that reports panel state to PORT";
              license = lib.licenses.mit;
              mainProgram = "port-herdr";
              platforms = lib.platforms.unix;
            };
          };

          # Fuente del workspace, acotada a lo que Cargo necesita
          # (`commonCargoSources`: .rs, Cargo.toml/lock y todo .toml — incluye
          # los `assets/agent-detection/*.toml` que se incrustan con
          # `include_str!`) más `assets/` del repo, que el `installPhase`
          # instala (desktop, iconos) y ese filtro descartaría. Acotar la
          # fuente importa: con el árbol entero, un cambio solo de CI/docs
          # cambiaba el hash del source y recompilaba los crates propios en
          # local/remoto en vez de sustituirlos desde Cachix.
          src = lib.fileset.toSource {
            root = ./.;
            fileset = lib.fileset.union
              (craneLib.fileset.commonCargoSources ./.)
              (lib.fileset.fileFilter (_: true) ./assets);
          };

          # GPUI 0.2.2 ignora `VK_ERROR_OUT_OF_DATE_KHR` al redimensionar y la
          # ventana queda congelada; el arreglo vive en `scripts/patch-gpui.py`
          # (parchea `blade-graphics` y `gpui`). Con `buildRustPackage` el
          # script corría una vez sobre `/build`; con Crane hay una derivación
          # por crate vendorizado, así que el parche se aplica en la derivación
          # de cada crate afectado. Se aplica en el vendor: los artefactos ya
          # compilados que se cachean salen del mismo código parcheado.
          #
          # El script reconoce el crate por el nombre de un directorio ANCESTRO
          # (`"blade-graphics" in root`), no por el archivo: dentro de la
          # derivación del crate ese ancestro no existe. Por eso se parchea
          # sobre una copia en un directorio temporal con el nombre del crate y
          # se devuelve el resultado al `sourceRoot` original.
          patchGpuiCrate = pname: drv: drv.overrideAttrs (old: {
            nativeBuildInputs = (old.nativeBuildInputs or [ ]) ++ [ pkgs.python3 ];
            postPatch = (old.postPatch or "") + ''
              patchRoot=$(mktemp -d)
              cp -a . "$patchRoot/${pname}"
              python3 ${./scripts/patch-gpui.py} "$patchRoot"
              cp -a "$patchRoot/${pname}/." .
              rm -rf "$patchRoot"
              # Si el archivo objetivo no estaba, el script avisa pero no falla:
              # aquí sí es un error. Se exige el parche en el código instalado.
              ${if pname == "blade-graphics" then ''
                grep -rq 'pub image_index' src/vulkan/mod.rs \
                  || { echo "error: blade-graphics sin parchear"; exit 1; }
              '' else ''
                grep -rq 'frame.image_index.is_none()' src/ \
                  || { echo "error: gpui sin parchear"; exit 1; }
              ''}
            '';
          });

          # Dependencias de terceros (crates.io + los dos checkouts git de
          # port-plugins). Es la derivación que hace reutilizable la caché: su
          # entrada es `Cargo.lock`, no el código de PORT.
          cargoVendorDir = craneLib.vendorCargoDeps {
            inherit src;
            outputHashes = {
              # Mismos hashes que usaba `cargoLock.outputHashes`: el vendor es
              # el checkout completo del repositorio en la revision que fija
              # Cargo.lock, descargado con el mismo `fetchgit` (con submódulos).
              # Al mover esa revision hay que actualizarlos con el valor que
              # reporte el build. Las claves son la fuente completa del lock
              # (`p.source`), no el nombre del paquete: es lo que usa
              # `vendorGitDeps` para buscarlas.
              "git+https://github.com/loonbac/port-plugins.git?branch=master#5cfdfd843f71ab0b12a5c108bc52c19bd7230b6f" =
                "sha256-6cGooFEQY1w+7XSKfB2B5XFQToSAosybAUQ4jW+qz+g=";
              "git+https://github.com/loonbac/port-plugins.git?rev=58fbf45597784d65513737552c7c385be4e82d62#58fbf45597784d65513737552c7c385be4e82d62" =
                "sha256-CPO0NSGc3UUBB9is8E7Tx2lQ1FGV9DwewdkXucewLJk=";
            };
            overrideVendorCargoPackage = p: drv:
              if p.name == "gpui" || p.name == "blade-graphics"
              then patchGpuiCrate p.name drv
              else drv;
          };

          # Común a todas las derivaciones de la cadena. Las variables de
          # enlazado son las mismas en todas: si difieren, cambian las
          # huellas de cargo y los artefactos cacheados no se reutilizan.
          commonArgs = {
            inherit src cargoVendorDir;
            pname = "port";
            # Fuente única de versión: se toma del Cargo.toml del workspace para
            # evitar que el nombre en el store de Nix difiera de la versión real.
            version = (builtins.fromTOML (builtins.readFile ./Cargo.toml)).workspace.package.version;

            # El sandbox de Nix no lee el shell.nix del repo, asi que las
            # variables de enlazado se declaran aqui. Si el binario no enlaza
            # dentro del sandbox, tampoco enlazara fuera.
            LIBRARY_PATH = libPaths;
            RUSTFLAGS = lib.concatMapStringsSep " " (p:
              "-C link-arg=-Wl,-rpath,${p}/lib") runtimeLibs;
            PKG_CONFIG_PATH = lib.makeSearchPath "lib/pkgconfig" runtimeLibs;

            nativeBuildInputs = (with pkgs; [
              pkg-config
              cmake
              nasm
              python3
              fontconfig
              harfbuzz
              patchelf
            ]) ++ runtimeLibs;

            # portable-pty resuelve el cwd por defecto a traves de $HOME. El
            # sandbox de Nix deja esa variable en un directorio temporal que
            # luego borra, y el PTY falla con ENOENT al arrancar el shell.
            # Se declara y se crea en `preConfigure` (no en `preBuild`):
            # `buildDepsOnly` corre configure pero ignora los hooks de build
            # del llamador, y ahí también compila portable-pty.
            HOME = "/tmp/port-home";
            preConfigure = ''
              mkdir -p "$HOME"
            '';

            # `doCheck` queda desactivado a proposito: casi toda la suite de
            # term-core arranca un PTY de verdad, y el sandbox de Nix no monta
            # /dev/ptmx, asi que los tests de sesion fallarian por el entorno y
            # no por el codigo. La suite completa corre en GitHub Actions, donde
            # si hay PTY.
            doCheck = false;
          };

          # Paso 1: sólo las dependencias de terceros, con la fuente
          # "dummificada" (Cargo.toml/Cargo.lock, sin código). Su entrada es
          # Cargo.lock, así que sobrevive a cualquier cambio de código.
          #
          # `--exclude port` es obligatorio aquí: las dependencias git de los
          # plugins (`port-plugin-herdr`, `port-plugin-smooth-cursor`) son
          # dependencias SÓLO del binario `port`, y cada una `use port_term_core::
          # frame` y `port_term_core::pty`. En esta derivación las crates del
          # workspace son stubs vacíos generados por `mkDummySrc`, así que
          # compilar los plugins aquí falla con "unresolved import
          # port_term_core::frame". Como no son dependencias de
          # term-core/plugin-sdk/plugin-api, excluir el binario las deja fuera
          # del grafo: se compilan en `binArtifacts` (contra las fuentes reales)
          # y quedan cacheadas ahí. Sigue siendo la derivación barata que
          # depende sólo de Cargo.lock: las deps de los tres crates del
          # workspace se siguen cacheando completas.
          depsArtifacts = craneLib.buildDepsOnly (commonArgs // {
            cargoExtraArgs = "--locked --workspace --exclude port";
          });

          # Pasos 2..N: una derivación por crate del workspace, encadenadas por
          # `cargoArtifacts`. Cambiar `term-core` sólo invalida los artefactos
          # de term-core y de quien dependa de él; el resto se descarga.
          crateArgs = extra: commonArgs // { cargoArtifacts = depsArtifacts; doCheck = false; } // extra;

          termCoreArtifacts = craneLib.cargoBuild (crateArgs {
            pname = "port-term-core";
            cargoExtraArgs = "--locked -p port-term-core";
          });

          pluginSdkArtifacts = craneLib.cargoBuild (crateArgs {
            pname = "port-plugin-sdk";
            cargoExtraArgs = "--locked -p port-plugin-sdk";
            cargoArtifacts = termCoreArtifacts;
          });

          pluginApiArtifacts = craneLib.cargoBuild (crateArgs {
            pname = "port-plugin-api";
            cargoExtraArgs = "--locked -p port-plugin-api";
            cargoArtifacts = pluginSdkArtifacts;
          });

          binArtifacts = craneLib.cargoBuild (crateArgs {
            pname = "port-bin";
            cargoExtraArgs = "--locked -p port";
            cargoArtifacts = pluginApiArtifacts;
          });

          # Paso final: empaquetado a partir de los artefactos del binario, así
          # que la compilación aquí es un no-op (todo viene de la caché).
          port = craneLib.buildPackage (commonArgs // {
            cargoArtifacts = binArtifacts;

            postInstall = ''
              install -Dm755 ${portHerdr}/bin/port-herdr $out/bin/port-herdr
              install -Dm644 assets/port.desktop $out/share/applications/port.desktop
              install -Dm644 assets/icon-256.png $out/share/icons/hicolor/256x256/apps/port-terminal.png
              install -Dm644 assets/icon-256.png $out/share/icons/hicolor/256x256/apps/port.png
              install -Dm644 assets/icon-256.png $out/share/pixmaps/port-terminal.png
              install -Dm644 assets/icon-256.png $out/share/pixmaps/port.png
            '';

            # `RUSTFLAGS` solo llega al binario principal. Las .so que cargo
            # baja (blade-graphics, gpu-alloc) tambien abren Wayland y Vulkan por
            # dlopen, asi que necesitan las rutas en su propio RPATH. Sin esto
            # el binario compila bien pero al arrancar falla con NoWaylandLib.
            #
            # Se usa `--add-rpath` en vez de `--set-rpath`: `--set-rpath` destruia
            # el RPATH previo de stdenv (glibc y gcc) y el binario en NixOS no
            # podia encontrar ni libgcc_s ni libfontconfig en runtime. Sin fuentes,
            # la terminal abria una ventana vacia solo con el bloque del cursor.
            postFixup = ''
              for l in ${libNames}; do
                patchelf --add-rpath "$l/lib:$out/lib" \
                  $out/lib/*.so* 2>/dev/null || true
              done
              patchelf --add-rpath "${libPaths}:$out/lib" "$out/bin/port"
            '';

            meta = {
              description = "PORT: Plugin-Oriented Rust Terminal";
              longDescription = ''
                Terminal emulator written in Rust on GPUI, with a plugin system
                where any core behaviour can be replaced without touching the
                core.
              '';
              license = lib.licenses.mit;
              mainProgram = "port";
              platforms = lib.platforms.unix;
            };
          });
        in
        {
          inherit port;
          port-herdr = portHerdr;
          default = port;

          # Artefactos intermedios publicados por `cache.yml`: son lo que hace
          # rápida la build de un PR (dependencias y crates sin cambios se
          # descargan de Cachix). Van planos con prefijo `crane-` porque los
          # valores de `packages.<system>` deben ser derivaciones: un attrset
          # anidado (`_internal`) hace fallar a `nix flake check`.
          crane-depsArtifacts = depsArtifacts;
          crane-termCoreArtifacts = termCoreArtifacts;
          crane-pluginSdkArtifacts = pluginSdkArtifacts;
          crane-pluginApiArtifacts = pluginApiArtifacts;
          crane-binArtifacts = binArtifacts;
        });

      # Verificación hermética del workspace (`nix flake check`).
      #
      # Se deriva del paquete `port` para heredar todo el cableado de librerías
      # de GPU (libxcb, libxkbcommon, wayland, vulkan-loader, etc.), variables
      # de enlazado, el vendor y los artefactos ya compilados, evitando
      # duplicar dependencias.
      #
      # No ejecuta el `installPhase` del paquete ni postFixup (no tiene sentido
      # empaquetar un binario para un check). `buildPhase` se desactiva para no
      # compilar en modo release antes de que `cargo test --workspace` compile
      # en modo test.
      checks = forAllSystems (pkgs: {
        default = self.packages.${pkgs.stdenv.hostPlatform.system}.port.overrideAttrs (oldAttrs: {
          pname = "${oldAttrs.pname or "port"}-check";
          buildPhase = "true";
          doCheck = true;
          checkPhase = ''
            runHook preCheck
            cargo test --workspace
            runHook postCheck
          '';
          installPhase = ''
            touch $out
          '';
          postInstall = "true";
          dontFixup = true;
        });
      });

      apps = forAllSystems (pkgs: {
        default = {
          type = "app";
          program = "${self.packages.${pkgs.stdenv.hostPlatform.system}.port}/bin/port";
        };
      });

      devShells = forAllSystems (pkgs:
        let
          # GPUI enlaza de forma explicita contra `libxkbcommon-x11`. En
          # nixpkgs ese `.so` va DENTRO del paquete `libxkbcommon`, asi que no
          # hay un atributo separado que declarar. En Debian, en cambio, si es
          # un paquete aparte: de ahi que el CI lo instale explicitly.
          runtimeLibs = with pkgs; [
            libxcb
            libxkbcommon
            freetype
            wayland
            vulkan-loader
            fontconfig.lib
            stdenv.cc.cc.lib
          ];
        in {
          default = pkgs.mkShell {
            packages = (with pkgs; [
              cargo
              rustc
              rustfmt
              clippy
              pkg-config
              cmake
              nasm
              python3
              fontconfig
              harfbuzz
            ]) ++ runtimeLibs;

            # Mismas variables que la build, para que `cargo test` dentro del
            # shell enlace igual que el binario publicado.
            LIBRARY_PATH =
              lib.concatMapStringsSep ":" (p: "${p}/lib") runtimeLibs;
            RUSTFLAGS = lib.concatMapStringsSep " " (p:
              "-C link-arg=-Wl,-rpath,${p}/lib") runtimeLibs;
            PKG_CONFIG_PATH = lib.makeSearchPath "lib/pkgconfig" runtimeLibs;

            shellHook = ''
              echo "PORT: shell listo (fonte $(command -v cargo))"
            '';
          };
        });
    };
}
