//! Despacho gráfico de la sesión: imágenes del flujo, su origen en el
//! cursor, las consultas de tamaño CSI y la ventana de synchronized output.

use alacritty_terminal::term::TermMode;

use super::Session;
use crate::graphics::kitty::Command;
use crate::graphics::GraphicsEvent;

impl Session {
    /// Responde las consultas de tamaño CSI 14/16/18t y las saca del flujo.
    ///
    /// alacritty_terminal 0.26 no las despacha (los helpers existen pero sin
    /// llamadores): sin respuesta, los clientes caen a valores por defecto
    /// (p. ej. la celda 9x18 que asume Pi) y dimensionan mal las imágenes.
    /// El resto de una secuencia cortada entre segmentos vive en
    /// `size_query_pending` y se reintenta con el siguiente segmento plano.
    pub(super) fn filter_size_queries(&mut self, bytes: &[u8], reply: &mut Vec<u8>) -> Vec<u8> {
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
    pub(super) fn note_sync_markers(&mut self, bytes: &[u8]) {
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
    /// Pinta en el almacén lo que el escáner sacó del flujo.
    ///
    /// El orden importa: el origen se lee ANTES de mover el cursor, porque el
    /// ancla de la imagen es donde estaba el cursor cuando llegó la secuencia.
    pub(super) fn handle_graphics(&mut self, event: GraphicsEvent, reply: &mut Vec<u8>) {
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
}
