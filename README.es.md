# PORT — Terminal orientada a plugins (runtime)

[English](README.md)

Un emulador de terminal escrito en Rust sobre
[GPUI](https://github.com/zed-industries/zed), construido alrededor de una idea:
**cualquier funcionalidad del núcleo puede ser reemplazada por un plugin, sin
tocar el núcleo de la terminal.**

```
┌─ port ───────────────────────────────┐
│ crates/term-core    PTY · rejilla VT · │
│                     codificación keys │
│ crates/plugin-api  contratos públicos │
│ crates/port-app    frontend GPUI      │
└──────────────────────────────────────┘
        ▲ todo lo de arriba es extensible
```

## Arquitectura

| Crate | Responsabilidad | Conoce |
|---|---|---|
| `port-term-core` | Ciclo del PTY, emulación VT, construcción de frames, codificación de teclas | Nada de la UI |
| `port-plugin-api` | Contratos públicos, archivo de configuración, registro de plugins | Solo `term-core` |
| `port-app` | Ventana GPUI, renderizado, enrutado de teclado | Ambos anteriores |

El núcleo de emulación está completamente libre de dependencias de interfaz. Toda
la interfaz y toda decisión de política vive detrás de un trait en
`port-plugin-api`, así que un plugin puede reemplazar comportamiento del núcleo
sin que el núcleo sepa que existe.

## Funcionalidades

- **Emulación de terminal** — parser VT de `alacritty_terminal`, scrollback,
  pantalla alternativa, atributos SGR, caracteres anchos.
- **Rendimiento real de renderizado** — las celdas se agrupan en runs, los
  caracteres Braille y de bloque se rasterizan como geometría de GPU en lugar de
  componerse como glifos, y los frames solo se reconstruyen cuando la rejilla
  cambia de verdad.
- **Multisesión** — cada espacio y cada pestaña tiene su propio PTY aislado; los
  procesos en segundo plano siguen corriendo al cambiar.
- **Arrastrar un archivo a la rejilla** — la ubicación del elemento se pega en el
  cursor, escapada para el shell, así que un nombre con espacios sigue siendo un
  solo argumento.
- **Sistema de plugins** — dos tipos, un mismo contrato. Traits de Rust en el
  proceso para lo que necesita dibujar con GPUI, y procesos independientes para
  los plugins que instalas sin recompilar PORT.
- **Instalar plugins desde la URL de un repositorio** — `Ctrl` `Shift` `L`, la
  entrada de instalar, pegas la URL. Clona, compila y carga el plugin sin
  reiniciar la terminal.
- **Un plugin no puede tumbar la terminal** — un hook que entra en pánico queda
  aislado, y uno que excede su presupuesto de tiempo se desactiva en vez de
  congelar la sesión para siempre.
- **Configuración legible** — un único archivo de texto plano con bloques de
  código Markdown por plugin, recargado al guardar.
- **Imágenes en línea** — sixel y el protocolo de gráficos de kitty se pintan
  sobre la rejilla, se desplazan con el texto en la pantalla primaria y quedan
  fijos en la pantalla alterna.
- **Un torrente de salida no crece en memoria** — un programa que escribe más
  rápido de lo que el parser lee encuentra una cola acotada y un presupuesto de
  parseo por cuadro, así que el final del flujo se sigue pintando.

## Imágenes

PORT habla los dos protocolos con los que un terminal muestra imágenes, y las
pinta sobre la rejilla en vez de simularlas con caracteres de bloque.

| Protocolo | Qué funciona |
|---|---|
| Sixel (`ESC P ... q`) | La paleta de 16 colores del VT340 y sus redefiniciones `#n;2;r;g;b`, repeticiones `!` y control de bandas `$`/`-`. La imagen aparece en el cursor y el cursor queda debajo. |
| Kitty graphics (`ESC _ G`) | `a=t` transmite (base64 en línea, archivo con `t=f`, temporal con `t=t`), `a=T` transmite y muestra, `a=p` coloca una imagen ya cargada, `a=d` borra, `a=q` consulta y se responde `OK`. RGBA/RGB crudo (`f=24`, `f=32`) y PNG (`f=100`, lo decodifica la UI), transferencias por partes, `z` para poner la imagen encima o debajo del texto, geometría `c`/`r` y `C`/`R`, `C=1` para no mover el cursor. |

Cualquiera de estos comandos muestra una imagen en PORT:

```sh
chafa -f sixel foto.png   # sixel con chafa
img2sixel foto.png        # libsixel
kitten icat foto.png      # kitty graphics
```

Dos cosas que conviene saber. Las imágenes acompañan al texto mientras el
scrollback sigue creciendo; cuando se llena, el contador de líneas absolutas deja
de avanzar y una imagen que se desplace lo suficiente deja de seguirlo. Y un
terminal no es un visor de fotos: una imagen está limitada a 32 MiB y el almacén
completo a 64 MiB, descartando primero la colocación más vieja. No hay animación
por cuadros, ni marcadores unicode, ni transferencias de varios cuadros.

## Capas de depuración

Emite `OSC 556` y PORT dibuja capas de diagnóstico sobre la rejilla. Lo controla
el programa, así que no aparece nada que nadie haya pedido.

| Payload | Efecto |
|---|---|
| `ESC ] 556 ST` | enciende todas las capas |
| `ESC ] 556 ; hud ST` | una caja con contadores medidos: tamaño de la rejilla, bytes pendientes en el PTY, bytes descartados, imágenes colocadas, posición del scrollback y si está activa la pantalla alterna |
| `ESC ] 556 ; grid ST` | una línea fina por borde de celda, que es como se ve un carácter ancho o un salto de línea desfasado |
| `ESC ] 556 ; off ST` | apaga todo |

El HUD muestra lo que la terminal guarda de verdad, así que es la forma más
rápida de ver los límites de ingesta en acción: `pending` es lo que espera en la
cola acotada y `dropped` lo que el tope descartó.

## Atajos de teclado

| Atajo | Acción |
|---|---|
| `Ctrl` `Shift` `L` | Abrir el gestor de plugins (listar, activar, instalar) |
| `Ctrl` `Shift` `T` | Nueva pestaña en el espacio actual |
| `Alt` `←` / `Alt` `→` | Cambiar de pestaña |
| `Ctrl` `W` | Cerrar la pestaña actual |
| `Ctrl` `Alt` `T` | Nuevo espacio (abre la barra lateral) |
| `Alt` `1`..`9` | Cambiar de espacio |
| `Ctrl` `+` / `Ctrl` `-` / `Ctrl` `0` | Aumentar / reducir / reiniciar fuente (vía `shortcuts`) |
| `Ctrl` `Shift` `C` | Copiar la selección de la terminal al portapapeles |
| `Ctrl` `Shift` `V` | Pegar el portapapeles en la terminal |

Ratón: arrastrar selecciona, doble clic selecciona la palabra y triple clic la
línea completa. Al soltar el botón la selección se copia al portapapeles.

Arrastra un archivo desde el gestor de archivos y suéltalo sobre la rejilla: su
ubicación se pega en el programa, escapada para el shell. Si sueltas varios
elementos, se pegan como una lista separada por espacios. Un archivo soltado
sobre una barra de un plugin no se pega en ningún sitio.

Los programas que capturan el ratón —pi, vim, less— reciben el clic, el
arrastre y la liberación como reportes de ratón del terminal (SGR), así que su
propio arrastre funciona: el gesto pertenece al programa. Mantén `Shift`
mientras arrastras para devolvérselo a PORT y seleccionar texto localmente. Un
shell normal sigue seleccionando con un arrastre normal.

## Configuración

`~/.config/port/config.md` se crea automáticamente en la primera ejecución. Cada
plugin tiene su bloque, editado como `clave = valor`:

````markdown
```font-zoom
default_size = 14
step = 1
min_size = 6
max_size = 72
enabled = true
```

```transparency
opacity = 0.85
enabled = true
```
````

El archivo se vigila: al guardarlo los cambios se aplican al instante,
incluyendo tamaño de fuente, opacidad y qué plugins están activos.

Dos secciones no necesitan ningún plugin, porque un terminal no funciona sin
ellas: ````font```` (familia y tamaño opcional) y ````selection```` (`forward_clicks`,
`forward_drag`, `forward_motion`, `shift_selects`, `copy_on_select`,
`word_on_double_click`, `line_on_triple_click`, `highlight_color` y
`highlight_opacity`). PORT las parsea al cargar el archivo, no en cada cuadro, y un
plugin con hook de apariencia o de ratón sigue pudiendo reemplazarlas.

## Instalación

### Paquetes nativos (recomendado)

Descarga el `.deb` o el `.rpm` desde la
[página de releases de GitHub](https://github.com/loonbac/port/releases) e
instálalo como cualquier otra terminal:

```bash
# Debian / Ubuntu
sudo apt install ./port-<version>.deb

# Fedora / RHEL
sudo dnf install ./port-<version>.rpm
```

Los paquetes instalan el binario en `/usr/bin` y la entrada `.desktop` y el
icono en las rutas del sistema, así que PORT aparece en el menú de
aplicaciones. Se compilan dentro de Debian 12 contra glibc 2.36, y por eso
funcionan en Ubuntu 22.04 o posterior, Fedora 36 o posterior y RHEL/Rocky 9.

### Nix (opcional)

```bash
nix profile install github:loonbac/port
```

Útil en NixOS y para compilaciones reproducibles. **No** es obligatorio: un
binario compilado con Nix lleva dentro el cargador dinámico del store, así que
funciona en NixOS y en ningún otro sitio.

### Requisitos

Una sesión Wayland o X11 y un driver de Vulkan que funcione.

## Compilar

Requiere Nix, o un toolchain de Rust con las librerías de desarrollo de
Wayland/XCB/Vulkan.

```bash
nix-shell                      # entorno con librerías nativas enlazadas
cargo test                     # 67 tests unitarios y de contrato
cargo build --release -p port
./target/release/port
```

### Actualizar los plugins incluidos

Los plugins en proceso vienen de
[`loonbac/port-plugins`](https://github.com/loonbac/port-plugins) como
dependencias git: `Cargo.lock` fija la revisión y `flake.nix` guarda el hash de
vendorización de Nix de esa misma revisión. Mover una sin la otra rompe el
`nix build` con un `hash mismatch` que no explica nada, así que se mueven juntas:

```bash
scripts/bump-port-plugins.sh --push     # revisión, lock, hashes, verificación, commit y push
sudo nixos-rebuild switch --update-input port
```

El `--update-input` es el que mueve el `flake.lock` de tu configuración a la
revisión nueva; sin él, el rebuild construye la vieja. `--help` lista las
opciones (`--rev`, `--no-apply`, `--no-verify`, `--push`).

## Instalar un plugin

Los plugins que no necesitan dibujar con GPUI se instalan como procesos
independientes. Dale a PORT la URL del repositorio y lo clona, compila y carga:

```sh
port plugin add https://github.com/tu/port-plugin-ejemplo
port plugin list
port plugin remove ejemplo
```

Lo mismo funciona desde el teclado: `Ctrl` `Shift` `L`, eliges la entrada de
instalar, pegas la URL y pulsas `Enter`. La compilación corre en segundo plano
—unos seis segundos para un plugin pequeño— y el menú sigue usable mientras
ocurre.

Un repositorio es un plugin cuando su `Cargo.toml` produce un binario y,
opcionalmente, dice cómo registrarse:

```toml
[package.metadata.port]
id = "ejemplo"
capabilities = ["appearance", "input"]
```

Sin esa sección, el identificador se deduce del nombre del paquete.

Hay un ejemplo completo y compilable en
[`examples/external-plugin/`](examples/external-plugin). La prueba de extremo a
extremo compila y ejecuta ese mismo ejemplo, así que no puede quedarse obsoleto.

Cargar un plugin cuesta 0,71 ms y cada invocación 12 µs, medido en esta máquina;
el diseño y las cifras están en
[`docs/plugin-runtime.md`](docs/plugin-runtime.md).

## Escribir un plugin

### En el proceso, cuando necesitas dibujar

Añade el plugin como dependencia y regístralo:

```rust
use port_plugin_api::{Plugin, PluginConfig, AppearanceHook};

struct MiPlugin;

impl AppearanceHook for MiPlugin {
    fn opacity(&self) -> Option<f32> { Some(0.90) }
}

impl Plugin for MiPlugin {
    fn id(&self) -> &'static str { "mi-plugin" }
    fn name(&self) -> &'static str { "Mi Plugin" }
    fn appearance_hook(&self) -> Option<&dyn AppearanceHook> { Some(self) }

    fn default_config(&self) -> Option<PluginConfig> {
        let mut cfg = PluginConfig::new();
        cfg.set("enabled", true);
        Some(cfg)
    }
}
```

Hooks disponibles: `AppearanceHook`, `InputHook`, `LayoutHook`, `SpaceHook`,
`SpaceHook` y `LifecycleHook`.

### Estado de agente por sesión

El núcleo detecta si en una sesión corre un agente de IA y en qué estado
está (`Unknown`, `Idle`, `Working`, `Blocked`, con marca de visto),
combinando el estado que anuncia el propio programa (OSC 7501), patrones de
su salida (manifiestos) y la actividad del PTY. Cualquier plugin en el
proceso puede consumirlo con un método de `SpaceHook`:

```rust
use port_plugin_api::{AgentState, SpaceHook};

impl SpaceHook for MiPlugin {
    fn update_session_agent(&self, session_id: usize, state: AgentState, seen: bool) {
        // `seen == false` junto a `Blocked` o `Idle` significa
        // «pide algo o terminó y aún no se miró».
    }
}
```

El núcleo avisa solo cuando cambia; el plugin guarda y dibuja. La terminal
sigue siendo simple y cada plugin decide qué mostrar.

### Independiente, cuando no lo necesitas

Un plugin que solo ajusta valores, responde a atajos o veta el cierre no
necesita vivir en el proceso. Se distribuye como su propio binario que habla
JSON por stdin/stdout, y nunca compila contra GPUI:

```rust
use port_plugin_sdk::protocol::{Appearance, Binding, Capability};
use port_plugin_sdk::runtime::{serve, Plugin};

struct MiPlugin;

impl Plugin for MiPlugin {
    fn name(&self) -> &'static str { "mi-plugin" }
    fn version(&self) -> &'static str { "0.1.0" }
    fn capabilities(&self) -> Vec<Capability> { vec![Capability::Appearance] }
    fn appearance(&self) -> Appearance {
        Appearance { opacity: Some(0.90), ..Default::default() }
    }
    fn bindings(&self) -> Vec<Binding> {
        vec![Binding { key: "k".into(), ctrl: true, alt: false,
                       shift: false, action: "alternar".into() }]
    }
    fn invoke(&self, action: &str, _p: &serde_json::Value) -> Option<serde_json::Value> {
        (action == "alternar").then(|| serde_json::json!({ "ok": true }))
    }
}

fn main() { serve(MiPlugin); }
```

[`docs/plugin-runtime.md`](docs/plugin-runtime.md) tiene el protocolo, el
razonamiento detrás de él y los compromisos que implica.

### ¿Cuál de los dos debería escribir?

Elige en el proceso cuando el plugin dibuja: una barra lateral, una barra de
estado, cualquier cosa que componga elementos de GPUI. Es el único camino que
puede, y también es el más rápido.

Elige un proceso independiente cuando el plugin solo mueve valores. Gana un
`kill` duro que el camino en el proceso no puede ofrecer, y no puede enlazarse
contra los internos de PORT. Cuesta un proceso en reposo: alrededor de 1 MB y
0 % de CPU.

Ninguno de los dos es una versión recortada. La división existe para que los
plugins con interfaz y los plugins de desconocidos funcionen ambos sin
renunciar a nada.

### Llamar a un plugin desde otro

Un plugin puede publicar una capacidad con `Plugin::services()` y otro puede
invocarla por identificador, sin compartir tipos ni clonar internos:

```rust
// En el plugin que publica.
impl Plugin for MiPlugin {
    fn services(&self) -> Vec<Arc<dyn Service>> {
        vec![Arc::new(MiServicio)]
    }
}

// En el plugin que consume.
shortcuts.bind_service("ctrl+=", "mi-plugin", "haz_algo");
```

`bind_service` resuelve el destino al pulsar la tecla, así que el orden de
registro da igual.

## Anexo: plugins

Los plugins oficiales viven en **[loonbac/port-plugins](https://github.com/loonbac/port-plugins)**,
un repositorio separado para que la terminal y sus extensiones evolucionen de
forma independiente.

| Plugin | Hooks | Qué hace |
|---|---|---|
| `transparency` | `AppearanceHook` | Opacidad del fondo de la ventana |
| `font-zoom` | `AppearanceHook` | Estado del tamaño de fuente y operaciones de zoom (sin atajos) |
| `shortcuts` | — | Asocia combinaciones de teclas a callbacks |
| `herdr` | `AppearanceHook`, `InputHook`, `LayoutHook`, `SpaceHook` | Barra lateral de espacios, pestañas, detección de procesos en vivo, estado de agentes por sesión, ancho ajustable y color acento del wallpaper |
| `close-guard` | `LifecycleHook` | Pide confirmación antes de cerrar si hay procesos corriendo |

Consulta el [repositorio de plugins](https://github.com/loonbac/port-plugins) para
la documentación detallada de cada uno.

## Licencia

MIT
