//! Contratos, capacidades y registro de plugins de PORT.
//!
//! Este crate define la API pública con la que interactúan los plugins.
//! Los plugins son componentes in-process desacoplados que extienden
//! la apariencia, la entrada, el layout, el menú o la configuración de la terminal sin tocar el núcleo.
//!
//! Capacidades, cada una con su propia razón para cambiar:
//!
//! - [`services`]: directorio de servicios que un plugin publica y otro invoca
//!   por identificador estable, sin conocer su tipo concreto.
//! - [`hooks`]: los hooks que un plugin puede implementar (apariencia, entrada,
//!   ratón, layout, espacios y ciclo de vida) y el trait [`Plugin`] que los
//!   devuelve. Es el contrato, no la ejecución.
//! - [`native`]: las dos secciones del archivo que PORT trae de fábrica (fuente y
//!   política de ratón). No son capacidades de plugin: son datos que la terminal
//!   necesita siempre y que un plugin puede reemplazar.
//! - [`registry`]: registro central que compone los plugins in-process con los
//!   externos vivos, invoca sus hooks bajo el watchdog de tiempo y persiste su
//!   configuración. La política de salud y watchdog vive en un submódulo
//!   privado del propio registro.

pub mod config;
pub mod hooks;
pub mod host;
pub mod install;
pub mod native;
// La política de salud y watchdog del registro es interna: se reexporta desde
// `registry`, que es su único consumidor.
mod health;
pub mod registry;
pub mod services;
pub mod watch;
// El protocolo vive en el SDK para que un plugin no arrastre GPUI.
pub use port_plugin_sdk::protocol;

pub use config::{ConfigFile, PluginConfig};
pub use hooks::{
    AgentState, AppearanceHook, CellRect, CloseDecision, CursorState, FrameView, InputHook,
    KeyAction, LayoutHook, LifecycleHook, MouseHook, Overlay, OverlayHook, OverlayQuad, Plugin,
    SpaceHook,
};
pub use registry::{PluginHealth, PluginInfo, PluginRegistry, DEFAULT_HOOK_BUDGET};
pub use services::{Arg, Ret, Service, ServiceError, Services};
// Tipos del núcleo que los hooks exponen en sus firmas, re-exportados para
// que un plugin in-process dependa solo de este crate (el contrato),
// nunca de los módulos internos de `port-term-core`.
pub use port_term_core::{
    CursorShape, Frame, GridSize, Key, MousePolicy, PlacedImage, PtyConfig, Rgb, Row, Run,
    RunningApp, SelectionSpan, Style,
};
