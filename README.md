<div align="center">

<img src="docs/assets/hero.svg" alt="AETHER STREAM LAYER: produce frames flowing through an epoll reactor to an in-memory broker, with acknowledgements flowing back" width="100%">

<br>

[![Build and Test](https://github.com/krss-sys/aether-stream-layer/actions/workflows/build.yml/badge.svg)](https://github.com/krss-sys/aether-stream-layer/actions/workflows/build.yml)
[![Static Analysis](https://github.com/krss-sys/aether-stream-layer/actions/workflows/lint.yml/badge.svg)](https://github.com/krss-sys/aether-stream-layer/actions/workflows/lint.yml)

<img src="docs/assets/chips.svg" alt="C++20, Linux/POSIX, CMake 3.16+, no runtime dependencies, ASan TSan UBSan, MIT license" height="26">

<br><br>

**A from-scratch C++20 TCP message broker: length-prefixed framing, an in-memory topic log, consumer-group offsets and a bounded ingest queue, served by a single-threaded epoll reactor on raw Linux sockets with zero runtime dependencies.**<br>
The foundation of an AP-oriented streaming layer for the **Aether Platform**.

[Overview](#-overview) · [Architecture](#-architecture) · [Delivery semantics](#-delivery-semantics) · [Wire protocol](#-wire-protocol) · [Quick start](#-quick-start) · [Testing & quality](#-testing--quality) · [Design notes](#-design-notes) · [Known limitations](#-known-limitations) · [Structure](#-project-structure) · [Roadmap](#-roadmap)

</div>

<br>

<img src="docs/assets/divider.svg" alt="" width="100%">

## 🧭 Overview

Aether Stream Layer answers the unglamorous questions first: *how do you get whole messages out of a TCP byte stream, survive hostile input, serve many clients with bounded resources, and shut down cleanly?* Phase 4 built a small broker on top of those answers. Phase 5 moved it onto an `epoll` reactor, so an idle client costs a file descriptor instead of a thread.

<img src="docs/assets/stats.svg" alt="2 server threads, 10,000 connection limit, 1 MiB max frame, 65,536 ingest queue, 69 unit tests, 4 CI build configs" width="100%">

> [!IMPORTANT]
> **Where the project stands: end of Phase 5.** One reactor thread serves every connection and one broker worker appends to the topic logs. `PRODUCE` is acknowledged into a bounded ingest queue, `FETCH` reads by offset for a consumer group, and `COMMIT` records progress. The wire format is [protocol v1](docs/PROTOCOL.md).
> **Not built yet:** log retention and benchmarks (Phase 6), server CLI flags and graceful drain (Phase 7). There is deliberately **no on-disk persistence**: this is an AP, in-memory design. See [Known limitations](#-known-limitations) for the honest list.

### What's in the box

- 🧱 **Framing**: `Length (4 B, big-endian) | Payload`, with a hard 1 MiB cap enforced *before* any allocation.
- 📜 **Protocol v1**: `Command(1) | TopicLength(2 BE) | Topic | Body`; commands `PING`, `PRODUCE`, `FETCH`, `COMMIT`; status `kOk` / `kBusy` / `kBadRequest`.
- ⚡ **Event-driven I/O**: level-triggered `epoll`, non-blocking sockets, write backpressure, half-close support, idle timeout and a connection limit.
- 🧠 **In-memory broker**: `TopicLog` (append-only `deque` with offsets), `OffsetTracker` (per `(topic, group)`), a bounded `ThreadSafeQueue` for ingest, and one `std::jthread` worker.
- 🛡️ **ACK = accepted, not stored**: `kOk` means "in broker memory". A crash can lose acknowledged-but-unlogged messages, and that is documented.
- 🧯 **Clean shutdown**: `SIGINT` / `SIGTERM` flip an atomic flag; `Broker::stop()` drains the ingest queue before joining the worker.
- 🧪 **Test & diagnostics kit**: GoogleTest suite, a network torture tool, an e2e quickstart script, a CLI client and sanitizer builds.

<img src="docs/assets/divider.svg" alt="" width="100%">

## 🔌 Architecture

<img src="docs/assets/architecture.svg" alt="Clients connect to one epoll reactor thread that reads, decodes, dispatches and writes. PRODUCE goes through a bounded ingest queue to a broker worker thread that appends to the topic log." width="100%">

**How one `PRODUCE` is served**

1. **Accept.** `EventLoop::run()` waits in `epoll_wait` (100 ms). When the listening socket is readable, `accept4(SOCK_NONBLOCK | SOCK_CLOEXEC)` loops until `EAGAIN`; each new connection gets an id that is never reused.
2. **Read.** `Connection::on_readable` calls `recv` until `EAGAIN` or the 64 KiB read budget, then feeds `FrameDecoder`. There is no hand-off to another thread.
3. **Decode.** `decode_request` parses protocol v1. A malformed payload gets `kBadRequest` and the connection stays open; an oversized frame header closes it.
4. **Dispatch.** `dispatch_request(Broker&, const Request&)` is a pure function with no socket and no I/O, so tests call it directly.
5. **Ingest.** `PRODUCE` validates the message size, creates the topic if needed (bounded by `kMaxTopics`) and `try_push`es into the ingest queue. Result: `kOk`, or `kBusy` when the queue is full.
6. **Reply and append.** The response is queued on the connection and sent when `epoll` reports `EPOLLOUT`. Independently, the broker worker drains the queue into the topic's `TopicLog`.

> [!NOTE]
> **One reactor thread serves all connections.** `PING`, `FETCH` and `COMMIT` run inline in that thread. Decisions D20–D39 are in [`docs/phase-5.md`](docs/phase-5.md).

<img src="docs/assets/reactor.svg" alt="One turn of the event loop: epoll_wait, accept4, receive and decode, dispatch, send, update the event mask and sweep idle connections." width="100%">

<details>
<summary><b>Show the connection lifecycle as a sequence diagram</b></summary>

```mermaid
sequenceDiagram
    autonumber
    actor C as Client
    participant E as EventLoop (reactor)
    participant B as Broker
    participant L as TopicLog

    C->>E: connect()
    E->>E: accept4 → new id, epoll add
    loop every request
        C->>E: bytes (split or coalesced by TCP)
        E->>E: recv → FrameDecoder → decode_request
        E->>B: dispatch_request(broker, req)
        B-->>E: encoded response
        E->>E: queue in out_, enable EPOLLOUT
        E-->>C: send() on EPOLLOUT
        Note over B,L: for PRODUCE the broker worker appends later
    end
    C->>E: close() → recv() == 0
    E->>E: flush pending output, epoll del, close
```

</details>

### 🚰 Backpressure

<img src="docs/assets/backpressure.svg" alt="Reading from a connection stops while 1 MiB or more of output is pending. Frames left in the decoder resume below 256 KiB. 4 MiB is a hard cap." width="100%">

A client that sends requests but does not read replies stops being read once **1 MiB** of output is pending, and is read again as soon as it drops below that. Frames already sitting in the decoder are resumed by `flush()` once output falls below **256 KiB**. A connection that passes **4 MiB** is marked for close.

<img src="docs/assets/divider.svg" alt="" width="100%">

## 📬 Delivery semantics

<img src="docs/assets/offsets.svg" alt="A topic log with two consumer groups. FETCH does not move a group's cursor, so a retry after a dropped connection re-reads the same messages. COMMIT moves the group's cursor forward. Another group keeps its own cursor." width="100%">

| Rule | Behaviour |
|:--|:--|
| **ACK** | `kOk` on `PRODUCE` means *accepted into broker memory*, not stored. The message becomes visible to `FETCH` a moment later, so consumers poll. |
| **Overload** | A full ingest queue answers `kBusy`. Memory does not grow. |
| **FETCH** | Reads from the group's committed offset and **does not move it**. Retrying after a failure re-reads the same messages: **at-least-once**. |
| **COMMIT(k)** | The group's next `FETCH` starts at `k`. Offsets only move forward and never past `next_offset`. |
| **Groups** | Every `(topic, group)` has its own offset. A new group starts at the beginning of the log. |
| **Topics** | Only `PRODUCE` creates a topic. `FETCH` on an unknown topic returns empty; `COMMIT` on one returns `kBadRequest`. |

<img src="docs/assets/divider.svg" alt="" width="100%">

## 📡 Wire protocol

<img src="docs/assets/framing.svg" alt="A PRODUCE frame laid out byte by byte: four-byte big-endian length, command, topic length, topic and body. A header claiming more than 1 MiB is rejected before anything is allocated." width="100%">

TCP is a byte stream with no message boundaries, so every message is one **frame**:

| Field | Size | Encoding | Notes |
|:--|:--:|:--|:--|
| **`Length`** | 4 B | `uint32_t`, **big-endian** (`htonl` / `ntohl`) | Counts the payload only; must be ≤ 1 MiB (1,048,576) |
| **`Payload`** | `Length` B | raw bytes | Structured per protocol v1 |

**Protocol v1 (inside `Payload`)**: request `Command(1) | TopicLength(2 BE) | Topic | Body`, response `Status(1) | Body`.

| Command | Code | Purpose |
|:--|:--:|:--|
| `PRODUCE` | 1 | Append a message to a topic |
| `FETCH` | 2 | Read messages for a `(topic, group)` |
| `COMMIT` | 3 | Move the group's offset forward |
| `PING` | 4 | Liveness check |

Status codes: `kOk = 0`, `kBusy = 1` (ingest queue full), `kBadRequest = 2`. Topic and group names match `[A-Za-z0-9._-]{1,64}`.

<img src="docs/assets/guards.svg" alt="An oversized length header is rejected before any allocation" width="100%">

**Hostile-input guards**

- The decoder checks `Length` against `kMaxFrameSize` as soon as the 4-byte header is complete. An oversized header sets an error flag and the server **closes the connection**.
- `decode_request` never throws: malformed v1 returns `std::nullopt` and the session replies `kBadRequest`, keeping the connection open.
- Client and server share the same constants (`kMaxFrameSize`, `kMaxMessageSize`, `kMaxTopics`, `kMaxGroups`), so they cannot disagree.

Worked hex examples and the full rule list: [`docs/PROTOCOL.md`](docs/PROTOCOL.md).

<img src="docs/assets/divider.svg" alt="" width="100%">

## 🚀 Quick start

<img src="docs/assets/terminal.svg" alt="Terminal demo: start the server, ping it, produce two messages, fetch them as group billing, commit, fetch again and get nothing, then fetch as group audit and get both." width="100%">

**Requirements:** Linux (Ubuntu / WSL2), `cmake` ≥ 3.16, a C++20 compiler (`g++`; CI uses Ubuntu 24.04) and `netcat` (for the e2e script).

```bash
git clone https://github.com/krss-sys/aether-stream-layer.git
cd aether-stream-layer

cmake -B build
cmake --build build -j
```

> [!NOTE]
> The first configure downloads GoogleTest v1.14.0 through CMake `FetchContent`, so it needs network access even if you only want the server.

**Run it**

```bash
# terminal 1: server on port 8080
./build/aether_server 8080

# terminal 2: broker demo
./build/aether_cli ping                          # → OK
./build/aether_cli produce orders "order-1"      # → OK (accepted into memory)
./build/aether_cli fetch orders billing 10       # → order-1
./build/aether_cli commit orders billing 1       # → OK
./build/aether_cli fetch orders billing 10       # → (empty: already committed)
./build/aether_cli fetch orders audit 10         # → order-1 (another group, own offset)
```

> [!TIP]
> Because the ACK comes before the message is visible in the log, a `fetch` fired in the same instant as a `produce` can come back empty. Just run it again; scripts should poll with a bounded retry (that is what the e2e script does).

The same flow runs end to end in CI through [`tests/e2e/quickstart.sh`](tests/e2e/quickstart.sh):

```bash
./tests/e2e/quickstart.sh build
# → E2E OK
```

**What gets built** (all in `build/`)

| Binary | Purpose |
|:--|:--|
| `aether_server` | The broker server (optional port as `argv[1]`) |
| `aether_cli` | `[--host H] [--port P] <command>`: `ping`, `produce <topic> <msg>`, `fetch <topic> <group> [max]` (default 10), `commit <topic> <group> <offset>` |
| `aether_frame_torture` | Network torture test, 6 scenarios |
| `aether_conn_stress` | `<host> <port> <N> <hold_sec>`: opens N connections, holds them, sends `PING` every 20 s |
| `aether_tests` | GoogleTest unit tests |

**Configuration** lives in [`include/config.hpp`](include/config.hpp). There are no server CLI flags yet (Phase 7).

| Constant | Value | Meaning |
|:--|:--:|:--|
| `kDefaultPort` | `8080` | Default listening port |
| `kRecvBufferSize` | `4096` | Per-read buffer in `Connection::on_readable` |
| `kReadBudget` | `64 KiB` | Read budget per readable event, so one client cannot hog the loop |
| `kOutHighWater` | `1 MiB` | Stop reading a connection at this much pending output |
| `kOutLowWater` | `256 KiB` | `flush()` resumes buffered frames below this |
| `kOutHardCap` | `4 MiB` | Close a connection whose pending output exceeds this |
| `kMaxFrameSize` | `1 MiB` | Frame length cap |
| `kMaxMessageSize` | `kMaxFrameSize - 128` | Max message (leaves room for protocol headers) |
| `kMaxTopics` | `64` | Hard topic cap, enforced at `PRODUCE` |
| `kMaxGroups` | `1024` | Max `(topic, group)` entries in `OffsetTracker` |
| `kMaxFetchMessages` | `1000` | Max messages in one `FETCH` reply |
| `kIngestCapacity` | `65536` | Bounded ingest queue capacity |

Runtime settings are the `ServerOptions` struct:

| Field | Default | Meaning |
|:--|:--:|:--|
| `port` | `8080` | Listening port |
| `max_connections` | `10000` | Extra connections are closed immediately |
| `idle_timeout_ms` | `60000` | Close a connection with no traffic for this long (swept once per second) |

> [!TIP]
> To hold 10,000 connections, raise the descriptor limit first: `ulimit -n 20000`.

<img src="docs/assets/divider.svg" alt="" width="100%">

## 🧪 Testing & quality

### ✅ Unit tests (GoogleTest)

```bash
./build/aether_tests
ctest --test-dir build --output-on-failure
./build/aether_tests --gtest_filter='Broker.*'
```

<img src="docs/assets/tests.svg" alt="Unit tests by area, 69 in total" width="100%">

69 tests in 12 files:

| Area | Tests | Covers |
|:--|:-:|:--|
| Protocol codec | 13 | Round-trip, truncation, fuzz-lite |
| Broker | 10 | Produce / fetch / commit, `kBusy`, `FETCH` zero / clamp checks, stop drains accepted messages |
| Offset tracker | 9 | Forward-only, per `(topic, group)`, `kMaxGroups` |
| Connection | 8 | Partial and coalesced reads, oversized header, partial flush, backpressure, half-close, slow reader |
| Queue | 7 | Plain and bounded MPMC `ThreadSafeQueue`, `try_push` |
| Framing | 6 | `encode_frame`, `FrameDecoder` |
| Topic log | 5 | Offset continuity, `max_bytes`, concurrent append/read |
| Epoll | 4 | Timeout, `EPOLLIN`, `del`, peer close |
| Event loop | 3 | Idle timeout, active connection kept, connection limit |
| Other | 4 | `FileDescriptor` (2), `net_io` (1), `AetherClient` reconnect (1) |

### 🌪️ Network torture test

With the server running on the default port:

```bash
./build/aether_frame_torture
```

It runs six scenarios against the live server. Success ends with `[ALL PASS]`.

| # | Scenario | Expected |
|:-:|:--|:--|
| 1 | Three `PING` frames coalesced in one `send` | Three replies |
| 2 | One frame sent a byte at a time | One reply |
| 3 | Hostile `FF FF FF FF` length header | Server closes the connection |
| 4 | Client resets with RST (`SO_LINGER` 0) | Server still answers new clients |
| 5 | Half-close right after a request | Reply still arrives |
| 6 | 1,000 `PING`s, never read | Server still answers new clients |

### 📈 Connection stress

<img src="docs/assets/scale.svg" alt="At 10,000 connections the thread count fell from 10 to 2 while resident memory stayed about the same; both builds held the connections open." width="100%">

```bash
ulimit -n 20000
./build/aether_server &
./build/aether_conn_stress 127.0.0.1 8080 10000 50
```

The tool verifies that connections open and stay open, not that each `PING` is answered. That is why the old 8-worker build also passes it, although it could only serve 8 of those clients at a time. Method and numbers: [`docs/phase-5.md`](docs/phase-5.md), Day 18.

### 🔁 End-to-end

```bash
./tests/e2e/quickstart.sh build
```

Starts the server on a random port, waits with `nc -z`, then runs `produce → fetch → commit → fetch`. Since ACK precedes log visibility, it polls with a bounded `fetch_until` instead of a fixed sleep.

### 🧼 Sanitizers

Use one sanitizer per build directory (`AETHER_SANITIZE`):

| Sanitizer | `AETHER_SANITIZE` | Catches |
|:--|:--:|:--|
| AddressSanitizer | `address` | Out-of-bounds, use-after-free, leaks |
| ThreadSanitizer | `thread` | Data races |
| UndefinedBehaviorSanitizer | `undefined` | Overflow, bad shifts, misaligned access |

```bash
cmake -B build-asan  -DAETHER_SANITIZE=address   && cmake --build build-asan  -j && ctest --test-dir build-asan  --output-on-failure
cmake -B build-tsan  -DAETHER_SANITIZE=thread    && cmake --build build-tsan  -j && ctest --test-dir build-tsan  --output-on-failure
cmake -B build-ubsan -DAETHER_SANITIZE=undefined && cmake --build build-ubsan -j && ctest --test-dir build-ubsan --output-on-failure
```

### 🤖 Continuous integration

<img src="docs/assets/ci.svg" alt="On push or pull request to main, a matrix of Release, ASan, TSan and UBSan builds runs ctest with a 120 second timeout; the Release job also runs the docs drift check and the end-to-end quickstart. A separate workflow runs cppcheck and clang-tidy." width="100%">

| Workflow | What runs |
|:--|:--|
| [**Build and Test**](.github/workflows/build.yml) | Matrix of **Release · ASan · TSan · UBSan** on Ubuntu 24.04; `ctest` with a 120 s timeout; on Release also `tools/check_docs.sh` and the e2e quickstart. |
| [**Static Analysis**](.github/workflows/lint.yml) | `cppcheck` (warning, performance, portability) and `clang-tidy` (`bugprone-*`, `concurrency-*`, `performance-*`, `modernize-*`). |

Builds use `-Wall -Wextra -Wpedantic`. Style is pinned by [`.clang-format`](.clang-format). `tools/check_docs.sh` is a doc-drift gate: it fails CI if a doc mentions a file that does not exist, links to a missing target, or a `tests/test_*.cpp` is not registered in `CMakeLists.txt`.

<img src="docs/assets/divider.svg" alt="" width="100%">

## 🧠 Design notes

<details open>
<summary><b>Resource safety</b></summary>

- **Every socket has an owner.** `FileDescriptor` is a move-only RAII wrapper. Each `Connection` owns its socket, and `Epoll` owns its descriptor. `AetherClient` owns its socket the same way.
- **Memory is bounded by a validated value.** Nothing is sized from a peer-supplied length before it is checked against `kMaxFrameSize`. The ingest queue is bounded by `kIngestCapacity`.
- **Events are matched by id, not fd.** A stale event cannot reach a new connection that reused the same fd number (D31).
- **`Epoll` calls report failure with `bool`.** A failed `add` drops that one connection instead of the server (D24).

</details>

<details open>
<summary><b>AP trade-offs (in-memory broker)</b></summary>

- **`kOk` on `PRODUCE` = accepted into broker memory.** The worker appends asynchronously and the ACK is returned first. Consumers poll, and tests use bounded waits.
- **No persistence.** A restart loses topics, logs and committed offsets (D11). A crash can lose acknowledged-but-unlogged messages. That is the trade-off, not a bug.
- **Bounded where it counts.** `kMaxTopics`, `kMaxGroups`, `kIngestCapacity` and `kMaxFetchMessages` (a `FETCH` reply is also kept under the 1 MiB frame cap) are enforced. When the ingest queue is full, `PRODUCE` returns `kBusy` instead of growing memory.
- **Single node.** "AP-oriented" describes the priorities (fast ACK, shed load, accept loss), not a replicated system.

</details>

<details>
<summary><b>Shutdown and resilience</b></summary>

<img src="docs/assets/shutdown.svg" alt="Shutdown sequence: signal, flag, loop exit, queue drain, worker join" width="100%">

- **Signal handlers do one thing:** set `std::atomic<bool> g_stop`. The loop checks it after every `epoll_wait` (100 ms timeout); then the broker drains its ingest queue and joins the worker.
- **`EMFILE` does not freeze the loop.** A reserve descriptor is released to accept and drop one pending connection, then reopened (D25).
- **Short reads and writes are handled.** Partial frames wait in `FrameDecoder`, partial writes resume on `EPOLLOUT`, `EINTR` is retried and `send` uses `MSG_NOSIGNAL`.

</details>

<img src="docs/assets/divider.svg" alt="" width="100%">

## 🚧 Known limitations

Phase 5 is a working core, not a finished product. Things to know before you rely on it:

- **No retention yet.** `TopicLog` only grows; eviction is planned for Phase 6.
- **One reactor thread.** Request handling does not scale across cores.
- **No per-connection exception isolation.** The event loop catches nothing, so an exception such as `std::bad_alloc` stops the server.
- **Pending replies are not drained on shutdown** (graceful drain is Phase 7).
- **No authentication or TLS.** The server listens on all interfaces.
- **Everything is in memory.** Restart = empty broker.

<img src="docs/assets/divider.svg" alt="" width="100%">

## 📁 Project structure

<img src="docs/assets/codemap.svg" alt="Source modules grouped by layer: entry points, reactor, protocol, broker and shared." width="100%">

<details open>
<summary><b>Show the tree</b> (tracked files)</summary>

```text
aether-stream-layer/
├── .github/workflows/
│   ├── build.yml                   # Release / ASan / TSan / UBSan matrix + docs gate + e2e
│   └── lint.yml                    # cppcheck + clang-tidy
├── include/
│   ├── broker.hpp                  # Broker: produce / fetch / commit + async worker
│   ├── client.hpp                  # AetherClient: connect / send_frame / recv_frame / call
│   ├── config.hpp                  # Tunables and protocol limits
│   ├── connection.hpp              # Per-connection state, read / write path, backpressure
│   ├── connection_guard.hpp        # RAII connect / disconnect log (currently unused)
│   ├── epoll.hpp                   # RAII wrapper over epoll
│   ├── event_loop.hpp              # Reactor: accept, dispatch, idle sweep
│   ├── file_descriptor.hpp         # Move-only RAII wrapper for POSIX fds
│   ├── frame.hpp                   # Frame encode / FrameDecoder
│   ├── logger.hpp                  # Thread-safe logger (stderr)
│   ├── message.hpp                 # Protocol v1 codec: Request / Response / BodyReader
│   ├── net_io.hpp                  # send_all / recv_some / recv_exact
│   ├── offset_tracker.hpp          # Per (topic, group) committed offset
│   ├── session.hpp                 # dispatch_request
│   ├── stop_flag.hpp               # Global atomic shutdown flag
│   ├── tcp_server.hpp              # Listen socket, signals, Broker ownership
│   ├── thread_safe_queue.hpp       # Mutex + condvar queue (bounded, try_push)
│   └── topic_log.hpp               # Append-only log with offsets
├── src/
│   ├── broker.cpp
│   ├── client.cpp
│   ├── connection.cpp
│   ├── epoll.cpp
│   ├── event_loop.cpp
│   ├── frame.cpp
│   ├── logger.cpp
│   ├── main.cpp
│   ├── message.cpp
│   ├── net_io.cpp
│   ├── session.cpp
│   ├── tcp_server.cpp
│   └── topic_log.cpp
├── tests/
│   ├── e2e/
│   │   └── quickstart.sh
│   ├── test_broker.cpp
│   ├── test_client_reconnect.cpp
│   ├── test_connection.cpp
│   ├── test_epoll.cpp
│   ├── test_event_loop.cpp
│   ├── test_fd.cpp
│   ├── test_frame.cpp
│   ├── test_message.cpp
│   ├── test_net_io.cpp
│   ├── test_offset_tracker.cpp
│   ├── test_queue.cpp
│   └── test_topic_log.cpp
├── tools/
│   ├── aether_cli.cpp
│   ├── aether_conn_stress.cpp
│   ├── aether_frame_torture.cpp
│   └── check_docs.sh
├── docs/
│   ├── PROTOCOL.md
│   ├── phase-1.md                  # historical
│   ├── phase-2.md                  # historical
│   ├── phase-3.md                  # historical
│   ├── phase-4.md
│   ├── phase-5.md
│   └── assets/                     # the animated SVGs used by this README
├── plan/ROADMAP.vi.md
├── .clang-format
├── .clang-tidy
├── .gitignore
├── CMakeLists.txt
├── Doxyfile
├── LICENSE
└── README.md
```

</details>

<img src="docs/assets/divider.svg" alt="" width="100%">

## 🎯 Roadmap

<img src="docs/assets/roadmap.svg" alt="Phases 1 to 5 are done (echo server, framing, thread pool, broker, epoll). Phases 6 and 7 are planned: retention, then server flags with packaging." width="100%">

| | Phase | Delivered / planned | Notes |
|:-:|:--|:--|:--|
| ✅ | **1 · Echo server** | TCP echo, thread-per-connection, `strace`-verified syscalls | [notes](docs/phase-1.md) |
| ✅ | **2 · Protocol & framing** | Big-endian length prefix, 1 MiB cap, `FrameDecoder` | [notes](docs/phase-2.md) |
| ✅ | **3 · Concurrency** | Blocking ThreadPool, `ThreadSafeQueue`, ASan / TSan | [notes](docs/phase-3.md) |
| ✅ | **4 · Broker core + protocol v1** | `PRODUCE` / `FETCH` / `COMMIT`, `TopicLog`, `OffsetTracker`, bounded ingest, CLI, e2e | [notes](docs/phase-4.md) |
| ✅ | **5 · Event-driven I/O** | `epoll` reactor, backpressure, half-close, idle timeout, connection limit, `ServerOptions`, stress tool | [notes](docs/phase-5.md) |
| ⬜ | **6 · AP behaviour measured** | Retention, overload policy, benchmarks, crash loss window | planned |
| ⬜ | **7 · Packaging & release** | CLI flags, graceful drain, `v1.0.0` | planned |

<img src="docs/assets/divider.svg" alt="" width="100%">

## 📚 Documentation

| Document | What's inside |
|:--|:--|
| [`PROTOCOL.md`](docs/PROTOCOL.md) | Frame layout, protocol v1 commands, semantics, size limits, hex examples |
| [`phase-1.md`](docs/phase-1.md) | `recv()` semantics, thread-per-connection, syscall tracing *(historical)* |
| [`phase-2.md`](docs/phase-2.md) | Why big-endian, why 1 MiB, framing *(historical)* |
| [`phase-3.md`](docs/phase-3.md) | ThreadPool design, shutdown internals *(historical)* |
| [`phase-4.md`](docs/phase-4.md) | Broker, TopicLog, OffsetTracker, protocol v1, decision log D1–D19 |
| [`phase-5.md`](docs/phase-5.md) | `epoll` reactor, `Connection`, `EventLoop`, idle timeout, stress measurement, D20–D39 |

<br>

<div align="center">

<img src="docs/assets/divider.svg" alt="" width="60%">

Released under the [MIT License](LICENSE) · © 2026 Kross

</div>
