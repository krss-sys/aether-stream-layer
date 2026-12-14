# Phase 5 — Event-driven I/O with epoll

> **Status:** 🚧 in progress

## 📅 Day 11 — Event loop design decisions

**What was done:**
- Reproduced the blocking-model limit: 8 idle `nc` connections pin all 8 pool workers; a 9th client (`aether_cli ping`) blocks until a worker frees up.
- Recorded the event-loop design decisions below.

**Decisions:**
- **D20 — Level-triggered, not edge-triggered.** `epoll_wait` reports a ready fd every time until it is drained. Simpler, harder to lose events. Edge-triggered would require draining every fd in one go and is easy to get wrong.
- **D21 — One reactor thread.** A single thread runs `epoll_wait` and serves all connections. Idle connections cost an fd, not a thread.
- **D22 — Broker commands are handled inside the reactor.** `PING`, `FETCH`, `COMMIT` are in-memory and fast (O(1) or O(max_msgs)), so they run inline. Only `PRODUCE` goes through the bounded ingest queue, preserving the ACK-fast, append-async behaviour from Phase 4.
- **D23 — `EPOLLOUT` is registered only while there is pending output.** Registering it permanently spins the loop at 100% CPU because a socket is almost always writable.

**Not in Phase 5:**
- Thread-per-connection is removed in Day 19.
- No edge-triggered mode, no `io_uring`.

**Verification:**
- *(to be filled as the phase progresses)*

---

