# Rewrite PORT to Blood

Rewrite the whole PORT project (Rust workspace: term-core, plugin-api, plugin-sdk, port-app, in-process plugins, packaging) in Blood (anomalyco/blood v0.0.19, pre-alpha). Verified on nixos-laptop; Rust code stays in git history.

## Specs

S1: "siguiendo las reglas de agents md, vamos a reescribir todo este proyecto a blood el nuevo lenguaje de programación"

## Tasks

T1 Toolchain: install Blood 0.0.19 on nixos-laptop and verify `blood test --engine vm` plus Clang 21 via nix shell
T2 Branch and scaffold: branch feat/blood-rewrite, preserve pre-existing WIP in a stash, create blood/ workspace skeleton
T3 Port plugin-sdk (protocol + runtime) to Blood with tests
T4 Port term-core (pty, session, frame, input, overlay, graphics, sysinfo, program_status) to Blood with tests
T5 Port plugin-api (hooks, registry, config, host, install, services, watch, health, native) to Blood with tests
T6 Port port-app (UI on pkg/ui, menu, view, agent detection, keys, metrics, cli, images) to Blood
T7 Packaging: flake.nix, scripts, CI, README for Blood build; remove Rust crates when parity is verified
T8 Delivery: RDD review, PR, merge, release

## Log

L1 — User: "siguiendo las reglas de agents md, vamos a reescribir todo este proyecto a blood el nuevo lenguaje de programación"
L2 — Decisions: rewrite happens on branch feat/blood-rewrite; Rust reference code stays until Blood parity is verified; pre-existing staged WIP (mobile plugin + AGENTS.md) preserved in git stash@{0}; Blood toolchain installed on nixos-laptop at ~/.local/blood (v0.0.19); verification runs on nixos-laptop with `blood test --engine vm` or `nix shell nixpkgs#clang nixpkgs#lld -c ...` for native builds.
L3 — Evidence: blood 0.0.19 (#5e13f0cd) installed on nixos-laptop; smoke test `blood new` + `blood test --engine vm` passed (1 executed, 1 passed); clang 21.1.8 available via nix shell; no other session owns /home/loonbac/Proyectos/port.
L4 — T3 plugin-sdk ported to Blood under `blood/`: `blood/workspace.blood`, `blood/plugin-sdk/package.blood`, `blood/plugin-sdk/src/protocol.blood` (port.plugin_sdk.protocol), `blood/plugin-sdk/src/runtime.blood` (port.plugin_sdk.runtime), `blood/plugin-sdk/src/protocol_tests.blood`, `blood/plugin-sdk/src/runtime_tests.blood`. Wire format matches Rust (internally tagged `t` objects; `@derive(std.Json)` for Binding/Appearance/PluginManifest); 5 protocol + 11 runtime tests covering every Rust test. Verified on nixos-laptop (Blood 0.0.19, clang via nix shell): `blood check` ok; `blood test` → `ok listed=0 picked=16 executed=16 passed=16 failed=0 skipped=0 refused=0`.
L5 — T4 term-core (first slice) ported to Blood under `blood/term-core/` (`port_term_core`, added to `blood/workspace.blood`): `blood/term-core/package.blood`, `blood/term-core/src/frame.blood` (`port.term_core.frame`), `input.blood`, `overlay.blood`, `program_status.blood`, `sysinfo.blood`, plus sibling test files `frame_tests.blood` (14), `input_tests.blood` (11), `overlay_tests.blood` (4), `program_status_tests.blood` (8), `sysinfo_tests.blood` (5). Adaptations: `frame.blood` builds `Frame` from a library-independent `GridSnapshot` (decoupled from Rust's `alacritty_terminal::Term`, with a placeholder `PlacedImage` for the future graphics slice); `sysinfo.blood` uses `std.sys.Fs` + `std.os.linux()` for `/proc/<pid>/{stat,comm,task/<pid>/children}` and an `extern service PosixSysinfo` (`tcgetpgrp`, `readlink`) declared in `package.blood` FFI symbols. Verified on nixos-laptop (Blood 0.0.19, clang via nix shell): `blood check` ok; `blood test` → `ok listed=0 picked=58 executed=58 passed=58 failed=0 skipped=0 refused=0` (16 plugin-sdk + 42 term-core).
L6 — T4 term-core (graphics slice) ported to Blood under `blood/term-core/src/`: `graphics.blood` (`port.term_core.graphics`, DCS/APC scanner), `graphics_sixel.blood` (`port.term_core.graphics_sixel`, Sixel decoder with VT340 palette), `graphics_kitty.blood` (`port.term_core.graphics_kitty`, Kitty Graphics parser + manual Base64 decoder), `graphics_store.blood` (`port.term_core.graphics_store`, image/placement store with `PlacedImage`, `Pixels`, `Origin`, `Effect`, PNG header dimensions). `frame.blood` now uses the real `port.term_core.graphics_store.PlacedImage` in `Frame.images`/`build_with` (placeholder removed); `frame_tests.blood` stays green. Tests in sibling files `graphics_tests.blood` (20, ported from `crates/term-core/tests/graphics_contract.rs`) and `graphics_kitty_tests.blood` (13, ported from `crates/term-core/tests/kitty_contract.rs`); no inline `#[test]` existed in the Rust graphics sources. Adaptations: `Store.add_sixel` takes `move image`; `Store.apply` needs `std.sys.Fs` for `Payload.File`/`TempFile` (Rust used `std::fs`); `Fn`-free closures, fixed slices copied into owned `Vec`s, `Pixels` stored by value (replaces `Arc<Pixels>`). Not ported yet: `session_contract/graphics.rs` (needs `pty`/`session`), per instructions. Verified on nixos-laptop (Blood 0.0.19, clang via nix shell): `blood check` ok; `blood test` → `ok listed=0 picked=91 executed=91 passed=91 failed=0 skipped=0 refused=0` (16 plugin-sdk + 42 previous term-core + 33 graphics).
