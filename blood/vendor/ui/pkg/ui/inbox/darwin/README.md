# `ui.inbox.darwin`

Pure-Blood Darwin main-queue completion adapter over `ui.inbox` and `objc` (`caps: []`, zero C sources, zero global state).

## Contract

- `DarwinInboxAdapter` is owned by the UI/main thread and wraps a bounded `ui.inbox.TicketTable` plus a fixed-capacity staging ring guarded by `Shared<Mutex<...>>`.
- Producers post only POD `(Ticket, Outcome)` values via `post_completion` or a cloned `CompletionSender` (`clone_sender` / `post` / `release`). No Blood object pointers cross threads.
- Wakeups are coalesced via `wake_pending`: the first post after a clear arms `wake_pending`, releases the mutex, and calls `objc.dispatch_async_main_f(wake_ctx, wake_fn)`. `flush_on_main` clears `wake_pending` and drains the entire staging ring in one mutex hold before feeding `TicketTable.finish`, preventing lost wakes.
- Every completion is returned with an explicit ownership verdict: `PostStatus.Full` / `PostStatus.Closed` on post rejection, `drain` for accepted entries, `rejected` for non-`Accepted` or unflushed-on-close entries, and `dropped` for undrained accepted entries on `close_endpoint` or `close`.
- Off Darwin, `objc.dispatch_async_main_f` returns `false` cleanly while preserving coalescing semantics.

## Verification

```sh
blood check pkg/ui/inbox/darwin/
blood test pkg/ui/inbox/darwin/
blood lint pkg/ui/inbox/darwin/
```