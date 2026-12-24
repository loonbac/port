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
#   nix build .#port-blood    # binario en result/bin/port
#   nix run .#port-blood      # compila y ejecuta
#   nix develop               # entorno de desarrollo (clang/lld + libs)
#
# El binario de `result/bin/port` también funciona fuera de Nix en cualquier
# distro que tenga una sesión Wayland o X11 y Vulkan.

{
  description = "PORT: Plugin-Oriented terminal (Blood rewrite)";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-26.05";

  outputs = { self, nixpkgs }:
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
          # Blood 0.0.19 no está en nixpkgs: se baja el release oficial
          # (`~/.local/blood/blood` en las máquinas de prueba es el mismo
          # binario) y el archivo del repositorio en el commit que fija
          # `blood/package.lock` para las dependencias oficiales `regex` y
          # `toml`.
          bloodTool = pkgs.fetchurl {
            url = "https://github.com/anomalyco/blood/releases/download/v0.0.19/blood-0.0.19-linux-x86_64.tar.gz";
            hash = "sha256-HtnBoi8mpd4EkBoM0qxOXchvx03BFRIx0wzAH4ihucg=";
          };

          bloodDepsSource = pkgs.fetchurl {
            url = "https://github.com/anomalyco/blood/archive/2d107f137191b2c89b36998034017627a48fbf34.tar.gz";
            hash = "sha256-qsPwCVj8aIVIueembN+iH07uM5sEiReV3VyWDY5kmz0=";
          };

          # El tarball trae un binario con intérprete GNU `/lib64/ld-linux-...`.
          # No se puede parchear con patchelf: Blood hashea su propia imagen
          # (`/proc/self/exe`) y la compara con la `image` sellada en
          # `std-store/sysroot.k2`; cambiar el binario invalida el std-store.
          # Por eso el build lo ejecuta sin tocar dentro de un chroot armado con
          # `unshare -Urm` en el sandbox (ver buildPhase de portBlood).
          bloodToolchain = pkgs.runCommand "blood-0.0.19-linux-x86_64" { } ''
            mkdir -p "$out"
            tar -xzf ${bloodTool} -C "$out"
            chmod +x "$out/blood" "$out/blood-dev"
          '';

          # El `libwgpu_native.so` vendorizado en `blood/vendor/ui` se copió de un
          # nixpkgs con glibc más nueva (pide símbolos GLIBC_2.43/2.44 y ld.lld
          # rechaza el enlace). Es la misma versión; el build lo reemplaza en su
          # copia por el de este nixpkgs.

          # Caché de paquetes offline de Blood para lo que fija
          # `blood/package.lock`: los árboles de `pkg/regex` y `pkg/toml` (nombre =
          # hash blake3) y los recibos de procedencia (`.ws-*`, `.git-*`, `.tag-*`)
          # que `blood pkg fetch` deja en la máquina. Sin red en el sandbox no se
          # puede correr `blood pkg lock`/`fetch`.
          bloodPkgCache = pkgs.runCommand "blood-pkg-cache-v0.0.19" { } ''
            mkdir -p "$out"
            tar -xzf ${bloodDepsSource} -C "$out"
            cp -a "$out/blood-2d107f137191b2c89b36998034017627a48fbf34/pkg/regex" \
                  "$out/414ca27c1349d9c1661d3c61d97cf043714687144f7b5edb557e6b83f70ed44d"
            cp -a "$out/blood-2d107f137191b2c89b36998034017627a48fbf34/pkg/toml" \
                  "$out/f0aad1925d648c788bafea66f2ae4b56634b457c288f2f325191b99ee2632921"
            cp -a "$out/blood-2d107f137191b2c89b36998034017627a48fbf34/pkg/image" \
                  "$out/8bbd11cf72a1f4dae27dc1684b514d5a66e6db7beefcf4b3d622576faa857f55"
            rm -rf "$out/blood-2d107f137191b2c89b36998034017627a48fbf34"
            printf '%s' "6c7c8ceab4f9cee0b78e591d7e125deec59473c6ae33c2b01473c12e4d344b98" > "$out/.git-6c7c8ceab4f9cee0b78e591d7e125deec59473c6ae33c2b01473c12e4d344b98"
            printf '%s' "a6f79486cfe825afe958f36a39742c4b9fb7ac3c9aba54972f808c90c00bd63d" > "$out/.git-a6f79486cfe825afe958f36a39742c4b9fb7ac3c9aba54972f808c90c00bd63d"
            printf '%s' "fca09f5967b50691e4b34dedaf3448047e6bebcf7e7542733ddf1b1fb2bdfcc3" > "$out/.tag-fca09f5967b50691e4b34dedaf3448047e6bebcf7e7542733ddf1b1fb2bdfcc3"
            printf '%s' "847b7cfc259994f579994025c5b1ff9dee4b88f14784f3a8163ea7ce9a828c8e" > "$out/.git-847b7cfc259994f579994025c5b1ff9dee4b88f14784f3a8163ea7ce9a828c8e"
            printf '%s\npkg/toml\n' "6528a6c38fd49195d5ab7fa9f7263b3a5bd65d718baf8b3491cd16ea947fcfa9" > "$out/.ws-6528a6c38fd49195d5ab7fa9f7263b3a5bd65d718baf8b3491cd16ea947fcfa9"
            printf '%s\npkg/regex\n' "d7946390d50b3fcf030adf74ff25a1ff2e9d899a17add13db52560b633786d65" > "$out/.ws-d7946390d50b3fcf030adf74ff25a1ff2e9d899a17add13db52560b633786d65"
            printf '%s\npkg/image\n' "c73165607ddcc0eae7ac71e6e01f2ea771f35ab558060399ec2821f78cd492a2" > "$out/.ws-c73165607ddcc0eae7ac71e6e01f2ea771f35ab558060399ec2821f78cd492a2"
          '';

          # El paquete Blood necesita las mismas libs en ejecución que el Rust,
          # más `wgpu-native` (el `libwgpu_native.so` que lleva vendorizado
          # `blood/vendor/ui` es el mismo 29.0.1.1) y el cargador Vulkan.
          bloodRuntimeLibs = with pkgs; [
            wayland
            libxkbcommon
            libxcb
            harfbuzz
            freetype
            fontconfig.lib
            wgpu-native
            vulkan-loader
            stdenv.cc.cc.lib
          ];
          bloodLibPaths =
            lib.concatMapStringsSep ":" (p: "${p}/lib") bloodRuntimeLibs;

          portBlood = pkgs.stdenv.mkDerivation {
            pname = "port-blood";
            version = "0.1.13";

            src = lib.cleanSourceWith {
              src = ./.;
              name = "port-blood-source";
              filter = path: type:
                let base = lib.baseNameOf (toString path);
                in type == "directory"
                  || !(lib.elem base [ "target" "result" "dist" ".blood" ]);
            };

            nativeBuildInputs = with pkgs; [ util-linux coreutils bash patchelf ];

            # `blood build` necesita clang y lld (BLOOD_CC apunta al wrapper de
            # clang de nixpkgs) y un HOME escribible para su estado. El workspace
            # se copia al build dir por Nix; Blood crea `.blood/` al lado. No se
            # reescriben los `include_dirs` relativos de
            # `blood/vendor/ui/pkg/ui/package.blood`: el sandbox de compilación C
            # de Blood rechaza rutas absolutas de /nix/store.
            BLOOD_CC = "${pkgs.clang}/bin/clang";
            BLOOD_STD_STORE = "${bloodToolchain}/std-store";

            buildPhase = ''
              runHook preBuild
              export HOME="$TMPDIR"
              SRC="$(basename "$PWD")"
              # El `libwgpu_native.so` vendorizado se copió de una nixpkgs con
              # glibc más nueva que el stdenv de este flake (pide símbolos
              # GLIBC_2.43/2.44 y ld.lld rechaza el enlace). Es la misma versión
              # (wgpu-native 29.0.1.1); se reemplaza en la copia del build por la
              # de este nixpkgs para enlazar contra el mismo glibc.
              chmod u+w blood/vendor/ui/pkg/ui/linux/third_party/libs/libwgpu_native.so
              cp -f ${pkgs.wgpu-native}/lib/libwgpu_native.so \
                blood/vendor/ui/pkg/ui/linux/third_party/libs/libwgpu_native.so
              # El binario de Blood necesita su intérprete /lib64 en un chroot
              # (no se puede parchear: ver bloodToolchain). En el sandbox sí hay
              # user namespaces: `unshare -Urm` da root con un mount ns privado.
              # El workspace queda en /build/$SRC y el store en /nix.
              unshare -Urm bash -c "
                set -e
                R=\"$TMPDIR/root\"
                mkdir -p \"\$R\"/{nix,proc,dev,tmp,etc,build,lib64,bin}
                mount --rbind /nix \"\$R/nix\"
                mount --bind ${pkgs.glibc}/lib \"\$R/lib64\"
                mount --rbind /proc \"\$R/proc\"
                mount --rbind /dev \"\$R/dev\"
                mount --rbind /etc \"\$R/etc\"
                mount --rbind /bin \"\$R/bin\"
                mount --rbind /build \"\$R/build\"
                chroot \"\$R\" bash -c '
                  set -e
                  export HOME=/tmp
                  export BLOOD_PKG_CACHE=${bloodPkgCache}
                  export BLOOD_STD_STORE=${bloodToolchain}/std-store
                  export BLOOD_CC=${pkgs.clang}/bin/clang
                  export PATH="${lib.makeBinPath [ pkgs.lld pkgs.clang ]}:/bin"
                  export BLOOD_LLVM_BIN="${pkgs.lld}/bin"
                  cd /build/$SRC/blood/ui
                  ${bloodToolchain}/blood build -o /build/port --export-rt --state-type port.hot_plugins.PluginState
                '
              "
              runHook postBuild
            '';

            installPhase = ''
              runHook preInstall
              install -Dm755 "$TMPDIR/port" "$out/bin/port"
              install -Dm644 assets/port.desktop "$out/share/applications/port.desktop"
              install -Dm644 assets/icon-256.png "$out/share/icons/hicolor/256x256/apps/port-terminal.png"
              install -Dm644 assets/icon-256.png "$out/share/icons/hicolor/256x256/apps/port.png"
              install -Dm644 assets/icon-256.png "$out/share/pixmaps/port-terminal.png"
              install -Dm644 assets/icon-256.png "$out/share/pixmaps/port.png"
              runHook postInstall
            '';

            # En runtime el binario necesita estas libs (antes RPATH apuntaba a
            # la ruta del build de Blood). Un ICD de Vulkan es obligatorio:
            # VK_ICD_FILENAMES o VK_DRIVER_FILES (lavapipe sirve en las máquinas
            # de prueba: lvp_icd.x86_64.json).
            postFixup = ''
              patchelf --set-interpreter "$(cat ${pkgs.stdenv.cc.libc}/nix-support/dynamic-linker)" "$out/bin/port"
              patchelf --set-rpath "${bloodLibPaths}" "$out/bin/port"
            '';

            meta = {
              description = "PORT (Blood rewrite): terminal multiplexer with a plugin system";
              license = lib.licenses.mit;
              mainProgram = "port";
              # La toolchain de Blood viene de un release x86_64-linux.
              platforms = [ "x86_64-linux" ];
            };
          };
        in
        {
          port-blood = portBlood;
          default = portBlood;
        });

      apps = forAllSystems (pkgs: {
        default = {
          type = "app";
          program = "${self.packages.${pkgs.stdenv.hostPlatform.system}.port-blood}/bin/port";
        };
      });

      devShells = forAllSystems (pkgs:
        let
          runtimeLibs = with pkgs; [
            wayland
            libxkbcommon
            libxcb
            harfbuzz
            freetype
            fontconfig.lib
            wgpu-native
            vulkan-loader
            stdenv.cc.cc.lib
          ];
        in {
          default = pkgs.mkShell {
            packages = (with pkgs; [
              clang
              lld
              util-linux
              patchelf
            ]) ++ runtimeLibs;

            shellHook = ''
              echo "PORT (Blood): shell listo (clang $(clang --version | head -1))"
            '';
          };
        });
    };
}