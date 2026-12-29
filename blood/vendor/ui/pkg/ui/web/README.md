# ui.web

Reusable browser host adapter for `ui.App` (`namespace ui.web`; `caps: []`, depends on `ui`, `ui.authority`, `ui.doc`, and `abi`). Provides a zero-import, growable 12-plane frame snapshot, accessibility projection, portal placement, and input/edit bridge alongside browser JavaScript modules.

## Key files

- `package.blood` — package manifest
- `surface.blood` — Blood-side `Surface` over headless `ui.Scene` and `ui.Window`, exposing `FrameHeader` and plane reads
- `surface_tests.blood` — Blood unit tests
- `js/abi.js`, `js/abi_check.js` — JS wire contract and drift check against `pkg/ui` and `surface.blood`
- `js/window.js`, `js/host.js` — WebAssembly window loader (`openWindow`), scheduling, overlay canvas, and host entry (`start`)
- `js/render.js`, `js/editor.js`, `js/trap.js` — quad/label renderer, UTF-16/UTF-8 DOM editor bridge, and wasm32 trap decoder
- `js/window_render_test.js` — standalone JS regression suite (`bun pkg/ui/web/js/window_render_test.js` or `node`)

## Check & test

```sh
blood check pkg/ui/web/
blood test pkg/ui/web/
```
