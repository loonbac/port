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
          # Blood 0.0.29 no está en nixpkgs: se baja el release oficial
          # (`~/.local/blood/blood` en las máquinas de prueba es el mismo
          # binario) y el archivo del repositorio en el commit que fija
          # `blood/package.lock` para las dependencias oficiales `regex`,
          # `toml` e `image`.
          bloodTool = pkgs.fetchurl {
            url = "https://github.com/anomalyco/blood/releases/download/v0.0.29/blood-0.0.29-linux-x86_64.tar.gz";
            hash = "sha256-m3lTfWCWdHl56h1j2SoUqs1KBBq44bTG6OdDKatCEIM=";
          };

          bloodDepsSource = pkgs.fetchurl {
            url = "https://github.com/anomalyco/blood/archive/e81cbcb1b714fe58b5f7105029795fb684385674.tar.gz";
            hash = "sha256-kK2stWWgl6gzTDgZbkTlrM4NrYP9rh+NggU0KYHgY+k=";
          };

          # El tarball trae un binario con intérprete GNU `/lib64/ld-linux-...`.
          # No se puede parchear con patchelf: Blood hashea su propia imagen
          # (`/proc/self/exe`) y la compara con la `image` sellada en
          # `std-store/sysroot.k2`; cambiar el binario invalida el std-store.
          # Por eso el build lo ejecuta sin tocar dentro de un chroot armado con
          # `unshare -Urm` en el sandbox (ver buildPhase de portBlood).
          bloodToolchain = pkgs.runCommand "blood-0.0.29-linux-x86_64" { } ''
            mkdir -p "$out"
            tar -xzf ${bloodTool} -C "$out"
            chmod +x "$out/blood" "$out/blood-dev"
          '';

          # El `libwgpu_native.so` vendorizado en `blood/vendor/ui` (v29, el
          # mismo origen que las cabeceras webgpu vendorizadas) solo pide
          # símbolos hasta GLIBC_2.28: enlaza contra el stdenv de este flake tal
          # cual. El `wgpu-native` de este nixpkgs es la 27.0.4.0 y su ABI no
          # coincide con las cabeceras v29 (en superficie falla con "invalid
          # bind group layout entry"): no se usa.

          # Caché de paquetes offline de Blood para lo que fija
          # `blood/package.lock`: los árboles de `pkg/regex`, `pkg/toml` y
          # `pkg/image` (nombre = hash blake3) y los recibos de procedencia
          # (`.ws-*`, `.git-*`, `.tag-*`) que `blood pkg fetch` deja en la
          # máquina. Sin red en el sandbox no se puede correr
          # `blood pkg lock`/`fetch`.
          bloodPkgCache = pkgs.runCommand "blood-pkg-cache-v0.0.29" { } ''
            mkdir -p "$out"
            tar -xzf ${bloodDepsSource} -C "$out"
            cp -a "$out/blood-e81cbcb1b714fe58b5f7105029795fb684385674/pkg/regex" \
                  "$out/42f8434bc39f7cae8ecae7c61b4977fda13f4e53e66e8e8e7f281e5a90e6071b"
            cp -a "$out/blood-e81cbcb1b714fe58b5f7105029795fb684385674/pkg/toml" \
                  "$out/e609907271f593f73a298009db1c7599a6af0f85f33134dc0a01f820fcc58b24"
            cp -a "$out/blood-e81cbcb1b714fe58b5f7105029795fb684385674/pkg/image" \
                  "$out/8aaa27cadfc5679d94e1f2318e46d7585da73fc8a3e0a0219c65487ca7d1b53b"
            # `pkg/image` carries a nested `cabi` package (`package.blood` in a
            # subdirectory). `blood pkg fetch` only stages the root package; a
            # nested package dir in the cache is rejected with "nested package
            # directory in staged package". Drop every nested package dir.
            for pkg in \
              "$out/42f8434bc39f7cae8ecae7c61b4977fda13f4e53e66e8e8e7f281e5a90e6071b" \
              "$out/e609907271f593f73a298009db1c7599a6af0f85f33134dc0a01f820fcc58b24" \
              "$out/8aaa27cadfc5679d94e1f2318e46d7585da73fc8a3e0a0219c65487ca7d1b53b"; do
              find "$pkg" -mindepth 1 -type d \
                -exec test -f '{}/package.blood' \; -print0 | \
                xargs -0 -r rm -r
            done
            rm -rf "$out/blood-e81cbcb1b714fe58b5f7105029795fb684385674"
            printf '%s' "711c9fdea50d713a0b8f0275943dad64f92f3d9f93ee37329ef228f0f19e66df" > "$out/.git-711c9fdea50d713a0b8f0275943dad64f92f3d9f93ee37329ef228f0f19e66df"
            printf '%s' "b30daec5ee8d21d0bfbf036e48e96fb75e0da01b58447d5abb9134cb34535c8c" > "$out/.git-b30daec5ee8d21d0bfbf036e48e96fb75e0da01b58447d5abb9134cb34535c8c"
            printf '%s' "cf638b9cca0d77379fd35f7fdbdbaab0c5868f701fa116b9871a5c8143307319" > "$out/.git-cf638b9cca0d77379fd35f7fdbdbaab0c5868f701fa116b9871a5c8143307319"
            printf '%s' "0a5deb0a1ef59190e63506216f9d84a24ad54b830ce36ce4be83a1978535eeb5" > "$out/.tag-0a5deb0a1ef59190e63506216f9d84a24ad54b830ce36ce4be83a1978535eeb5"
            printf '%s\npkg/regex\n' "d78ceaf3d2c0003c345b7df6dec17dbb49e38025e3827bee9266e4490d0c58c0" > "$out/.ws-d78ceaf3d2c0003c345b7df6dec17dbb49e38025e3827bee9266e4490d0c58c0"
            printf '%s\npkg/image\n' "1c73ababe91cab990613b5250b9f432a9fa066d284ea258c97ccc9efcb32aaeb" > "$out/.ws-1c73ababe91cab990613b5250b9f432a9fa066d284ea258c97ccc9efcb32aaeb"
            printf '%s\npkg/toml\n' "1a9962e53557a88fc6534bd66763e131c0585d89427203d01a084d9c19c651c1" > "$out/.ws-1a9962e53557a88fc6534bd66763e131c0585d89427203d01a084d9c19c651c1"
          '';

          # El paquete Blood necesita las mismas libs en ejecución que el Rust,
          # más el cargador Vulkan (el `libwgpu_native.so` vendorizado hace
          # dlopen de `libvulkan.so.1` en ejecución) y glibc (para que `libc`
          # salga de la closure y no del ld.so.cache del sistema).
          bloodRuntimeLibs = with pkgs; [
            wayland
            libxkbcommon
            libxcb
            harfbuzz
            freetype
            fontconfig.lib
            vulkan-loader
            stdenv.cc.cc.lib
            stdenv.cc.libc
          ];
          bloodLibPaths =
            lib.concatMapStringsSep ":" (p: "${p}/lib") bloodRuntimeLibs;

          portBlood = pkgs.stdenv.mkDerivation {
            pname = "port-blood";
            version = "0.1.16";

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
                  # La caché del store es read-only y de otro usuario; Blood
                  # 0.0.29 la rechaza por ownership. Copia local:
                  cp -r ${bloodPkgCache} /tmp/pkgcache
                  chmod -R u+w /tmp/pkgcache
                  export BLOOD_PKG_CACHE=/tmp/pkgcache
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
              # Sidecar del host junto al binario: activa el chequeo de hash de
              # las dylibs hot en runtime (`/proc/self/exe` + `.state-abi.json`).
              install -Dm644 "$TMPDIR/port.state-abi.json" "$out/bin/port.state-abi.json"
              # El binario enlaza contra `libwgpu_native.so` (DT_NEEDED) y este
              # .so hace dlopen de `libvulkan.so.1` en ejecución. DT_RUNPATH no
              # es transitivo: un dlopen solo consulta el RUNPATH del propio
              # .so, así que instalamos la copia vendorizada en `$out/lib` y le
              # ponemos RUNPATH con la closure (postFixup).
              install -Dm755 blood/vendor/ui/pkg/ui/linux/third_party/libs/libwgpu_native.so \
                "$out/lib/libwgpu_native.so"
              install -Dm644 assets/port.desktop "$out/share/applications/port.desktop"
              install -Dm644 assets/icon-256.png "$out/share/icons/hicolor/256x256/apps/port-terminal.png"
              install -Dm644 assets/icon-256.png "$out/share/icons/hicolor/256x256/apps/port.png"
              install -Dm644 assets/icon-256.png "$out/share/pixmaps/port-terminal.png"
              install -Dm644 assets/icon-256.png "$out/share/pixmaps/port.png"
              runHook postInstall
            '';

            # En runtime el binario necesita estas libs (antes RPATH apuntaba a
            # la ruta del build de Blood). `$out/lib` primero: ahí vive nuestra
            # copia de `libwgpu_native.so`. El .so lleva su propio RUNPATH con
            # la misma lista: su dlopen de `libvulkan.so.1` no consulta el
            # RUNPATH del ejecutable (DT_RUNPATH no es transitivo). Un ICD de
            # Vulkan es obligatorio: VK_ICD_FILENAMES o VK_DRIVER_FILES
            # (lavapipe sirve en las máquinas de prueba: lvp_icd.x86_64.json);
            # en una sesión real el loader lo encuentra por XDG_DATA_DIRS.
            postFixup = ''
              patchelf --set-interpreter "$(cat ${pkgs.stdenv.cc.libc}/nix-support/dynamic-linker)" "$out/bin/port"
              patchelf --set-rpath "${bloodLibPaths}" "$out/lib/libwgpu_native.so"
              patchelf --set-rpath "$out/lib:${bloodLibPaths}" "$out/bin/port"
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