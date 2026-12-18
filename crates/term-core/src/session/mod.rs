//! Sesión de terminal.
//!
//! Caso de uso que coordina las tres piezas: el proceso ([`crate::pty`]), la
//! rejilla VT de `alacritty_terminal` y el viewport que el usuario ve. Es el
//! único punto que conoce a las tres; ni la UI ni el PTY conocen a los demás.
//!
//! Los contratos con dueño propio viven en submódulos: el protocolo de ratón y
//! su política ([`mouse`]), el modelo de selección ([`selection`]), la
//! codificación del pegado ([`paste`]), la ubicación de los elementos soltados
//! ([`drop`]) y el ciclo de vida de pestañas y espacios ([`manager`]). Este
//! módulo conserva el estado compartido y la coordinación de PTY, rejilla y
//! viewport, incluida la rueda.

use std::cell::{Cell, RefCell};
use std::sync::mpsc::{channel, Receiver, Sender};

use alacritty_terminal::event::{Event as TermEvent, EventListener};
use alacritty_terminal::grid::Dimensions;
use alacritty_terminal::term::{Term, TermMode};
use alacritty_terminal::vte::ansi::Processor;

use crate::frame::{self, Frame, Style};
use crate::graphics::{kitty::Command, store::Store, GraphicsEvent, Scanner, Segment};
use crate::input::KeyMode;
use crate::pty::{Pty, PtyConfig, RunningApp};

mod drop;
mod manager;
mod mouse;
mod paste;
mod selection;

use mouse::buttons_are_reported;

pub use manager::SessionManager;
pub use mouse::{MouseButton, MouseModifiers, MousePolicy};
pub use selection::SelectionKind;

pub use crate::program_status::ProgramStatus;

/// Cuántas líneas guarda el scrollback.
pub const DEFAULT_SCROLLBACK: usize = 10_000;

/// Tamaño de la rejilla, en celdas.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct GridSize {
    pub columns: usize,
    pub rows: usize,
}

impl GridSize {
    pub const fn new(columns: usize, rows: usize) -> Self {
        Self { columns, rows }
    }
}

struct Dimensions_(GridSize);

impl Dimensions for Dimensions_ {
    fn total_lines(&self) -> usize {
        self.0.rows
    }

    fn screen_lines(&self) -> usize {
        self.0.rows
    }

    fn columns(&self) -> usize {
        self.0.columns
    }
}

/// Recibe los eventos que la rejilla quiere avisar a la aplicación.
#[derive(Clone)]
pub struct EventSink {
    pub sender: Sender<TermEvent>,
}

impl EventListener for EventSink {
    fn send_event(&self, event: TermEvent) {
        let _ = self.sender.send(event);
    }
}

/// Celda de la rejilla bajo el puntero, en coordenadas 1-based como las espera
/// el reporte SGR del ratón.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct CellPos {
    pub column: u16,
    pub row: u16,
}

impl CellPos {
    /// Construye una celda 1-based.
    ///
    /// Fuera de la rejilla se recorta a 1: el reporte SGR no admite fila ni
    /// columna cero, y un puntero sobre el margen debe seguir siendo válido.
    pub fn new(column: i32, row: i32) -> Self {
        let acotar = |valor: i32| valor.clamp(1, i32::from(u16::MAX)) as u16;
        Self {
            column: acotar(column),
            row: acotar(row),
        }
    }
}

/// Una terminal viva: proceso, rejilla y estado de vista.
pub struct Session {
    term: Term<EventSink>,
    processor: Processor,
    pty: Pty,
    events: Receiver<TermEvent>,
    size: GridSize,
    cached_frame: RefCell<Option<Frame>>,
    dirty: Cell<bool>,
    mouse_policy: MousePolicy,
    program_scanner: crate::program_status::ProgramStatusScanner,
    output_seq: u64,
    /// Imágenes sixel y kitty graphics recibidas, con su colocación.
    graphics: Store,
    /// Extractor de secuencias gráficas: se ejecuta antes del parser VT porque
    /// ni el parser ni alacritty entienden APC ni DCS.
    graphics_scanner: Scanner,
    /// Resto de una consulta de tamaño CSI cortada entre segmentos.
    size_query_pending: Vec<u8>,
    /// Si el flujo está dentro de synchronized output (`?2026h` sin su `l`).
    sync_output: bool,
    /// Cola para detectar marcadores de sync partidos entre segmentos.
    sync_tail: Vec<u8>,
    /// Líneas desplazadas desde el arranque: convierte filas de pantalla en
    /// líneas absolutas, que es a lo que se anclan las imágenes.
    line_origin: Cell<i64>,
    /// Último tamaño de historial visto, para contar el desplazamiento.
    last_history: Cell<usize>,
}

impl Session {
    /// Arranca el shell del usuario con el tamaño dado.
    pub fn spawn(config: PtyConfig, size: GridSize) -> std::io::Result<Self> {
        let (sender, events) = channel();
        let sink = EventSink { sender };
        let term_config = alacritty_terminal::term::Config {
            scrolling_history: DEFAULT_SCROLLBACK,
            ..Default::default()
        };
        let term = Term::new(term_config, &Dimensions_(size), sink);
        let pty = Pty::spawn(config, size)?;
        Ok(Self {
            term,
            processor: Processor::new(),
            pty,
            events,
            size,
            cached_frame: RefCell::new(None),
            dirty: Cell::new(true),
            mouse_policy: MousePolicy::default(),
            program_scanner: crate::program_status::ProgramStatusScanner::new(),
            output_seq: 0,
            graphics: Store::new(),
            graphics_scanner: Scanner::new(),
            size_query_pending: Vec::new(),
            sync_output: false,
            sync_tail: Vec::new(),
            line_origin: Cell::new(0),
            last_history: Cell::new(0),
        })
    }

    pub fn size(&self) -> GridSize {
        self.size
    }

    /// Cuánta salida del PTY se parsea como máximo en un cuadro.
    ///
    /// Un diluvio de salida se reparte entre varios cuadros en vez de
    /// parsearse entero en uno: la interfaz sigue respondiendo mientras el
    /// atraso se vacía.
    pub const PUMP_BUDGET_BYTES: usize = 1024 * 1024;

    /// Tamaño real de una celda en píxeles.
    ///
    /// El núcleo no sabe cuánto mide una celda: lo fija la UI con su tipografía.
    /// Hace falta para traducir una imagen a celdas y para saber cuántas filas
    /// baja el cursor al pintarla.
    pub fn set_cell_size(&mut self, width: usize, height: usize) {
        if self.graphics.set_cell_size(width, height) {
            self.dirty.set(true);
            // El winsize en píxeles que lee el programa (TIOCGWINSZ) tiene que
            // seguir a la celda real: hay clientes que derivan su tamaño de
            // celda de ahí en vez de preguntar por CSI 16t.
            let _ = self.pty.resize(self.size, (width.max(1), height.max(1)));
        }
    }

    /// Bytes de salida esperando a ser parseados.
    pub fn pending_output_bytes(&self) -> usize {
        self.pty.pending_bytes()
    }

    /// Bytes que el tope de la cola del PTY descartó desde el arranque.
    ///
    /// Solo crece, y solo puede crecer con un programa que escriba más rápido de
    /// lo que la terminal parsea. Es la señal de que se perdió salida, no un
    /// contador de diagnóstico.
    pub fn dropped_output_bytes(&self) -> u64 {
        self.pty.dropped_bytes()
    }

    /// Aplica a la rejilla lo que el PTY ya tenga listo.
    ///
    /// Nunca bloquea: si el shell no ha escrito nada, devuelve `false` de
    /// inmediato. La UI la llama en cada cuadro.
    pub fn pump(&mut self) -> bool {
        let bytes = self.pty.try_read(Self::PUMP_BUDGET_BYTES);
        if bytes.is_empty() {
            return false;
        }
        self.output_seq = self.output_seq.wrapping_add(1);

        // Las secuencias de imagen se sacan ANTES del parser: vte manda APC a un
        // estado que no despacha, y alacritty no implementa los enganches de DCS.
        // Lo que no es una imagen llega al parser byte por byte, sin cambios.
        let scan = self.graphics_scanner.advance(&bytes);
        let mut reply = Vec::new();
        // Texto e imágenes se aplican en el orden del flujo: el origen de una
        // imagen es el cursor en su punto exacto de la secuencia (tras el texto
        // y los movimientos que la preceden en este mismo bloque), no el del
        // comienzo del bloque ni el del final del frame anterior.
        for segment in scan.segments {
            match segment {
                Segment::Plain(bytes) => {
                    let bytes = self.filter_size_queries(&bytes, &mut reply);
                    if bytes.is_empty() {
                        continue;
                    }
                    let queries = self.program_scanner.advance(&bytes);
                    for _ in 0..queries {
                        let _ = self
                            .pty
                            .write(crate::program_status::PROGRAM_STATUS_RESPONSE);
                    }
                    self.processor.advance(&mut self.term, &bytes);
                    self.note_sync_markers(&bytes);
                }
                Segment::Event(event) => {
                    // Alacritty bufferiza la salida durante synchronized output:
                    // el cursor no se mueve hasta el `?2026l`. Leer el origen ahí
                    // daría el cursor del frame anterior (la prompt bar en Pi).
                    // Se libera justo antes de la imagen y se re-entra después:
                    // el resto del frame vuelve a bufferizarse hasta su `l`.
                    if self.sync_output {
                        self.processor.advance(&mut self.term, b"\x1b[?2026l");
                        self.sync_output = false;
                        self.handle_graphics(event, &mut reply);
                        self.processor.advance(&mut self.term, b"\x1b[?2026h");
                        self.sync_output = true;
                    } else {
                        self.handle_graphics(event, &mut reply);
                    }
                }
            }
        }

        // Las respuestas se escriben una sola vez y después de parsear, para no
        // intercalarlas con las consultas de protocolo del propio parser.
        if !reply.is_empty() {
            let _ = self.pty.write(&reply);
        }
        self.handle_internal_events();
        // La salida nueva NO toca el viewport: una vista desplazada sobre el
        // historial se conserva aunque el programa escriba sin parar, que es lo
        // que hacen kitty y alacritty. Volver al presente es decisión del
        // usuario (`scroll` hacia abajo); con `display_offset == 0` la salida ya
        // sigue el final por sí sola.
        self.dirty.set(true);
        true
    }

    /// Responde a las consultas de protocolo VT que el programa del otro lado
    /// envía al terminal (como identificar atributos de dispositivo `\e[0c`,
    /// color de fondo `\e]11;?`, o tamaño en píxeles).
    fn handle_internal_events(&mut self) {
        while let Ok(event) = self.events.try_recv() {
            match event {
                TermEvent::PtyWrite(text) => {
                    let _ = self.pty.write(text.as_bytes());
                }
                TermEvent::ColorRequest(_index, formatter) => {
                    let resp = formatter(alacritty_terminal::vte::ansi::Rgb {
                        r: 13,
                        g: 17,
                        b: 23,
                    });
                    let _ = self.pty.write(resp.as_bytes());
                }
                TermEvent::TextAreaSizeRequest(formatter) => {
                    let size = alacritty_terminal::event::WindowSize {
                        num_lines: self.size.rows as u16,
                        num_cols: self.size.columns as u16,
                        cell_width: self.graphics.cell_size().0 as u16,
                        cell_height: self.graphics.cell_size().1 as u16,
                    };
                    let resp = formatter(size);
                    let _ = self.pty.write(resp.as_bytes());
                }
                TermEvent::MouseCursorDirty
                | TermEvent::Title(_)
                | TermEvent::ResetTitle
                | TermEvent::ClipboardStore(..)
                | TermEvent::ClipboardLoad(..)
                | TermEvent::CursorBlinkingChange
                | TermEvent::Wakeup
                | TermEvent::Bell
                | TermEvent::Exit
                | TermEvent::ChildExit(_) => {}
            }
        }
    }

    /// Pega en el programa la ubicación de los elementos soltados sobre la
    /// rejilla (arrastrar y soltar desde el gestor de archivos).
    ///
    /// Pasa por [`Session::paste`] a propósito: lo soltado es texto que el
    /// usuario inserta en la línea de comandos, así que respeta el modo de
    /// pegado entre corchetes y el programa nunca lo interpreta como salida de
    /// la rejilla.
    pub fn paste_dropped_paths(&mut self, paths: &[std::path::PathBuf]) {
        self.paste(&drop::paths_as_text(paths));
    }

    /// El shell terminó.
    pub fn has_exited(&mut self) -> bool {
        self.pty.has_exited()
    }

    /// Manda bytes al programa del otro lado.
    pub fn write(&mut self, bytes: &[u8]) -> std::io::Result<()> {
        self.pty.write(bytes)
    }

    /// Ajusta la rejilla y el PTY al nuevo tamaño en celdas.
    pub fn resize(&mut self, size: GridSize) -> std::io::Result<()> {
        if size == self.size {
            return Ok(());
        }
        self.size = size;
        self.term.resize(Dimensions_(size));
        self.dirty.set(true);
        self.pty.resize(size, self.graphics.cell_size())
    }

    /// Desplaza el viewport sobre el scrollback.
    pub fn scroll(&mut self, lines: i32) {
        self.term
            .scroll_display(alacritty_terminal::grid::Scroll::Delta(lines));
        self.dirty.set(true);
    }

    /// Aplica una entrada de rueda del ratón y dice si la consumió.
    ///
    /// `lines` es el desplazamiento pedido (positivo hacia arriba) y `cell` la
    /// celda bajo el puntero. Contrato de terminal real:
    ///
    /// - Si el programa pidió reportes de ratón (modos 1000/1002/1003) y el
    ///   usuario no mantiene Shift, la rueda se le reenvía como reporte SGR
    ///   (`ESC[<64;x;yM` arriba, `ESC[<65;x;yM` abajo) y el scrollback local no
    ///   se toca: dentro de una TUI el historial de PORT no significa nada.
    /// - En cualquier otro caso (sin reportes, o con Shift como salida de
    ///   emergencia) se mueve el scrollback local.
    ///
    /// Se emite un solo reporte por evento, no uno por línea: un evento de
    /// rueda es una muesca física y `lines` solo decide la dirección, igual que
    /// en kitty o alacritty. Solo se usa la codificación SGR (1006), que es la
    /// que habilitan las TUI modernas.
    ///
    /// La pantalla alterna sin reportes no tiene historial propio —alacritty no
    /// guarda scrollback ahí— así que el desplazamiento local queda en cero. Es
    /// el comportamiento aceptado, no un modo nuevo que inventar.
    pub fn wheel(&mut self, lines: i32, cell: CellPos, shift_held: bool) -> bool {
        if lines == 0 {
            return false;
        }
        if !shift_held && self.mouse_reporting() {
            let code = if lines > 0 { 64 } else { 65 };
            let report = format!("\x1b[<{code};{};{}M", cell.column, cell.row);
            // El reporte es entrada del programa, no salida de la rejilla: sale
            // por el mismo camino que las respuestas de protocolo del terminal.
            let _ = self.pty.write(report.as_bytes());
            return true;
        }
        self.scroll(lines);
        true
    }

    /// `true` si el programa del otro lado pidió reportes de ratón.
    ///
    /// Los tres modos de reporte son mutuamente exclusivos en la rejilla, pero
    /// cualquiera de ellos significa que el ratón le pertenece al programa. La
    /// decisión vive en [`buttons_are_reported`] para poder verificarla sin PTY.
    fn mouse_reporting(&self) -> bool {
        buttons_are_reported(*self.term.mode())
    }

    /// Directorio de trabajo actual del shell en tiempo real.
    pub fn current_working_directory(&self) -> Option<std::path::PathBuf> {
        self.pty.current_working_directory()
    }

    /// Nombre de la carpeta de trabajo actual. Si es el directorio HOME, devuelve `~`.
    pub fn current_folder_name(&self) -> Option<String> {
        let path = self.current_working_directory()?;
        if let Ok(home) = std::env::var("HOME") {
            if path == std::path::Path::new(&home) {
                return Some("~".to_string());
            }
        }
        let folder = path.file_name()?.to_string_lossy().to_string();
        Some(folder)
    }

    /// Programa ejecutándose en primer plano en esta sesión, si lo hay.
    pub fn foreground_app(&self) -> Option<RunningApp> {
        self.pty.foreground_app()
    }

    /// El cuadro que la UI debe pintar. Si la rejilla no ha cambiado desde la
    /// última llamada, devuelve la versión en caché sin volver a recorrer celdas.
    pub fn frame(&self) -> Frame {
        if !self.dirty.get() {
            if let Some(cached) = self.cached_frame.borrow().as_ref() {
                return cached.clone();
            }
        }
        self.sync_line_origin();
        let images = self
            .graphics
            .visible(self.line_origin.get(), self.size.rows);
        let mut frame = frame::build_with(&self.term, images);
        frame.debug = self.debug_state();
        *self.cached_frame.borrow_mut() = Some(frame.clone());
        self.dirty.set(false);
        frame
    }

    /// Capas de depuración que pidió el programa por OSC 556.
    pub fn debug_flags(&self) -> crate::overlay::Flags {
        self.program_scanner.overlay()
    }

    /// Estado de depuración del cuadro: capas pedidas y contadores medidos.
    fn debug_state(&self) -> crate::overlay::State {
        let flags = self.debug_flags();
        if !flags.any() {
            return crate::overlay::State::default();
        }
        crate::overlay::State {
            flags,
            stats: crate::overlay::Stats {
                columns: self.term.columns(),
                rows: self.term.screen_lines(),
                pending_bytes: self.pty.pending_bytes(),
                dropped_bytes: self.pty.dropped_bytes(),
                images: self.graphics.placement_count(),
                scrollback: self.term.grid().history_size(),
                alternate: self.term.mode().contains(TermMode::ALT_SCREEN),
            },
        }
    }

    /// Pinta en el almacén lo que el escáner sacó del flujo.
    ///
    /// El orden importa: el origen se lee ANTES de mover el cursor, porque el
    /// ancla de la imagen es donde estaba el cursor cuando llegó la secuencia.
    /// Responde las consultas de tamaño CSI 14/16/18t y las saca del flujo.
    ///
    /// alacritty_terminal 0.26 no las despacha (los helpers existen pero sin
    /// llamadores): sin respuesta, los clientes caen a valores por defecto
    /// (p. ej. la celda 9x18 que asume Pi) y dimensionan mal las imágenes.
    /// El resto de una secuencia cortada entre segmentos vive en
    /// `size_query_pending` y se reintenta con el siguiente segmento plano.
    fn filter_size_queries(&mut self, bytes: &[u8], reply: &mut Vec<u8>) -> Vec<u8> {
        let mut data = std::mem::take(&mut self.size_query_pending);
        data.extend_from_slice(bytes);
        let (cell_w, cell_h) = self.graphics.cell_size();
        let mut clean = Vec::with_capacity(data.len());
        let mut i = 0;
        while i < data.len() {
            if data[i] == 0x1b && i + 1 < data.len() && data[i + 1] == b'[' {
                let mut j = i + 2;
                while j < data.len() && !(0x40..=0x7e).contains(&data[j]) {
                    j += 1;
                }
                if j >= data.len() {
                    break;
                }
                let params = &data[i + 2..j];
                let code: Option<u32> =
                    if data[j] == b't' && params.iter().all(|b| b.is_ascii_digit() || *b == b';') {
                        std::str::from_utf8(params)
                            .ok()
                            .and_then(|p| p.split(';').next())
                            .and_then(|v| v.parse().ok())
                    } else {
                        None
                    };
                match code {
                    Some(14) => reply.extend_from_slice(
                        format!(
                            "\x1b[4;{};{}t",
                            self.size.rows * cell_h,
                            self.size.columns * cell_w
                        )
                        .as_bytes(),
                    ),
                    Some(16) => {
                        reply.extend_from_slice(format!("\x1b[6;{};{}t", cell_h, cell_w).as_bytes())
                    }
                    Some(18) => reply.extend_from_slice(
                        format!("\x1b[8;{};{}t", self.size.rows, self.size.columns).as_bytes(),
                    ),
                    _ => clean.extend_from_slice(&data[i..=j]),
                }
                i = j + 1;
            } else {
                clean.push(data[i]);
                i += 1;
            }
        }
        self.size_query_pending = data[i..].to_vec();
        clean
    }
    /// Actualiza si el flujo está dentro de synchronized output, según los
    /// marcadores `?2026h`/`?2026l` vistos en este segmento (con cola para
    /// marcadores partidos entre segmentos).
    fn note_sync_markers(&mut self, bytes: &[u8]) {
        let mut hay = std::mem::take(&mut self.sync_tail);
        hay.extend_from_slice(bytes);
        let mut i = 0;
        while i + 8 <= hay.len() {
            if &hay[i..i + 8] == b"\x1b[?2026h" {
                self.sync_output = true;
                i += 8;
            } else if &hay[i..i + 8] == b"\x1b[?2026l" {
                self.sync_output = false;
                i += 8;
            } else {
                i += 1;
            }
        }
        self.sync_tail = hay[i..].to_vec();
    }
    fn handle_graphics(&mut self, event: GraphicsEvent, reply: &mut Vec<u8>) {
        match event {
            GraphicsEvent::Sixel(image) => {
                let origin = self.graphics_origin();
                let rows = self.graphics.add_sixel(image, origin);
                self.advance_rows(rows);
            }
            GraphicsEvent::Kitty(payload) => {
                let command = Command::parse(&payload);
                let origin = self.graphics_origin();
                let effect = self.graphics.apply(command, origin);
                if let Some(bytes) = effect.reply {
                    reply.extend_from_slice(&bytes);
                }
                self.advance_rows(effect.rows);
            }
        }
    }

    /// Dónde está el cursor, en el espacio de líneas absolutas del flujo.
    fn graphics_origin(&self) -> crate::graphics::store::Origin {
        self.sync_line_origin();
        let point = self.term.grid().cursor.point;
        let row = point.line.0.max(0) as usize;
        crate::graphics::store::Origin {
            line: self.line_origin.get() + row as i64,
            row,
            column: point.column.0,
            alternate: self.term.mode().contains(TermMode::ALT_SCREEN),
        }
    }

    /// Baja el cursor tantas filas como ocupa la imagen recién pintada.
    ///
    /// Se alimenta al parser en vez de tocar la rejilla: así el desplazamiento,
    /// el scroll y el modo de ajuste se comportan como con cualquier otra salida
    /// del programa.
    fn advance_rows(&mut self, rows: usize) {
        if rows == 0 {
            return;
        }
        let mut bytes = Vec::with_capacity(rows * 2);
        for _ in 0..rows {
            bytes.extend_from_slice(b"\r\n");
        }
        self.processor.advance(&mut self.term, &bytes);
    }

    /// Cuenta las líneas que el texto ha empujado hacia arriba.
    ///
    /// El historial solo crece cuando la pantalla primaria se desplaza, así que
    /// su crecimiento es la señal. Cuando el scrollback está lleno deja de
    /// crecer: desde ahí una imagen nueva se ancla bien, pero las viejas dejan
    /// de seguir el desplazamiento. Es la limitación anotada en la spec.
    fn sync_line_origin(&self) {
        let history = self.term.grid().history_size();
        let last = self.last_history.get();
        if history > last {
            self.line_origin
                .set(self.line_origin.get() + (history - last) as i64);
        }
        self.last_history.set(history);
    }

    /// El estilo efectivo del terminal, para que la UI tenga los colores base.
    pub fn default_style(&self) -> Style {
        Style::plain()
    }

    /// Modo de teclas de flecha que espera el programa del otro lado.
    ///
    /// Lo decide el propio programa con DECCKM (`\e[?1h`), no el usuario: un
    /// editor de líneas necesita `\eOA` donde un shell necesita `\e[A`.
    pub fn cursor_key_mode(&self) -> KeyMode {
        if self.term.mode().contains(TermMode::APP_CURSOR) {
            KeyMode::APPLICATION
        } else {
            KeyMode::NORMAL
        }
    }

    /// Eventos de la rejilla acumulados desde la última llamada: título,
    /// campana, respuesta a consultas.
    pub fn drain_events(&self) -> Vec<TermEvent> {
        self.events.try_iter().collect()
    }

    /// Estado del programa anunciado mediante el protocolo OSC 7501, si lo hay.
    pub fn program_status(&self) -> Option<&ProgramStatus> {
        self.program_scanner.status()
    }

    /// Título anunciado por el programa vía OSC 0 u OSC 2.
    pub fn osc_title(&self) -> &str {
        self.program_scanner.title()
    }

    /// Progreso anunciado por el programa vía OSC 9;4.
    pub fn osc_progress(&self) -> &str {
        self.program_scanner.progress()
    }

    /// Texto plano de las últimas `max_lines` líneas no vacías de la rejilla visible (viewport),
    /// recortadas y unidas con `\n`, sin estilos ni secuencias ANSI.
    pub fn screen_tail(&self, max_lines: usize) -> String {
        let frame = self.frame();
        let lines = frame.rows.iter().map(|row| {
            row.runs
                .iter()
                .map(|run| run.text.as_str())
                .collect::<String>()
        });
        crate::program_status::screen_tail_from_lines(lines, max_lines)
    }

    /// Secuencia de salida que se incrementa en cada `pump()` que recibe datos no vacíos del PTY.
    pub fn output_seq(&self) -> u64 {
        self.output_seq
    }
}

#[cfg(test)]
mod tests {
    use super::{CellPos, GridSize, Session};
    use crate::pty::PtyConfig;

    fn plain_shell() -> PtyConfig {
        // En Windows no existe `/bin/sh`: el intérprete del sistema es el que
        // apunta `%COMSPEC%` (`cmd.exe`). Este test necesita una sesión viva,
        // no un shell POSIX, así que en cada plataforma arranca el suyo. Con la
        // ruta fija el job de Windows fallaba al crear el proceso.
        #[cfg(windows)]
        let command = std::env::var("COMSPEC").unwrap_or_else(|_| "cmd.exe".to_string());
        #[cfg(not(windows))]
        let command = "/bin/sh".to_string();

        PtyConfig {
            command,
            args: Vec::new(),
            cwd: None,
            env: Vec::new(),
        }
    }

    /// El reporte SGR no admite fila ni columna cero: un puntero sobre el margen
    /// debe seguir produciendo una celda válida.
    #[test]
    fn una_celda_fuera_de_la_rejilla_se_recorta_a_la_primera() {
        assert_eq!(CellPos::new(0, 0), CellPos::new(1, 1));
        assert_eq!(CellPos::new(-7, -3), CellPos::new(1, 1));
    }

    #[test]
    fn una_celda_valida_se_conserva_tal_cual() {
        let cell = CellPos::new(80, 24);
        assert_eq!((cell.column, cell.row), (80, 24));
    }

    #[test]
    fn session_primitivas_de_estado_en_sesion_viva() {
        let mut session = Session::spawn(plain_shell(), GridSize::new(80, 24)).expect("sesión");
        assert_eq!(session.output_seq(), 0);
        assert_eq!(session.program_status(), None);
        assert_eq!(session.osc_title(), "");
        assert_eq!(session.osc_progress(), "");

        // Simulamos la llegada de secuencias OSC y texto por el procesador
        session
            .processor
            .advance(&mut session.term, b"linea uno\r\nlinea dos\r\n");
        let tail = session.screen_tail(1);
        assert_eq!(tail, "linea dos");

        let tail2 = session.screen_tail(2);
        assert_eq!(tail2, "linea uno\nlinea dos");
    }
}
