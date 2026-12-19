//! Menú gestor de plugins: estado, máquina de estados y gestión de entrada.
//!
//! Este módulo es la única fuente de verdad para el estado del menú de plugins
//! del núcleo: maneja los estados de navegación, la adición e instalación de
//! plugins por URL de Git y el despacho de pulsaciones. El pintado vive en el
//! submódulo `render`.

#![allow(dead_code)]

mod render;

use self::render::{render_adding, render_browsing, render_installing, render_result};
use gpui::prelude::*;
use gpui::{anchored, deferred, div, point, px, rgb, AnyElement, IntoElement};
use port_plugin_api::PluginInfo;
use port_term_core::Key;

/// Atajo que alterna la visibilidad del menú.
///
/// Vive en el núcleo, no en un plugin: el menú es funcionalidad de PORT, no una
/// extensión. Un atajo que dependa de un plugin tampoco quedaría disponible si
/// ese plugin falla al cargar.
pub const MENU_SHORTCUT: &str = "ctrl+shift+l";

/// Título del encabezado del menú.
pub const MENU_TITLE: &str = "Gestor de Plugins (PORT)";

/// Fases en las que puede encontrarse el menú gestor de plugins.
///
/// Es el único lugar donde vive el estado: «abierto» es cualquier fase
/// distinta de `Closed`, y la confirmación de desinstalación solo puede
/// existir dentro de `Browsing`, así que no hay combinaciones imposibles
/// (cerrado pero armando, o instalando con una desinstalación armada).
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum MenuPhase {
    /// El menú no se muestra.
    Closed,
    /// Vista de lista: permite activar/desactivar plugins y seleccionar acciones fijas.
    ///
    /// `pending_uninstall` es el índice (relativo a `external_plugins`) cuya
    /// desinstalación está armada. El primer `x` solo arma; el segundo
    /// confirma. Se guarda el índice para comprobarlo al ejecutar: si el
    /// foco cambió de fila, la confirmación no vale.
    Browsing { pending_uninstall: Option<usize> },
    /// Entrada de texto para la URL del repositorio Git a instalar.
    Adding { input: String },
    /// La instalación y compilación está ejecutándose en segundo plano.
    Installing { url: String },
    /// Muestra el resultado de la instalación (éxito o fallo), esperando pulsación para volver.
    Result { message: String, success: bool },
}

/// Acción que solicita el menú al llamador tras procesar una pulsación de tecla.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum MenuAction {
    /// No se requiere ninguna acción externa.
    None,
    /// El menú debe cerrarse.
    Close,
    /// Alternar el estado activo/inactivo del plugin compilado en el índice dado.
    ToggleCompiled(usize),
    /// Alternar el estado activo/inactivo del plugin externo en el índice dado.
    ToggleExternal(usize),
    /// Desinstalar el plugin externo en el índice dado (relativo a `external_plugins`).
    UninstallExternal(usize),
    /// Iniciar la instalación en segundo plano para la URL indicada.
    StartInstall(String),
    /// El menú cambió internamente y requiere redibujar la ventana.
    Refresh,
}

/// Estado de un plugin externo en el menú: deshabilitado, habilitado pero
/// detenido, o en ejecución. Sustituye al par `enabled`/`running`, cuya
/// combinación inválida (deshabilitado corriendo) era representable.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ExternalPluginState {
    /// La configuración lo tiene apagado.
    Disabled,
    /// La configuración lo tiene encendido, pero el proceso no corre.
    EnabledStopped,
    /// El proceso está vivo.
    Running,
}

/// Metadatos de un plugin externo administrado por el menú.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ExternalPluginInfo {
    pub id: String,
    pub name: String,
    pub version: String,
    pub state: ExternalPluginState,
}

impl ExternalPluginInfo {
    pub fn is_enabled(&self) -> bool {
        !matches!(self.state, ExternalPluginState::Disabled)
    }

    pub fn is_running(&self) -> bool {
        matches!(self.state, ExternalPluginState::Running)
    }

    /// Lo deja habilitado sin arrancarlo (si estaba deshabilitado).
    pub fn enable(&mut self) {
        if matches!(self.state, ExternalPluginState::Disabled) {
            self.state = ExternalPluginState::EnabledStopped;
        }
    }

    /// Lo marca deshabilitado en el menú (metadato): apagar el proceso es
    /// responsabilidad del llamador (p. ej. `stop_external`).
    pub fn disable(&mut self) {
        self.state = ExternalPluginState::Disabled;
    }

    /// Marca el proceso como vivo (habilitado y corriendo).
    pub fn mark_running(&mut self) {
        self.state = ExternalPluginState::Running;
    }

    /// El proceso ya no corre; lo habilitado se conserva.
    pub fn mark_stopped(&mut self) {
        if matches!(self.state, ExternalPluginState::Running) {
            self.state = ExternalPluginState::EnabledStopped;
        }
    }
}

/// Estado global del menú gestor de plugins.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct MenuState {
    /// Fase activa del menú: cerrada o en alguna de sus pantallas.
    phase: MenuPhase,
    /// Índice del elemento enfocado actualmente.
    pub selected_index: usize,
    /// Plugins externos instalados o cargados en la sesión.
    pub external_plugins: Vec<ExternalPluginInfo>,
}

impl Default for MenuState {
    fn default() -> Self {
        Self {
            phase: MenuPhase::Closed,
            selected_index: 0,
            external_plugins: Vec::new(),
        }
    }
}

impl MenuState {
    /// Crea un estado inicial con el menú cerrado.
    pub fn new() -> Self {
        Self::default()
    }

    /// Indica si el menú se muestra: cualquier fase distinta de `Closed`.
    pub fn is_open(&self) -> bool {
        !matches!(self.phase, MenuPhase::Closed)
    }

    /// Fase activa del menú.
    pub fn phase(&self) -> &MenuPhase {
        &self.phase
    }

    /// Índice cuya desinstalación está armada, si la hay.
    ///
    /// Solo existe en `Browsing`; en cualquier otra fase devuelve `None`.
    pub fn pending_uninstall(&self) -> Option<usize> {
        match &self.phase {
            MenuPhase::Browsing { pending_uninstall } => *pending_uninstall,
            MenuPhase::Closed
            | MenuPhase::Adding { .. }
            | MenuPhase::Installing { .. }
            | MenuPhase::Result { .. } => None,
        }
    }

    /// Desarma la confirmación de desinstalación, si la había.
    pub fn clear_pending_uninstall(&mut self) {
        if let MenuPhase::Browsing { pending_uninstall } = &mut self.phase {
            *pending_uninstall = None;
        }
    }

    /// Arma la confirmación de desinstalación sobre la fila indicada.
    /// Fuera de `Browsing` no hace nada: allí no hay filas que desinstalar.
    fn arm_pending_uninstall(&mut self, idx: usize) {
        if let MenuPhase::Browsing { pending_uninstall } = &mut self.phase {
            *pending_uninstall = Some(idx);
        }
    }

    /// Abre el menú en modo Browsing, reseteando la selección al primer elemento.
    pub fn open_menu(&mut self) {
        self.selected_index = 0;
        self.phase = MenuPhase::Browsing {
            pending_uninstall: None,
        };
    }

    /// Cierra el menú.
    pub fn close_menu(&mut self) {
        self.phase = MenuPhase::Closed;
    }

    /// Número total de elementos interactivos en la lista en modo Browsing.
    /// Incluye plugins compilados, plugins externos y la acción fija "+ Install plugin".
    pub fn total_items_count(&self, compiled_count: usize) -> usize {
        compiled_count + self.external_plugins.len() + 1
    }

    /// Desplaza la selección hacia arriba, haciendo clamp en 0.
    pub fn navigate_up(&mut self) {
        self.selected_index = self.selected_index.saturating_sub(1);
    }

    /// Desplaza la selección hacia abajo, haciendo clamp en `total_items - 1`.
    pub fn navigate_down(&mut self, total_items: usize) {
        if total_items > 0 {
            self.selected_index = (self.selected_index + 1).min(total_items - 1);
        }
    }

    /// Ajusta la selección si quedó fuera del rango válido de elementos.
    pub fn clamp_selection(&mut self, total_items: usize) {
        if total_items == 0 {
            self.selected_index = 0;
        } else if self.selected_index >= total_items {
            self.selected_index = total_items - 1;
        }
    }

    /// Cambia el modo a `Adding` con un búfer de texto vacío.
    pub fn start_adding(&mut self) {
        self.phase = MenuPhase::Adding {
            input: String::new(),
        };
    }

    /// Añade una porción de texto al búfer en modo `Adding`.
    pub fn input_append(&mut self, text: &str) {
        if let MenuPhase::Adding { ref mut input } = self.phase {
            input.push_str(text);
        }
    }

    /// Pega texto desde el portapapeles en el campo de URL.
    ///
    /// Va aparte del pegado por teclado porque pegar NO llega como tecla:
    /// llega desde el portapapeles del sistema, y hay que ir a buscarlo.
    pub fn input_paste(&mut self, text: &str) {
        // Una URL copiada suele traer un salto de linea final; pegarla tal
        // cual meteria un caracter invisible que rompe la instalacion.
        let cleaned = text.trim_end_matches(['\r', '\n']);
        if cleaned.is_empty() {
            return;
        }
        if let MenuPhase::Adding { ref mut input } = self.phase {
            input.push_str(cleaned);
        }
    }

    /// Añade un carácter al búfer en modo `Adding`.
    pub fn input_append_char(&mut self, c: char) {
        if let MenuPhase::Adding { ref mut input } = self.phase {
            input.push(c);
        }
    }

    /// Elimina el último carácter del búfer en modo `Adding`.
    pub fn input_backspace(&mut self) {
        if let MenuPhase::Adding { ref mut input } = self.phase {
            input.pop();
        }
    }

    /// Confirma la adición del plugin. Si la URL no está vacía, pasa a `Installing`
    /// y devuelve la URL a instalar.
    pub fn submit_add(&mut self) -> Option<String> {
        if let MenuPhase::Adding { ref input } = self.phase {
            let trimmed = input.trim();
            if !trimmed.is_empty() {
                let url = trimmed.to_string();
                self.phase = MenuPhase::Installing { url: url.clone() };
                return Some(url);
            }
        }
        None
    }

    /// Concluye la instalación y transiciona al estado `Result`.
    ///
    /// Es incondicional: pasar a `Result` cuenta como menú abierto. Quien
    /// completa una instalación en segundo plano debe chequear `is_open()`
    /// antes (ver `menu_actions`), o el menú escapado se reabriría solo.
    pub fn finish_install(&mut self, success: bool, message: impl Into<String>) {
        self.phase = MenuPhase::Result {
            success,
            message: message.into(),
        };
    }

    /// Descarta la pantalla de resultado y retorna al listado en `Browsing`.
    pub fn dismiss_result(&mut self) {
        self.phase = MenuPhase::Browsing {
            pending_uninstall: None,
        };
    }

    /// Gestiona la pulsación de Escape según el estado activo del menú.
    pub fn press_escape(&mut self) {
        // Desarmar una desinstalación consume el primer Escape en la lista:
        // cancelarla no debe cerrar el menú entero. La confirmación solo
        // puede estar armada en `Browsing`, así que basta leer el accessor.
        if self.pending_uninstall().is_some() {
            self.clear_pending_uninstall();
            return;
        }
        match &self.phase {
            MenuPhase::Closed => {}
            MenuPhase::Browsing { .. } => {
                self.phase = MenuPhase::Closed;
            }
            MenuPhase::Adding { .. } => {
                self.phase = MenuPhase::Browsing {
                    pending_uninstall: None,
                };
            }
            MenuPhase::Installing { .. } => {
                // Al presionar Escape durante la instalación, cerramos la ventana
                // pero la tarea continuará corriendo en segundo plano.
                self.phase = MenuPhase::Closed;
            }
            MenuPhase::Result { .. } => {
                self.phase = MenuPhase::Browsing {
                    pending_uninstall: None,
                };
            }
        }
    }

    /// Registra o actualiza la información de un plugin externo.
    pub fn add_or_update_external(&mut self, info: ExternalPluginInfo) {
        if let Some(existing) = self.external_plugins.iter_mut().find(|p| p.id == info.id) {
            *existing = info;
        } else {
            self.external_plugins.push(info);
        }
    }

    /// Procesa una pulsación de tecla pura y devuelve la acción a ejecutar.
    pub fn apply_key(
        &mut self,
        key: &Key,
        total_items: usize,
        compiled_count: usize,
    ) -> MenuAction {
        match &self.phase {
            MenuPhase::Browsing { .. } => {
                match key.key.as_str() {
                    "Escape" => {
                        // Un Escape armado solo cancela la confirmación; cerrar
                        // el menú requiere un segundo Escape.
                        let armado = self.pending_uninstall().is_some();
                        self.press_escape();
                        if armado {
                            MenuAction::Refresh
                        } else {
                            MenuAction::Close
                        }
                    }
                    "Up" | "k" if !key.ctrl && !key.alt => {
                        // Moverse de fila desarma: la confirmación pertenece a la
                        // fila armada, no a la posición donde quedó el foco.
                        self.clear_pending_uninstall();
                        self.navigate_up();
                        MenuAction::Refresh
                    }
                    "Down" | "j" if !key.ctrl && !key.alt => {
                        self.clear_pending_uninstall();
                        self.navigate_down(total_items);
                        MenuAction::Refresh
                    }
                    "Enter" | "Return" | " " => {
                        // Cualquier acción distinta de `x` desarma la confirmación.
                        self.clear_pending_uninstall();
                        let idx = self.selected_index;
                        if idx < compiled_count {
                            MenuAction::ToggleCompiled(idx)
                        } else if idx < compiled_count + self.external_plugins.len() {
                            let ext_idx = idx - compiled_count;
                            MenuAction::ToggleExternal(ext_idx)
                        } else {
                            // Elemento fijo: acción de añadir plugin
                            self.start_adding();
                            MenuAction::Refresh
                        }
                    }
                    "x" | "X" if !key.ctrl && !key.alt => {
                        let idx = self.selected_index;
                        if idx >= compiled_count
                            && idx < compiled_count + self.external_plugins.len()
                        {
                            let ext_idx = idx - compiled_count;
                            // El primer `x` arma; el segundo, sobre la misma fila,
                            // confirma. Se comprueba el índice: armar una fila y
                            // confirmar otra no vale.
                            if self.pending_uninstall() == Some(ext_idx) {
                                self.clear_pending_uninstall();
                                MenuAction::UninstallExternal(ext_idx)
                            } else {
                                self.arm_pending_uninstall(ext_idx);
                                MenuAction::Refresh
                            }
                        } else {
                            // Los plugins compilados (ej. herdr) y la acción de
                            // instalar no son desinstalables.
                            MenuAction::None
                        }
                    }
                    "a" | "A" | "+" if !key.ctrl && !key.alt => {
                        self.clear_pending_uninstall();
                        self.start_adding();
                        MenuAction::Refresh
                    }
                    _ => MenuAction::None,
                }
            }
            MenuPhase::Adding { .. } => match key.key.as_str() {
                "Escape" => {
                    self.press_escape();
                    MenuAction::Refresh
                }
                "Backspace" => {
                    self.input_backspace();
                    MenuAction::Refresh
                }
                "Enter" | "Return" => {
                    if let Some(url) = self.submit_add() {
                        MenuAction::StartInstall(url)
                    } else {
                        MenuAction::Refresh
                    }
                }
                _ => {
                    if !key.ctrl && !key.alt {
                        if let Some(text) = &key.text {
                            self.input_append(text);
                            MenuAction::Refresh
                        } else if key.key.chars().count() == 1 {
                            self.input_append(&key.key);
                            MenuAction::Refresh
                        } else {
                            MenuAction::None
                        }
                    } else {
                        MenuAction::None
                    }
                }
            },
            MenuPhase::Installing { .. } => {
                // Durante la instalación, la UI no se bloquea y la lista sigue siendo navegable
                match key.key.as_str() {
                    "Escape" => {
                        self.press_escape();
                        MenuAction::Close
                    }
                    "Up" | "k" if !key.ctrl && !key.alt => {
                        self.navigate_up();
                        MenuAction::Refresh
                    }
                    "Down" | "j" if !key.ctrl && !key.alt => {
                        self.navigate_down(total_items);
                        MenuAction::Refresh
                    }
                    _ => MenuAction::None,
                }
            }
            MenuPhase::Result { .. } => {
                // Cualquier tecla en la pantalla de resultado retorna al listado
                self.dismiss_result();
                MenuAction::Refresh
            }
            MenuPhase::Closed => MenuAction::None,
        }
    }
}

/// Renderiza la vista modal del menú según su estado y plugins disponibles.
pub fn render_menu(
    state: &MenuState,
    compiled_plugins: &[PluginInfo],
    title: &str,
    window_width: f32,
    window_height: f32,
) -> impl IntoElement {
    let modal_w = 560.0f32.min(window_width - 40.0);
    let left = ((window_width - modal_w) * 0.5).max(10.0);
    let top = (window_height * 0.10).max(20.0);

    let modal = div()
        .w(px(modal_w))
        .p(px(16.0))
        .rounded(px(8.0))
        .bg(rgb(0x0d1117))
        .border_1()
        .border_color(rgb(0x30363d))
        .flex()
        .flex_col()
        .gap(px(12.0));

    let content: AnyElement = match state.phase() {
        MenuPhase::Closed => div().into_any_element(),
        MenuPhase::Browsing { .. } => {
            render_browsing(state, compiled_plugins, title).into_any_element()
        }
        MenuPhase::Adding { input } => render_adding(input).into_any_element(),
        MenuPhase::Installing { url } => {
            render_installing(state, compiled_plugins, url).into_any_element()
        }
        MenuPhase::Result { message, success } => {
            render_result(*success, message).into_any_element()
        }
    };

    deferred(
        anchored()
            .position(point(px(left), px(top)))
            .child(modal.child(content)),
    )
    .priority(100)
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Un compilado de relleno (índice 0, no desinstalable), dos externos
    /// (índices 1 y 2) y la acción fija de instalar (índice 3).
    fn estado_con_dos_externos() -> MenuState {
        let mut state = MenuState::new();
        state.open_menu();
        state.external_plugins = vec![
            ExternalPluginInfo {
                id: "uno".to_string(),
                name: "Uno".to_string(),
                version: "0.1.0".to_string(),
                state: ExternalPluginState::Running,
            },
            ExternalPluginInfo {
                id: "dos".to_string(),
                name: "Dos".to_string(),
                version: "0.2.0".to_string(),
                state: ExternalPluginState::Disabled,
            },
        ];
        state
    }

    /// Número de plugins compilados en las pruebas.
    const COMPILADOS: usize = 1;

    #[test]
    fn x_arma_la_confirmacion_sin_desinstalar() {
        let mut state = estado_con_dos_externos();
        let total = state.total_items_count(COMPILADOS);
        state.selected_index = COMPILADOS; // primer externo

        let action = state.apply_key(&Key::new("x"), total, COMPILADOS);
        assert_eq!(action, MenuAction::Refresh, "el primer x solo arma");
        assert_eq!(state.pending_uninstall(), Some(0));
        assert_eq!(
            state.external_plugins.len(),
            2,
            "armar no debe quitar la fila de la lista"
        );
    }

    #[test]
    fn el_segundo_x_confirma_la_desinstalacion() {
        let mut state = estado_con_dos_externos();
        let total = state.total_items_count(COMPILADOS);
        state.selected_index = COMPILADOS + 1; // segundo externo

        assert_eq!(
            state.apply_key(&Key::new("x"), total, COMPILADOS),
            MenuAction::Refresh
        );
        // La segunda pulsación en la misma fila ya confirma; `X` mayúscula
        // también vale.
        assert_eq!(
            state.apply_key(&Key::new("X"), total, COMPILADOS),
            MenuAction::UninstallExternal(1)
        );
        assert_eq!(state.pending_uninstall(), None, "tras confirmar se desarma");
    }

    #[test]
    fn x_en_otra_fila_no_confirma_la_anterior() {
        let mut state = estado_con_dos_externos();
        let total = state.total_items_count(COMPILADOS);
        state.selected_index = COMPILADOS; // arma el externo 0
        assert_eq!(
            state.apply_key(&Key::new("x"), total, COMPILADOS),
            MenuAction::Refresh
        );

        // Sin cancelar por flecha: el foco se mueve directamente a otra fila.
        state.selected_index = COMPILADOS + 1;
        let action = state.apply_key(&Key::new("x"), total, COMPILADOS);
        assert_ne!(
            action,
            MenuAction::UninstallExternal(0),
            "no se puede confirmar una fila distinta de la armada"
        );
        assert_eq!(state.pending_uninstall(), Some(1), "arma la fila nueva");
    }

    #[test]
    fn las_flechas_cancelan_la_confirmacion() {
        let mut state = estado_con_dos_externos();
        let total = state.total_items_count(COMPILADOS);
        state.selected_index = COMPILADOS;
        assert_eq!(
            state.apply_key(&Key::new("x"), total, COMPILADOS),
            MenuAction::Refresh
        );

        assert_eq!(
            state.apply_key(&Key::new("Down"), total, COMPILADOS),
            MenuAction::Refresh
        );
        assert_eq!(state.pending_uninstall(), None, "moverse desarma");
    }

    #[test]
    fn escape_cancela_la_confirmacion_sin_cerrar_el_menu() {
        let mut state = estado_con_dos_externos();
        let total = state.total_items_count(COMPILADOS);
        state.selected_index = COMPILADOS;
        assert_eq!(
            state.apply_key(&Key::new("x"), total, COMPILADOS),
            MenuAction::Refresh
        );

        let action = state.apply_key(&Key::new("Escape"), total, COMPILADOS);
        assert_ne!(action, MenuAction::Close, "cancela sin cerrar el menú");
        assert!(state.is_open(), "el menú sigue abierto");
        assert_eq!(state.pending_uninstall(), None);
    }

    #[test]
    fn x_en_una_fila_compilada_no_hace_nada() {
        let mut state = estado_con_dos_externos();
        let total = state.total_items_count(COMPILADOS);
        state.selected_index = 0; // compilado (ej. herdr)

        let action = state.apply_key(&Key::new("x"), total, COMPILADOS);
        assert_eq!(action, MenuAction::None);
        assert_eq!(
            state.pending_uninstall(),
            None,
            "no se arma sobre compilados"
        );
    }

    #[test]
    fn x_sobre_la_accion_de_instalar_no_hace_nada() {
        let mut state = estado_con_dos_externos();
        let total = state.total_items_count(COMPILADOS);
        state.selected_index = total - 1; // "+ Install plugin"

        let action = state.apply_key(&Key::new("x"), total, COMPILADOS);
        assert_eq!(action, MenuAction::None);
        assert_eq!(state.pending_uninstall(), None);
    }
}
