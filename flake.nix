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
          # Blood 0.0.27 no está en nixpkgs: se baja el release oficial
          # (`~/.local/blood/blood` en las máquinas de prueba es el mismo
          # binario) y el archivo del repositorio en el commit que fija
          # `blood/package.lock` para las dependencias oficiales `regex`,
          # `toml` e `image`.
          bloodTool = pkgs.fetchurl {
            url = "https://github.com/anomalyco/blood/releases/download/v0.0.27/blood-0.0.27-linux-x86_64.tar.gz";
            hash = "sha256-z47YQkt6a/KEJcNGS6n01MAFvQo8QkoU32Euzg4oh4o=";
          };

          bloodDepsSource = pkgs.fetchurl {
            url = "https://github.com/anomalyco/blood/archive/635fdfc3b31d20361847ba01d5da6d3fd8193937.tar.gz";
            hash = "sha256-PudWJPfMnxDoeQxP44OTFOJSrV4NioqpfwDkPhD5YLo=";
          };

          # El tarball trae un binario con intérprete GNU `/lib64/ld-linux-...`.
          # No se puede parchear con patchelf: Blood hashea su propia imagen
          # (`/proc/self/exe`) y la compara con la `image` sellada en
          # `std-store/sysroot.k2`; cambiar el binario invalida el std-store.
          # Por eso el build lo ejecuta sin tocar dentro de un chroot armado con
          # `unshare -Urm` en el sandbox (ver buildPhase de portBlood).
          bloodToolchain = pkgs.runCommand "blood-0.0.27-linux-x86_64" { } ''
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
          bloodPkgCache = pkgs.runCommand "blood-pkg-cache-v0.0.27" { } ''
            mkdir -p "$out"
            tar -xzf ${bloodDepsSource} -C "$out"
            cp -a "$out/blood-635fdfc3b31d20361847ba01d5da6d3fd8193937/pkg/regex" \
                  "$out/54204c1c41969a6255752a5650f2aa5bf2733712d3dc6b3936a5636b36481ef9"
            cp -a "$out/blood-635fdfc3b31d20361847ba01d5da6d3fd8193937/pkg/toml" \
                  "$out/8b3f303c8b4fbc3ea24d7c42f94b2920a6966a402181104258ab8a4759dbf10f"
            cp -a "$out/blood-635fdfc3b31d20361847ba01d5da6d3fd8193937/pkg/image" \
                  "$out/8aaa27cadfc5679d94e1f2318e46d7585da73fc8a3e0a0219c65487ca7d1b53b"
            # `pkg/image` carries a nested `cabi` package (`package.blood` in a
            # subdirectory). `blood pkg fetch` only stages the root package; a
            # nested package dir in the cache is rejected with "nested package
            # directory in staged package". Drop every nested package dir.
            for pkg in \
              "$out/54204c1c41969a6255752a5650f2aa5bf2733712d3dc6b3936a5636b36481ef9" \
              "$out/8b3f303c8b4fbc3ea24d7c42f94b2920a6966a402181104258ab8a4759dbf10f" \
              "$out/8aaa27cadfc5679d94e1f2318e46d7585da73fc8a3e0a0219c65487ca7d1b53b"; do
              find "$pkg" -mindepth 1 -type d \
                -exec test -f '{}/package.blood' \; -print0 | \
                xargs -0 -r rm -r
            done
            rm -rf "$out/blood-635fdfc3b31d20361847ba01d5da6d3fd8193937"
            printf '%s' "2af0fdefeefa1578d4d632485a407ff6dbc4891f4d13d546bec55dbc006b4f1f" > "$out/.git-2af0fdefeefa1578d4d632485a407ff6dbc4891f4d13d546bec55dbc006b4f1f"
            printf '%s' "471bb3a84b1190d2e9534a9f99f48d5493add2f2ab3145696f4f5e23a74414ac" > "$out/.git-471bb3a84b1190d2e9534a9f99f48d5493add2f2ab3145696f4f5e23a74414ac"
            printf '%s' "fadccd8b49e6697dd24bc960ed16573c9372652a5b902c74a49397e5ae2ab71b" > "$out/.git-fadccd8b49e6697dd24bc960ed16573c9372652a5b902c74a49397e5ae2ab71b"
            printf '%s' "e20a54768655787025204e12f342b80e1ba229615931f9295d481063107b2aa1" > "$out/.tag-e20a54768655787025204e12f342b80e1ba229615931f9295d481063107b2aa1"
            printf '%s\npkg/regex\n' "74ba449fce5f9622a786e1fed8bfc1736ad628e297fe1438d782000ca5f69789" > "$out/.ws-74ba449fce5f9622a786e1fed8bfc1736ad628e297fe1438d782000ca5f69789"
            printf '%s\npkg/image\n' "e8baa937325a23e5ba7ae28f205a4e863d8390eb26216909a7b3ee3510d393d4" > "$out/.ws-e8baa937325a23e5ba7ae28f205a4e863d8390eb26216909a7b3ee3510d393d4"
            printf '%s\npkg/toml\n' "27bb5a08bb09c258cb0021717731fa342219020f7beb0b584ec3067ca653ed95" > "$out/.ws-27bb5a08bb09c258cb0021717731fa342219020f7beb0b584ec3067ca653ed95"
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
                  # 0.0.27 la rechaza por ownership. Copia local:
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