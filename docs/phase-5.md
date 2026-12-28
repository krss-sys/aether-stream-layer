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

## 📅 Day 12 — Epoll RAII wrapper

**What was done:**
- Added `include/epoll.hpp` + `src/epoll.cpp`: `Epoll` class holding a `FileDescriptor` (from `epoll_create1(EPOLL_CLOEXEC)`), with `add`/`mod`/`del` (return `bool`) and `wait` (returns event count; `EINTR` → 0).
- `epoll_event.data.u64` carries the connection `id`, not a pointer or raw fd.
- Added `bool set_nonblocking(int fd)` to `net_io` (`fcntl(F_GETFL)` + `F_SETFL | O_NONBLOCK`).
- Added `tests/test_epoll.cpp`: timeout → 0, data → `EPOLLIN`, `del` stops events, peer close → `EPOLLIN|EPOLLHUP` with `recv == 0`.

**Decisions:**
- **D24 — `add`/`mod`/`del` return `bool`, never throw.** A failure is a single connection's problem (`ENOMEM`, bad fd), not a reason to take the server down. The caller closes that connection and continues.

**Verification:**
- `./build/aether_tests --gtest_filter='Epoll.*'` → green.
- ASan and TSan → green.

---

## 📅 Day 13 — Non-blocking accept loop with EMFILE handling

**What was done:**
- `listen_start`: listen socket created with `SOCK_NONBLOCK | SOCK_CLOEXEC`; reserve fd (`/dev/null`) opened.
- `accept_one`: `accept4(..., SOCK_CLOEXEC)` — **client fd stays blocking** (see decision D26); `TCP_NODELAY` set.
- `accept_ready()`: loops `accept4` until `EAGAIN`; `EINTR`/`ECONNABORTED` retry; `EMFILE` uses the reserve fd (drop one pending connection, reopen reserve, warn).
- `run()`: on `POLLIN`, calls `accept_ready()`.

**Decisions:**
- **D25 — `EMFILE` uses a reserve fd, not `sleep`.** A `sleep` in the reactor would freeze the whole loop. The reserve fd lets the kernel drain the backlog and keeps the server responsive.
- **D26 — Client fd remains blocking on Day 13.** `recv_some`/`handle_session` are blocking (Phase 2/4); setting the client non-blocking here causes a busy loop on `EAGAIN`. Non-blocking client + epoll reactor is Day 16.

**Verification:**
- `nc` × 5 + `aether_cli ping` → `OK`.
- `ulimit -n 32`, 40 `nc`, `pkill nc`, wait, `ping` → `OK`; server logged `EMFILE, dropped a pending connection` and stayed responsive.

---

## 📅 Day 14 — Connection: state and non-blocking read path

**What was done:**
- Added `include/connection.hpp` + `src/connection.cpp`: per-connection state (`fd_`, `decoder_`, `out_`, `out_off_`, `last_activity_`, `id_`, `peer_closed_`).
- `on_readable(Broker&)`: loops `::recv` (non-blocking) until `EAGAIN` or the 64 KiB read budget; `recv == 0` marks peer closed; `ECONNRESET` logs and closes; frames go through `dispatch_request` and `encode_frame`, appended to `out_`.
- Added `config::kReadBudget = 64 KiB`.
- Added `tests/test_connection.cpp` (`socketpair` non-blocking): one byte at a time, three coalesced frames, oversized header, peer close.

**Decisions:**
- **D27 — `recv_some`/`recv_exact` are blocking-only.** On a non-blocking socket `EAGAIN` means "no data yet"; `recv_some` treats it as a timeout and loops, spinning at 100% CPU. `Connection::on_readable` uses `::recv` directly and breaks on `EAGAIN`. A comment in `net_io.hpp` records this.

**Verification:**
- `./build/aether_tests --gtest_filter='Connection.*'` → green.
- ASan and TSan → green.

---

## 📅 Day 15 — Write path, backpressure, half-close

**What was done:**
- `Connection::flush(Broker&)`: loops `::send(..., MSG_NOSIGNAL)` from `out_off_` until done or `EAGAIN`; clears `out_` and resets `out_off_` when drained; after draining, if `pending_out() < kOutLowWater`, calls `process_frames` to resume frames left in the decoder.
- `process_frames(Broker&)`: drains `FrameDecoder` into `out_` while `pending_out() < kOutHighWater`; closes on `kOutHardCap`.
- `want_read()` now also returns false when `pending_out() >= kOutHighWater` (backpressure).
- Half-close: `recv == 0` marks `peer_closed_` but `flush` still drains `out_`; `closed()` is `peer_closed_ && out_off_ >= out_.size()`.
- `config.hpp`: `kOutHighWater` (1 MiB), `kOutLowWater` (256 KiB), `kOutHardCap` (4 MiB).
- `tests/test_connection.cpp`: flush partial then drain, high-water toggles `want_read`, half-close still receives response, many FETCHes with a slow reader.

**Decisions:**
- **D28 — Two watermarks (high/low), not one.** A single threshold would flap: `want_read` would toggle every time `out_` hovers around it. High stops reading, low resumes; the gap is hysteresis.
- **D29 — Frames left in the decoder are resumed by `flush`, not by waiting for `EPOLLIN`.** If a client has already sent requests and then waits for responses, the socket has nothing new to report; `flush` must call `process_frames` once `out_` drops below the low watermark.
- **D30 — `recv == 0` does not discard pending output.** Half-close marks the peer closed but `out_` is still flushed before `closed()` becomes true.

**Verification:**
- `./build/aether_tests --gtest_filter='Connection.*'` → green.
- ASan and TSan → green.

---

## 📅 Day 16 — EventLoop

**What was done:**
- Added `include/event_loop.hpp` + `src/event_loop.cpp`: `EventLoop` owning `Epoll`, `unordered_map<uint64_t, unique_ptr<Connection>> conns_`, `listen_fd_`, `Broker&`, `reserve_fd_`.
- `run()`: `epoll_wait` with 100 ms timeout, checks `g_stop` (shutdown within ~100 ms); dispatches each event.
- Listen fd registered with `id = 0` (`kListenId`); each accepted connection gets a monotonically increasing `id` (`next_id_++`), never reused.
- `dispatch_event`: looks up the connection by `id` from `event.data.u64` (no raw pointer or fd); `EPOLLERR|EPOLLHUP` → close; `EPOLLIN` → `on_readable`; `EPOLLOUT` → `flush`; then `update_mask` from `want_read()`/`want_write()`.
- `accept_ready`: `accept4(..., SOCK_NONBLOCK | SOCK_CLOEXEC)` in a loop until `EAGAIN`; `EMFILE` uses the reserve fd (drop one pending connection, restore reserve, log).
- `TcpServer::run()` now runs the `EventLoop`; `ThreadPool pool_` and the old poll/accept path were removed (`ThreadPool` class remains until Day 19).
- `config.hpp`: `kReadBudget`, `kOutHighWater`, `kOutLowWater`, `kOutHardCap` use `ULL` suffixes.

**Decisions:**
- **D31 — Look up connections by `id`, never by pointer or fd.** A single `epoll_wait` returns many events; if event A closes fd 7 and event B accepts a new connection that reuses fd 7, a stale event could hit the wrong connection. `id`s are never reused.
- **D32 — Listen fd uses id 0; client ids start at 1.** `dispatch_event` branches on `id == kListenId`.
- **D33 — `epoll_wait` timeout stays at 100 ms.** It bounds shutdown latency (≤ 100 ms) and costs ~10 wakeups/s when idle; `top` shows `%CPU ≈ 0`.

**Verification:**
- `./build/aether_tests --gtest_filter='Connection.*'` → green.
- `./tests/e2e/quickstart.sh build` → `E2E OK`.
- `./build/aether_frame_torture` → `[ALL PASS]`.
- `strace -f -e trace=epoll_wait ./build/aether_server 8080` shows `epoll_wait` in a loop.
- `top -p $(pgrep aether_server)` shows `%CPU ≈ 0` while idle.

---

## 📅 Day 17 — Idle timeout, connection limit, ServerOptions

**What was done:**
- `config.hpp`: added `struct ServerOptions { uint16_t port = kDefaultPort; std::size_t max_connections = 10000; int idle_timeout_ms = 60000; };`.
- `EventLoop` constructor takes `config::ServerOptions`; stores `opts_` and `last_sweep_`.
- `sweep_idle()`: runs once per second from `run()`, walks `conns_`, closes any connection whose `now - last_activity() > idle_timeout_ms` (`epoll_.del` + `conns_.erase`).
- `accept_ready()`: if `conns_.size() >= opts_.max_connections`, the accepted fd is closed immediately, a Warn is logged, and the loop continues.
- `Connection::last_activity()` getter (public) added for `sweep_idle`.
- `TcpServer` and `main.cpp` take `ServerOptions` (port from `argv[1]`).
- `tests/test_event_loop.cpp`: idle connection closed (~200 ms), active PING connection not closed, third connection rejected at `max_connections = 2`.

**Decisions:**
- **D34 — Idle sweep once per second, O(n) over `conns_`.** With a few thousand connections this is tens of microseconds per second (~0.01% CPU). A timer wheel is the improvement path if measurements ever demand it.
- **D35 — `last_activity_` is updated on read, not on write.** Idle timeout means "client has not sent anything for too long". A slow reader that only receives (server writes) is still idle and should be closed; otherwise a client that never sends could hold a connection forever.
- **D36 — Over the connection limit, the accepted fd is closed immediately.** Leaving it in the accept backlog would make the client think it is connected. Immediate close gives the client a clean EOF.
- **D37 — `ServerOptions` is a runtime struct, not `constexpr`.** Tests need to set short timeouts and small limits (e.g. 200 ms, max 2) without rebuilding.

**Verification:**
- `./build/aether_tests --gtest_filter='EventLoop.*'` → green.
- ASan and TSan → green.
- `./tests/e2e/quickstart.sh build` → `E2E OK`; `aether_frame_torture` → `[ALL PASS]`.

---

## 📅 Day 18 — Connection stress measurement

**What was done:**
- Added `tools/aether_conn_stress.cpp`: opens N connections (non-blocking connect, single-thread `poll`), holds `hold_sec` (≤ 50 s), sends a PING frame every 20 s to avoid the 60 s idle timeout. Added to `CMakeLists.txt`.
- Measured the epoll build (v0.5.0) against the blocking build (v0.4.0) at N = 2000 and N = 10000, hold = 50 s, Release.

**Measured (N = 10000, hold = 50 s, Release):**

| Metric | v0.4.0 (ThreadPool) | v0.5.0 (epoll) |
|---|---|---|
| Threads | 10 | 2 |
| VmRSS | 5372 kB | 5572 kB |
| Established (`ss`) | 10000 | 10000 |
| CPU idle | 0.0% | 0.0% |
| Stress result | PASS 10000/10000, pings=20000 | PASS 10000/10000, pings=20000 |

**Commands:**
```bash
ulimit -n 20000
./build-release/aether_server &          # v0.5.0
./build-release/aether_conn_stress 127.0.0.1 8080 10000 50 &
sleep 15
ls /proc/$(pidof aether_server)/task | wc -l
grep VmRSS /proc/$(pidof aether_server)/status
ss -tn state established '( sport = :8080 )' | wc -l
top -b -n 1 -p $(pidof aether_server) | tail -2
wait
```

**Decisions:**
- **D38 — Stress tool is a single-thread non-blocking client, not thread-per-connection.** N = 10000 threads would exhaust WSL limits and add noise; one thread + `poll` keeps the measurement about the server.
- **D39 — The stress result contradicts the Day 11 claim, and the contradiction is left open.** Day 11 reported: 8 idle `nc` connections pin all 8 pool workers; a 9th client blocks. Day 18 measured: v0.4.0 (8 pool workers, `kWorkerCount = 8`) passes 10000 connections. Both cannot be true under the same mechanism. The likely difference is how a worker is held: an idle `nc` sends nothing, so a blocking `recv` keeps the worker forever; a stress connection sends a PING every 20 s, so the worker is released between requests. This has not been verified against `src/tcp_server.cpp` of v0.4.0 — it is a hypothesis, not a finding. Re-read `tcp_server.cpp` and reproduce the 8-`nc` case before treating either number as the blocking-model limit.

**Verification:**
- v0.5.0: threads=2, VmRSS≈5.5 MB, 10000 established, CPU≈0%, stress PASS.
- v0.4.0: threads=10, VmRSS≈5.4 MB, 10000 established, CPU≈0%, stress PASS.


