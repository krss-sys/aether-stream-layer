<div align="center">

<img src="docs/assets/hero.svg" alt="AETHER STREAM LAYER — length-prefixed frames streaming between a client and a server" width="100%">

<br>

[![Build and Test](https://github.com/krss-sys/aether-stream-layer/actions/workflows/build.yml/badge.svg)](https://github.com/krss-sys/aether-stream-layer/actions/workflows/build.yml)
[![Static Analysis](https://github.com/krss-sys/aether-stream-layer/actions/workflows/lint.yml/badge.svg)](https://github.com/krss-sys/aether-stream-layer/actions/workflows/lint.yml)

<img src="docs/assets/chips.svg" alt="C++20 · Linux/POSIX · CMake ≥ 3.16 · unit tests + torture + e2e · ASan/TSan/UBSan · MIT" height="26">

<br><br>

**A from-scratch C++20 TCP broker: length-prefixed framing, an in-memory topic log, consumer-group offsets, and a bounded ingest queue — built on raw POSIX sockets, with zero runtime dependencies.**<br>
The foundation of an AP-oriented message streaming layer for the **Aether Platform**.

[Overview](#-overview) · [Architecture](#-architecture) · [Wire protocol](#-wire-protocol) · [Quick start](#-quick-start) · [Testing & quality](#-testing--quality) · [Design notes](#-design-notes) · [Roadmap](#-roadmap)

</div>

<br>

<img src="docs/assets/divider.svg" alt="" width="100%">

## 🧭 Overview

Aether Stream Layer is the networking core that a streaming/broker layer will sit on. It answers the unglamorous questions first: *how do you get whole messages out of a TCP byte stream, survive hostile input, serve many clients with bounded resources, and shut down cleanly?*

| **8** | **1 MiB** | **4 B** | **65,536** | **4** | **2** |
|:-----:|:---------:|:-------:|:----------:|:-----:|:-----:|
| pool workers | max frame payload | big-endian length header | ingest queue capacity | CI configs: Release · ASan · TSan · UBSan | static analyzers: cppcheck · clang-tidy |

> [!IMPORTANT]
> **Where the project stands.** Phases 1–3 built the transport foundation (framing, thread pool, graceful shutdown). **Phase 4 turned the echo server into an in-memory broker**: `PRODUCE` is acknowledged immediately into a bounded ingest queue, a worker appends to a per-topic log, `FETCH` reads by offset for a consumer group, and `COMMIT` records progress. The full protocol is in [`docs/PROTOCOL.md`](docs/PROTOCOL.md).
> **Not built yet:** `epoll` event loop (Phase 5), bounded log retention / eviction (Phase 6), CLI flags, graceful drain, packaging (Phase 7), and any on-disk persistence (deliberately — this is an AP in-memory design).

### What's in the box

- 🧱 **Framing** — `Length (4 B, big-endian) | Payload`, with a hard 1 MiB cap enforced *before* any allocation.
- 📜 **Protocol v1** — `Command(1) | TopicLength(2 BE) | Topic | Body`; commands `PING`, `PRODUCE`, `FETCH`, `COMMIT`; status `kOk` / `kBusy` / `kBadRequest`.
- 🧠 **In-memory broker** — `TopicLog` (append-only `deque` with offsets), `OffsetTracker` (per `(topic, group)`), bounded `ThreadSafeQueue` ingest, async `jthread` worker.
- 🛡️ **ACK = accepted, not stored** — `kOk` means "in broker memory"; on crash, acknowledged-but-unlogged messages are lost (documented).
- 🧯 **Graceful shutdown** — `SIGINT` / `SIGTERM` flip an atomic flag; `Broker::stop()` drains the ingest queue before joining the worker.
- 🧪 **Test & diagnostics kit** — GoogleTest suite, network torture tool, an e2e quickstart script, CLI client, sanitizer builds.

<img src="docs/assets/divider.svg" alt="" width="100%">

## 🔌 Architecture

<img src="docs/assets/architecture.svg" alt="Clients connect to the accept loop, which submits handle_session tasks to a ThreadPool; each session decodes protocol v1 requests and dispatches them to the Broker, which owns the ingest queue, topic logs, and offset tracker." width="100%">

**How one message is served**

1. **Accept.** `TcpServer::run()` polls the listening socket. On `POLLIN`, `accept_one()` wraps the new socket in a `FileDescriptor`, sets `SO_RCVTIMEO`, and extracts the peer `ip:port`.
2. **Dispatch.** The accept loop submits `handle_session(conn, broker_)` to the `ThreadPool` and goes back to `poll()`. It never blocks on a client.
3. **Decode.** A worker runs `recv_some` → `FrameDecoder` → `decode_request`. Malformed v1 payloads return `kBadRequest` **without closing** the connection; an oversized frame (header > 1 MiB) closes it.
4. **Dispatch pure.** `dispatch_request(Broker&, const Request&)` is a pure function — no socket, no I/O — so Phase 5 reuses it and tests call it directly.
5. **Broker.** `PRODUCE` checks the topic name and size, creates the topic if needed (bounded by `kMaxTopics`), and `try_push`es into the ingest queue: `kOk` or `kBusy`. A worker drains the queue into the topic's `TopicLog`. `FETCH` reads from the committed offset of `(topic, group)`; `COMMIT` records progress (never backward, never past `next_offset`).
6. **Stop.** On `SIGINT` / `SIGTERM` the accept loop exits, `Broker::stop()` closes the ingest queue (the worker drains it), and `ThreadPool` joins every worker.

> [!NOTE]
> **Still blocking by design.** One connection pins one worker, so at most 8 clients are served at once; a 9th waits in the queue. `epoll` arrives in Phase 5. See [`docs/phase-4.md`](docs/phase-4.md) for the full decision log (D1–D19).

<details>
<summary><b>Show the connection lifecycle as a sequence diagram</b></summary>

```mermaid
sequenceDiagram
    autonumber
    actor C as Client
    participant M as Main thread<br/>TcpServer::run
    participant Q as ThreadSafeQueue
    participant W as Worker<br/>handle_session
    participant B as Broker
    participant L as TopicLog

    C->>M: connect()
    M->>M: accept_one() → FileDescriptor
    M->>Q: submit(handle_session)
    Note over M: back to poll() immediately
    Q->>W: pop()
    loop every frame
        C->>W: bytes (split or coalesced by TCP)
        W->>W: recv_some → FrameDecoder → decode_request
        W->>B: dispatch_request(broker, req)
        B->>Q: try_push (PRODUCE) or read/commit
        Q->>L: worker appends
        B-->>W: response bytes
        W-->>C: send_all(encode_frame(response))
    end
    C->>W: close() → recv() == 0
    W->>W: ~FileDescriptor closes the socket
```

</details>

<img src="docs/assets/divider.svg" alt="" width="100%">

## 📡 Wire protocol

<img src="docs/assets/framing.svg" alt="Three frames arrive coalesced in one TCP byte stream; FrameDecoder splits them back into whole frames. A header claiming 4,294,967,295 bytes is rejected as larger than 1 MiB." width="100%">

TCP is a byte stream with no message boundaries, so every message is one **frame**:

| Field | Size | Encoding | Notes |
|:--|:--:|:--|:--|
| **`Length`** | 4 B | `uint32_t`, **big-endian** (`htonl` / `ntohl`) | Counts the payload only; must be ≤ 1 MiB (1,048,576) |
| **`Payload`** | `Length` B | raw bytes | Structured per protocol v1 |

`"hello"` under v0 framing: `00 00 00 05 68 65 6c 6c 6f`. Under v1, `Payload` is a structured request/response — see [`docs/PROTOCOL.md`](docs/PROTOCOL.md).

**Protocol v1 (inside `Payload`)** — request `Command(1) | TopicLength(2 BE) | Topic | Body`, response `Status(1) | Body`. Commands: `PING`, `PRODUCE`, `FETCH`, `COMMIT`. Status: `kOk=0`, `kBusy=1` (ingest queue full), `kBadRequest=2`.

**Hostile-input guards**

- The decoder checks `Length` against `kMaxFrameSize` as soon as the 4-byte header is complete. A frame over 1 MiB sets an error flag and the server **closes the connection**.
- `decode_request` never throws: malformed v1 returns `std::nullopt`, and the session replies `kBadRequest` while keeping the connection open.
- Both sides use the same constants (`kMaxFrameSize`, `kMaxMessageSize`, `kMaxTopics`, `kMaxGroups`), so client and server can't disagree.

Full spec: [`docs/PROTOCOL.md`](docs/PROTOCOL.md).

<img src="docs/assets/divider.svg" alt="" width="100%">

## 🚀 Quick start

**Requirements:** Linux (Ubuntu / WSL2), `cmake` ≥ 3.16, a C++20 compiler (`g++`; CI uses Ubuntu 24.04), and `netcat` (for the e2e script).

```bash
git clone https://github.com/krss-sys/aether-stream-layer.git
cd aether-stream-layer

cmake -B build
cmake --build build -j
```

> [!NOTE]
> The first configure downloads GoogleTest v1.14.0 through CMake `FetchContent`, so it needs network access, even if you only want the server.

**Run it**

```bash
# terminal 1 — server on port 8080
./build/aether_server 8080

# terminal 2 — broker demo
./build/aether_cli ping                         # → OK
./build/aether_cli produce demo hello           # → OK (ACK into memory)
./build/aether_cli fetch demo g1 10             # → hello
./build/aether_cli commit demo g1 1             # → OK (processed offset 0)
./build/aether_cli fetch demo g1 10             # → (empty — already committed)
```

The same flow runs end-to-end in CI via [`tests/e2e/quickstart.sh`](tests/e2e/quickstart.sh):

```bash
./tests/e2e/quickstart.sh build
# → E2E OK
```

**What gets built** (all in `build/`)

| Binary | Purpose |
|:--|:--|
| `aether_server` | The broker server (accepts an optional port argument) |
| `aether_cli` | Broker CLI: `ping`, `produce <topic> <msg>`, `fetch <topic> <group> [max]`, `commit <topic> <group> <offset>`, with `--host` / `--port` |
| `aether_frame_torture` | Network torture test: coalescing, fragmentation, hostile length |
| `aether_tests` | GoogleTest unit tests |

**Configuration** lives in [`include/config.hpp`](include/config.hpp). There are no server CLI flags yet (Phase 7); the port can be passed as `argv[1]`.

| Constant | Value | Meaning |
|:--|:--:|:--|
| `kDefaultPort` | `8080` | Default listening port |
| `kWorkerCount` | `8` | ThreadPool size = max concurrently served clients |
| `kRecvBufferSize` | `4096` | Per-read buffer in `handle_session` |
| `kRecvTimeoutSec` | `1` | `SO_RCVTIMEO`; each expiry re-checks the stop flag |
| `kPollTimeoutMs` | `500` | Accept-loop `poll()` timeout |
| `kMaxFrameSize` | `1 MiB` | Frame length cap |
| `kMaxMessageSize` | `kMaxFrameSize - 128` | Max message (leaves room for protocol headers) |
| `kMaxTopics` | `64` | Hard topic cap, enforced at `PRODUCE` |
| `kMaxGroups` | `1024` | Max `(topic, group)` entries in `OffsetTracker` |
| `kMaxFetchMessages` | `1000` | Clamp for `FETCH` `MaxMessages` |
| `kIngestCapacity` | `65536` | Bounded ingest queue capacity |

<img src="docs/assets/divider.svg" alt="" width="100%">

## 🧪 Testing & quality

### ✅ Unit tests (GoogleTest)

```bash
./build/aether_tests
ctest --test-dir build --output-on-failure
./build/aether_tests --gtest_filter='Broker.*'
```

The suite covers framing, protocol codec (round-trip, truncation, fuzz-lite), `TopicLog` (offset continuity, `max_bytes`, concurrent append/read), `OffsetTracker` (forward-only, per `(topic, group)`, `kMaxGroups`), bounded `ThreadSafeQueue` (MPMC), `Broker` (produce/fetch/commit, overload `kBusy`, stop drains accepted messages), `FileDescriptor`, and `AetherClient` reconnect.

### 🌪️ Network torture test

With the server running:

```bash
./build/aether_frame_torture
```

Coalescing and fragmentation now send **PING** frames and check `kOk` responses; the malicious-header scenario still verifies that the server closes the connection.

### 🔁 End-to-end

```bash
./tests/e2e/quickstart.sh build
```

Starts the server on a random port, waits with `nc -z`, then runs `produce → fetch → commit → fetch`. Because `ACK` precedes log visibility, the script uses a bounded `fetch_until` poll (rule (h) in `PROTOCOL.md`) instead of a fixed sleep.

### 🧼 Sanitizers

Pick one sanitizer per build directory (`AETHER_SANITIZE`):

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

| Workflow | What runs |
|:--|:--|
| [**Build and Test**](.github/workflows/build.yml) | Matrix of **Release · ASan · TSan · UBSan** on Ubuntu 24.04; `ctest` with a 120 s timeout; `check_docs.sh`; the e2e quickstart on Release. |
| [**Static Analysis**](.github/workflows/lint.yml) | `cppcheck` and `clang-tidy` over `src/` and `tools/`. |

The build uses `-Wall -Wextra -Wpedantic`. Code style is pinned by [`.clang-format`](.clang-format).

<img src="docs/assets/divider.svg" alt="" width="100%">

## 🧠 Design notes

<details open>
<summary><b>Resource safety</b></summary>

- **Every socket has an owner.** `FileDescriptor` is a move-only RAII wrapper. `accept_one()` wraps the fd *before* calling `setsockopt`, so a throw can't leak it. `AetherClient` owns its socket the same way.
- **Memory is bounded by a validated value.** Nothing is sized from a peer-supplied length until it has been checked against `kMaxFrameSize`. The ingest queue is bounded by `kIngestCapacity`.
- **Workers survive bad tasks.** The worker loop catches exceptions per task and logs them.

</details>

<details open>
<summary><b>AP trade-offs (in-memory broker)</b></summary>

- **`kOk` on `PRODUCE` = accepted into broker memory.** The worker appends asynchronously; the ACK is returned first. Consumers must poll, and tests use bounded waits (rule (h)).
- **No persistence.** Restart loses topics, logs, and committed offsets (D11). A crash can lose acknowledged-but-unlogged messages — this is the AP trade-off, not a bug.
- **Bounded everything.** `kMaxTopics`, `kMaxGroups`, `kMaxFetchMessages`, `kIngestCapacity`. When the ingest queue is full, `PRODUCE` returns `kBusy` instead of growing memory.
- **Only `PRODUCE` creates topics.** `FETCH` / `COMMIT` on an unknown topic return empty / bad request — never create (rule (i)).

</details>

<details>
<summary><b>Shutdown and resilience</b></summary>

- **Signal handlers do one thing:** set `std::atomic<bool> g_stop`. Blocking reads use a 1 s `SO_RCVTIMEO` and re-check the flag on every expiry.
- **The accept loop doesn't die on transient errors.** Failed `accept()`s are logged, with a 100 ms back-off on `EMFILE`.
- **Short reads and writes are handled.** `recv_exact` and `send_all` loop over partial transfers and retry on `EINTR`; `send_all` uses `MSG_NOSIGNAL`.

</details>

<img src="docs/assets/divider.svg" alt="" width="100%">

## 📁 Project structure

<details open>
<summary><b>Show the tree</b></summary>

```text
aether-stream-layer/
├── include/
│   ├── broker.hpp                  # Broker: produce/fetch/commit + async worker
│   ├── client.hpp                  # AetherClient: connect / send_frame / recv_frame / call
│   ├── config.hpp                  # Tunables and protocol limits
│   ├── connection_guard.hpp        # RAII log of client connect / disconnect
│   ├── file_descriptor.hpp         # Move-only RAII wrapper for POSIX fds
│   ├── frame.hpp                   # Frame encode/decode, kMaxFrameSize
│   ├── logger.hpp                  # Thread-safe logger (stderr)
│   ├── message.hpp                 # Protocol v1 codec: Command, StatusCode, Request/Response, BodyReader
│   ├── net_io.hpp                  # send_all / recv_some / recv_exact
│   ├── offset_tracker.hpp          # Per (topic, group) committed offset
│   ├── session.hpp                 # handle_session + dispatch_request
│   ├── stop_flag.hpp               # Global atomic shutdown flag
│   ├── tcp_server.hpp              # Accept loop + Broker ownership
│   ├── thread_pool.hpp             # Fixed-size pool of std::jthread workers
│   ├── thread_safe_queue.hpp       # Mutex + condition_variable queue (bounded, try_push)
│   └── topic_log.hpp               # Append-only log with offsets
├── src/
│   ├── broker.cpp
│   ├── client.cpp
│   ├── frame.cpp
│   ├── logger.cpp
│   ├── main.cpp
│   ├── message.cpp
│   ├── net_io.cpp
│   ├── session.cpp
│   ├── tcp_server.cpp
│   └── topic_log.cpp
├── tests/
│   ├── test_broker.cpp
│   ├── test_client_reconnect.cpp
│   ├── test_fd.cpp
│   ├── test_frame.cpp
│   ├── test_message.cpp
│   ├── test_net_io.cpp
│   ├── test_offset_tracker.cpp
│   ├── test_pool.cpp
│   ├── test_queue.cpp
│   ├── test_topic_log.cpp
│   └── e2e/quickstart.sh
├── tools/
│   ├── aether_cli.cpp
│   └── aether_frame_torture.cpp
├── docs/
│   ├── PROTOCOL.md
│   ├── phase-1.md · phase-2.md · phase-3.md   (historical)
│   ├── phase-4.md
│   └── assets/
├── plan/ROADMAP.vi.md
├── CMakeLists.txt
├── LICENSE
└── README.md
```

</details>

<img src="docs/assets/divider.svg" alt="" width="100%">

## 🎯 Roadmap

| | Phase | Delivered / planned | Notes |
|:-:|:--|:--|:--|
| ✅ | **1 · Echo server** | TCP echo, thread-per-connection, `strace`-verified syscalls | [notes](docs/phase-1.md) |
| ✅ | **2 · Protocol & framing** | Big-endian length prefix, 1 MiB cap, `FrameDecoder` | [notes](docs/phase-2.md) |
| ✅ | **3 · Concurrency** | Blocking ThreadPool, `ThreadSafeQueue`, ASan/TSan | [notes](docs/phase-3.md) |
| ✅ | **4 · Broker core + protocol v1** | `PRODUCE`/`FETCH`/`COMMIT`, `TopicLog`, `OffsetTracker`, bounded ingest, CLI, e2e | [notes](docs/phase-4.md) · tagged `v0.4.0` |
| ⬜ | **5 · Event-driven I/O** | `epoll` reactor, idle timeout, backpressure | Phase 5 |
| ⬜ | **6 · AP behaviour measured** | Memory bounds, overload policy, benchmarks, crash loss-window | Phase 6 |
| ⬜ | **7 · Packaging & release** | CLI flags, streaming CLI, graceful drain, README, `v1.0.0` | Phase 7 |

<img src="docs/assets/divider.svg" alt="" width="100%">

## 📚 Documentation

| Document | What's inside |
|:--|:--|
| [`PROTOCOL.md`](docs/PROTOCOL.md) | Frame layout, protocol v1 commands, semantics (a)–(i), size limits, hex examples |
| [`phase-1.md`](docs/phase-1.md) | `recv()` semantics, thread-per-connection, syscall tracing *(historical)* |
| [`phase-2.md`](docs/phase-2.md) | Why big-endian, why 1 MiB, framing |
| [`phase-3.md`](docs/phase-3.md) | ThreadPool design, shutdown internals |
| [`phase-4.md`](docs/phase-4.md) | Broker, TopicLog, OffsetTracker, protocol v1, decision log D1–D19 |

<br>

<div align="center">

<img src="docs/assets/divider.svg" alt="" width="60%">

Released under the [MIT License](LICENSE) · © 2026 Kross

</div>