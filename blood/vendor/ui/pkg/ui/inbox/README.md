# `ui.inbox`

Pure-Blood, renderer-free generational ticket table for async host completions (`caps: []`, zero OS dependencies).

## Contract

- Reserve a `Ticket` *before* launching native work; capacity is bounded at construction.
- Hand only the packed POD `Ticket.raw()` (`(gen << 32) | slot`, `gen >= 1`) to native producers, never Blood pointers.
- `finish` returns `FinishStatus` (`Accepted`, `Stale`, `Duplicate`, `Cancelled`, `Closed`) so the provider knows with certainty whether the inbox accepted ownership of `payload_id` or the provider must dispose it immediately.
- `cancel` transitions an `InFlight` ticket to `Cancelling` and keeps its slot reserved until `finish` signals producer quiescence, bounding live in-flight native work.
- `close_endpoint` marks in-flight tickets `Cancelling`, flushes already-completed (undrained) entries for that endpoint into `dropped` for disposal, and bumps the endpoint generation.
- `Inbox.Memory` / `MemoryInboxCtrl` provide a `TestTier.Pure` service double backed by `Shared<Mutex<TicketTable>>`.

## Verification

```sh
blood check pkg/ui/inbox/
blood test pkg/ui/inbox/
blood lint pkg/ui/inbox/
```