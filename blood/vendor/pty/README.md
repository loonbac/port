# pty

Cross-platform pseudo-terminal package (`namespace pty`) for spawning interactive child processes
behind a structurally linear `Pty` handle.

## API

### Types

- `WinSize { rows, cols, xpixel = 0, ypixel = 0 }` — cell and optional pixel dimensions
  (`WinSize.new(rows, cols)`).
- `ProcessId` — sealed OS process ID (`ProcessId.raw(id) -> u32`).
- `WaitHandle` — borrowed platform-native handle: `PosixFd(i32)` (pollable for read readiness) or
  `WindowsPipe(u64)` (raw synchronous anonymous output pipe handle for `PeekNamedPipe`, NOT
  waitable with `WaitForSingleObject`; `.as_raw_fd()`, `.as_windows_handle()`). Never close directly.
- `Signal` — `Hangup`, `Interrupt`, `Quit`, `Terminate`, `Kill`. Mapped to real `<signal.h>`
  constants in `pty.c` on POSIX; on Windows ConPTY, `Interrupt` writes Ctrl-C (`0x03`), `Quit`
  writes `0x1C`, and `Hangup` / `Terminate` / `Kill` terminate the child's Job Object.
- `ExitStatus` — `Exited(u32)`, `Signaled(u32)`, or `Unknown` (`.is_success()`, `.code()`,
  `.signal()`). Avoids the POSIX `128 + sig` ambiguity so `exit 137` stays `Exited(137)`.
- `LineMode` — `CanonicalEcho`, `CanonicalNoEcho`, `RawEcho`, `RawNoEcho`, or `Unknown`.
  Combined `ICANON`/`ECHO` line-discipline state returned by `Pty.line_mode`, with
  `LineMode.is_password_prompt(m) -> bool` returning `true` only for `CanonicalNoEcho` (`ICANON`
  on, `ECHO` off — e.g. `sudo`, `ssh`, `read -s`), not raw TUIs or shell line editors
  (`RawNoEcho`).
- `EchoState` — `Enabled`, `Disabled`, or `Unknown`. Line-discipline echo state returned by
  `Pty.echo_state` (derived from `LineMode`).
- `EnvPolicy` - `Inherit`, `Overlay { set = [], unset = [] }` (`unset` drops inherited keys; `set` applies after, so `set` wins on overlap and later duplicate keys win), or
  `Clear(Vec<(str, str)>)` (empty baseline).
- `SpawnOptions { cwd = "", env = .Inherit, size = WinSize.new(24, 80), raw_win_args = .None }` —
  `SpawnOptions.new(size)`.
- `PtySys` — `shareable extern service` backed by `pty.c` (`blood_pty_*`) on Linux/macOS and direct
  `kernel32.dll` calls on Windows.

### `Pty` lifecycle

`Pty` carries a private `linear struct` guard, so every spawned handle must be consumed by
`Pty.close(move p)` or `Pty.kill_and_close(move p)`.

- `Pty.spawn(program, args, options) -> Pty needs { PtySys } fails { std.sys.IoError }` — spawns
  `program` (`argv[0] = program`) attached to a fresh PTY.
- `Pty.read_some(mut p, mut into) -> u64 needs { PtySys, std.os.Libc } fails { std.sys.IoError }` —
  appends one read into `into`, returning `0` and marking `is_eof` on EOF (including Linux `EIO`
  and Windows `ERROR_BROKEN_PIPE`).
- `Pty.read_within(mut p, mut into, timeout: std.time.Duration) -> u64` — waits at most `timeout`
  (non-positive durations poll once), failing `IoKind.TimedOut` without modifying `into`.
- `Pty.write_some(mut p, bytes) -> u64` — performs one write attempt, returning the exact byte count
  accepted (`0` when `bytes` is empty). On POSIX, retries `EINTR` and fails `IoKind.WouldBlock` when
  a non-blocking descriptor cannot accept bytes immediately. On Windows ConPTY, submits a single
  overlapped `WriteFile` of up to 64 KiB, drains unread output into the bounded 4 MiB buffer while
  pending, and cancels cleanly if not accepted within one poll slice — returning any bytes
  transferred or failing `IoKind.WouldBlock` (or `IoKind.BrokenPipe` if the child exited).
- `Pty.write_all(mut p, bytes)` — writes all bytes, retrying partial writes and `EINTR`. On Windows
  ConPTY, writes through an overlapped named input pipe in up to 64 KiB chunks while draining the
  256 KiB output pipe into a bounded 4 MiB internal buffer (0-alloc when empty), served first by
  `read_some`/`read_within`. If the 4 MiB buffer fills while more output is waiting and a write is
  still pending, the pending write is cancelled and drained (`CancelIoEx` + `GetOverlappedResult`)
  and the call fails `IoKind.WouldBlock` (or `IoKind.BrokenPipe` if the child exits while pending).
- `Pty.resize(p, size)` — updates dimensions (`TIOCSWINSZ` on POSIX, `ResizePseudoConsole` on
  Windows).
- `Pty.signal(mut p, sig)` — delivers `sig` without closing the PTY. Probes whether the child has
  already exited before signaling (caching its `ExitStatus` and failing `ESRCH` without signaling).
- `Pty.try_wait(mut p) -> Option<ExitStatus>` — non-blocking wait. Caches the first observed
  `ExitStatus` so repeated calls and final close never wait on or signal a recycled PID.
- `Pty.is_eof(p) -> bool` — whether a read has reached EOF.
- `Pty.line_mode(p) -> LineMode needs { PtySys }` — queries the slave line-discipline `ICANON` and
  `ECHO` flags via `tcgetattr` on Linux/macOS; returns `LineMode.Unknown` after EOF or child exit,
  on `tcgetattr` failure, on Windows ConPTY, and on Wasm.
- `Pty.echo_state(p) -> EchoState needs { PtySys }` — derived from `Pty.line_mode`; returns
  `Enabled` for `CanonicalEcho`/`RawEcho`, `Disabled` for `CanonicalNoEcho`/`RawNoEcho`, and
  `Unknown` whenever `Pty.line_mode` is `Unknown`.
- `Pty.wait_handle(p) -> WaitHandle` / `Pty.process_id(p) -> ProcessId`.
- `Pty.close(move p) -> ExitStatus` — graceful close with a 2,000 ms (`CLOSE_GRACE_MS`) grace wait
  before escalating to `SIGKILL` / `TerminateJobObject` (returns the cached status without touching
  the PID if already reaped via `try_wait` or `signal`). Drain output to EOF first if you want the
  child's normal exit code without racing `SIGHUP`. `CLOSE_GRACE_MS` is the pre-escalation grace
  wait, not a strict total wall-clock ceiling; **offload to a background worker whenever a UI event
  loop remains running** without calling `join`/`join_ok`, blocking `recv`, or exiting an enclosing
  task `scope` on the UI thread (single-window callers already exiting `main` may wait inline after
  closing their window to run the bounded teardown and reap the child when possible).
- `Pty.kill_and_close(move p) -> ExitStatus` — on POSIX, sends `SIGKILL` to the child session and
  leader before closing the master descriptor (so `SIGHUP` cannot win), closes the master descriptor
  so unread output cannot stall teardown on macOS, and reaps with a bounded 500 ms wait (returning
  `Unknown` if still unkillable). On Windows, terminates the Job Object before `ClosePseudoConsole`.
  Returns the cached status if already reaped. Not bound by a strict total wall-clock ceiling;
  **offload to a background worker whenever a UI event loop remains running** without calling
  `join`/`join_ok`, blocking `recv`, or exiting an enclosing task `scope` on the UI thread
  (single-window callers already exiting `main` may wait inline after closing their window to run
  the bounded teardown and reap the child when possible).

## Platform support

- **Linux & macOS:** `pty.c` (`posix_openpt` with `O_CLOEXEC`, `grantpt`, `unlockpt`, `ptsname_r`,
  `setsid`, `TIOCSCTTY`, `TIOCSWINSZ`, `FD_CLOEXEC` error pipe, session-wide signaling). Downstream
  packages opt in with `Dep { name: "pty", allow_ffi: true }` and wire `pty.PtySys` alongside
  `std.os.Libc`.
- **Windows:** pure-Blood ConPTY (`win_conpty.blood`) via `kernel32.dll` (overlapped
  `CreateNamedPipeW` 64 KiB input pipe, 256 KiB `CreatePipe` output pipe, `CreatePseudoConsole`,
  `PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE`, `CREATE_SUSPENDED` +
  `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` Job Object before `ResumeThread`). Explicit
  `lpApplicationName` resolution searches only effective `PATH` (never CWD), trying `name.exe`
  before bare `name` for extensionless commands, and rejects `.bat`/`.cmd` (including trailing
  dots/spaces and NTFS ADS). Output reads use `PeekNamedPipe` with a persistent 50 ms post-exit
  drain deadline (`GetTickCount64`); `close` drains output during the grace wait, terminates the
  Job Object before `ClosePseudoConsole`, and closes the output pipe right before
  `ClosePseudoConsole`.
- **Wasm:** unsupported; fails with `std.os.ENOSYS` (`IoKind.Other { code: std.os.ENOSYS }`).
