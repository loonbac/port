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

  # Los plugins viven en su propio repositorio. Se traen como fuente (no como
  # flake) porque PORT no los consume como paquete, pero sí tiene que construir
  # e instalar el ejecutable compatible junto a su propio binario.
  inputs.port-plugins = {
    url = "github:loonbac/port-plugins";
    flake = false;
  };

  outputs = { self, nixpkgs, port-plugins }:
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

          port = pkgs.rustPlatform.buildRustPackage {
            pname = "port";
            # Fuente única de versión: se toma del Cargo.toml del workspace para
            # evitar que el nombre en el store de Nix difiera de la versión real.
            version = (builtins.fromTOML (builtins.readFile ./Cargo.toml)).workspace.package.version;

            # El filtro deja fuera `target/`, `result/` y `dist/`. Sin eso Nix
            # recorre esos arboles y acaba intentando copiar /nix/store desde si
            # mismo: "path /nix/store/ is not in the Nix store".
            src = lib.cleanSourceWith {
              src = ./.;
              name = "port-source";
              filter = path: type:
                let base = lib.baseNameOf (toString path);
                in type == "directory"
                  || !(lib.elem base [ "target" "result" "dist" ]);
            };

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

            buildAndTestSubdir = ".";

            cargoLock = {
              lockFile = ./Cargo.lock;
              outputHashes = {
                # herdr llega como dependencia git (ruta in-process de
                # port-plugins). El vendor es el checkout completo del
                # repositorio, asi que el hash corresponde a la revision que
                # fija Cargo.lock. Al mover esa revision hay que actualizarlo con
                # el valor que reporta el build.
                "port-plugin-herdr-0.1.0" = "sha256-6cGooFEQY1w+7XSKfB2B5XFQToSAosybAUQ4jW+qz+g=";
                # smooth-cursor llega como dependencia git con `rev` fijo (ver el
                # Cargo.toml del workspace). El vendor es el checkout completo del
                # repositorio, asi que el hash corresponde a la revision que fija
                # Cargo.lock; se rellena con el valor que reporta el build.
                "port-plugin-smooth-cursor-0.1.0" = "sha256-CPO0NSGc3UUBB9is8E7Tx2lQ1FGV9DwewdkXucewLJk=";
              };
            };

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

            # portable-pty resuelve el cwd por defecto a traves de $HOME. El
            # sandbox de Nix deja esa variable en un directorio temporal que
            # luego borra, y el PTY falla con ENOENT al arrancar el shell.
            HOME = "/tmp/port-home";
            preBuild = ''
              mkdir -p "$HOME"
              python3 scripts/patch-gpui.py /build
            '';

            # `doCheck` queda desactivado a proposito: casi toda la suite de
            # term-core arranca un PTY de verdad, y el sandbox de Nix no monta
            # /dev/ptmx, asi que los tests de sesion fallarian por el entorno y
            # no por el codigo. La suite completa corre en GitHub Actions, donde
            # si hay PTY.
            doCheck = false;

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
          };
        in
        {
          inherit port;
          port-herdr = portHerdr;
          default = port;
        });

      # Verificación hermética del workspace (`nix flake check`).
      #
      # Se deriva directamente del paquete `port` para heredar todo el cableado
      # de librerías de GPU (libxcb, libxkbcommon, wayland, vulkan-loader, etc.),
      # variables de enlazado y el `cargoLock` con `outputHashes` de los plugins git,
      # evitando duplicar dependencias.
      #
      # No ejecuta el `installPhase` del paquete ni postFixup (no tiene sentido
      # empaquetar un binario para un check). `buildPhase` se desactiva para no
      # compilar en modo release antes de que `cargo test --workspace` compile en
      # modo test.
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