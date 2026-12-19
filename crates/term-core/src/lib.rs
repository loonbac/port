//! Superficie pública de `port-term-core`.
//!
//! Este crate es la terminal, sin ninguna dependencia de interfaz gráfica. La
//! aplicación (GPUI) consume los re-exports de esta raíz; los plugins
//! externos usan además las rutas de módulo públicas (`frame`, `session`,
//! `pty`, `graphics`), que son parte estable de la superficie. Así, un
//! cambio en GPUI o en `alacritty_terminal` no obliga a tocar la UI ni a
//! los plugins.
//!
//! Capacidades, cada una con su propia razón para cambiar:
//!
//! - `input`: traducción de una tecla a los bytes que espera el programa del
//!   otro lado del PTY. Es lógica pura y headless, así que se prueba sola.
//! - `overlay`: capas de depuración que el programa enciende por OSC 556
//!   (rejilla y HUD). Es estado, no pintura: la UI decide cómo se ve.
//! - `frame`: los datos que la UI necesita para pintar (filas, runs y color).
//!   Aísla a la UI de los tipos de `alacritty_terminal`.
//! - `pty`: el proceso de shell y su tubería. Adaptador del sistema operativo.
//! - `session`: caso de uso que coordina PTY, rejilla y viewport.
//! - `sysinfo`: lectura de datos del proceso shell (cwd, grupo en primer plano,
//!   nombre del ejecutable) aislando las diferencias entre sistemas.

pub(crate) mod frame;
pub(crate) mod graphics;
pub(crate) mod input;
pub(crate) mod overlay;
pub(crate) mod program_status;
pub(crate) mod pty;
pub(crate) mod session;
pub(crate) mod sysinfo;

// La superficie pública es esta raíz: los submódulos son `pub(crate)`, así
// que todo ítem `pub` nuevo adentro de un submódulo queda inalcanzable
// fuera del crate hasta que se re-exporta acá. Si un ítem nuevo no
// aparece en esta lista, no existe para port-app ni para los plugins.
pub use frame::{build, CursorShape, Frame, PlacedImage, Rgb, Row, Run, SelectionSpan, Style};
pub use graphics::kitty::{Command, Delete, Format, Payload, Placement, Transmission};
pub use graphics::store::{EncodedFormat, Origin, Pixels, Store};
pub use graphics::{GraphicsEvent, Image, Scan, Scanner, Segment, MAX_PENDING_SEQUENCE};
pub use input::{encode, Key, KeyMode};
pub use overlay::{Flags, State, Stats};
pub use program_status::ProgramStatus;
pub use pty::{PtyConfig, RunningApp, MAX_PENDING_BYTES};
pub use session::{
    CellPos, GridSize, MouseButton, MouseModifiers, MousePolicy, SelectionKind, Session, Sessions,
};
