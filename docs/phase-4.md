# 🧠 Phase 4: Broker Core & Protocol v1

> **Status:** 🏁 tagged v0.4.0 · **Roadmap:** `plan/ROADMAP.vi.md` (Day numbers refer to the Phase 4–7 roadmap, not to `phase-1..3.md`)

---

## 📅 Day 1 — Documentation drift check

**What was done:**
- Added `plan/ROADMAP.vi.md` (Vietnamese planning doc, tracked in git, outside `docs/`).
- Froze historical docs: `docs/phase-1.md`, `phase-2.md`, `phase-3.md` now start with `<!-- historical -->`.
- Added `tools/check_docs.sh` (4 rules: path existence, test files in CMake, relative links, test-count in README).
- Wired `check_docs.sh` into the Release job of `.github/workflows/build.yml`.

**Decisions:**
- **D1 — Roadmap in `plan/`, not `docs/`.** `docs/` is English-only repo documentation; the roadmap is a personal Vietnamese planning doc. Avoids mixing languages and avoids two sources of truth.
- **D2 — `check_docs.sh` skips `plan/`.** Roadmap paths are *planned*, not *current*; they must not be checked against the working tree.
- **D3 — Removed `docs/journal/`.** `docs/journal/audit-plan.md` and `audit-log.md` were created only to keep commits green during the audit period, not because they carried value. Same category as the previously removed `DECISIONS.md`, `inventory.md`, `TODO.md`. `check_docs.sh` now scans only `README.md` and `docs/*.md`.

**Verification:**
- `bash tools/check_docs.sh` → red on the old tree (broken links, `audit/clean` in CI), green after fixes.
- CI: Release job runs the script.

---

## 📅 Day 2 — Protocol v1 specification

**What was done:**
- Rewrote `docs/PROTOCOL.md` for v1: request/response envelopes, command table, status codes, semantics (a)–(g), size limits, worked hex examples.
- Moved `kMaxFrameSize` from `frame.hpp` to `config.hpp`; added `kMaxMessageSize`, `kMaxTopics`, `kMaxGroups`, `kMaxFetchMessages` and two `static_assert`s.
- Added `#include "config.hpp"` to `src/frame.cpp` and `src/client.cpp`.

**Decisions:**
- **D4 — Protocol v1 lives inside the frame `Payload`.** No changes to `frame.cpp` or `FrameDecoder`; v1 is a structure inside the existing 1 MiB frame. Keeps the framing layer stable and testable.
- **D5 — `kOk` on `PRODUCE` means "accepted into broker memory", not "stored on disk".** Matches the AP design: fast ACK, data loss on crash is accepted and documented.
- **D6 — `COMMIT(k)` means "next FETCH starts at k".** Offset semantics are off-by-one-prone; writing it down once prevents a classic bug.

**Verification:**
- `cmake --build build -j` → green.
- `ctest --test-dir build --output-on-failure` → green.
- `bash tools/check_docs.sh` → green.

---

## 📅 Day 3 — Protocol v1 codec

**What was done:**
- Added `include/message.hpp` + `src/message.cpp`: `Command`, `StatusCode`, `Request`, `decode_request`, `encode_response`, `encode_request`, `decode_response`, `BodyReader`.
- Added `tests/test_message.cpp`.
- Patched PROTOCOL.md semantics: (h) ACK ≠ visible to FETCH; (i) only PRODUCE creates topics.
- Patched PROTOCOL.md size limits: `kMaxTopics` is a hard limit, not soft.

**Decisions:**
- **D7 — ACK does not imply visibility.** `kOk` is returned before the worker appends to the log; consumers must poll. Tests and e2e use bounded waits, not fixed sleeps.
- **D8 — Only PRODUCE creates topics.** `FETCH`/`COMMIT` on a non-existent topic return an empty result, never create. Prevents untrusted clients from creating topics by asking.
- **D9 — `kMaxTopics = 64` is a hard limit**, enforced at `PRODUCE` (Day 7). Supersedes the "soft" wording from Day 2.
- **D10 — `kIngestCapacity` is defined on Day 6**, not Day 2; it is a broker constant, not a protocol constant.

**Verification:**
- `./build/aether_tests --gtest_filter='MessageCodec.*'` → green.
- ASan with fuzz-lite → green.
- `decode_request`/`decode_response` return `nullopt` on garbage, never throw.

---

## 📅 Day 4 — TopicLog

**What was done:**
- Added `include/topic_log.hpp` + `src/topic_log.cpp`: append-only log with offsets, `deque` + `mutex`.
- Added `tests/test_topic_log.cpp`: offset continuity, multiple read windows, end-of-log, `max_bytes`, 4-thread append + 1-thread read (20,000 messages).

**Verification:**
- `./build/aether_tests --gtest_filter='TopicLog.*'` → green.
- TSan → green.
- Test-effectiveness check: commented out `lock_guard` in `TopicLog::append`, rebuilt with TSan, ran `TopicLog.ConcurrentAppendAndRead`. TSan reported a data race on `messages_` (deque::push_back). Restored `lock_guard`, TSan green. Confirms the concurrency test catches real races.

---

## 📅 Day 5 — OffsetTracker

**What was done:**
- Added `include/offset_tracker.hpp` (header-only): `OffsetTracker` with `get`/`commit`, keyed by `topic + "/" + group`.
- Added `tests/test_offset_tracker.cpp`: default 0, forward commit, reject backward, same offset ok, two groups independent, two topics independent, off-by-one, `kMaxGroups` limit, 8-thread concurrent commit.

**Decisions:**
- **D11 — OffsetTracker does not persist to disk.** Restarting the broker loses all committed offsets. This matches the AP in-memory design: fast, simple, and data loss on crash is accepted and documented.

**Verification:**
- `./build/aether_tests --gtest_filter='OffsetTracker.*'` → green.
- TSan → green.

---

## 📅 Day 6 — Bounded ingest queue

**What was done:**
- `ThreadSafeQueue`: added `explicit ThreadSafeQueue(std::size_t capacity = 0)`, `bool try_push(T&)`, `std::size_t size() const`. `capacity = 0` keeps unlimited behavior; `push`/`pop`/`close` unchanged.
- `config.hpp`: added `kIngestCapacity = 65536` (used by Broker on Day 7).
- `tests/test_thread_safe_queue.cpp`: added bounded tests (full → false, pop → true, close → false, unlimited, MPMC 4P/2C).

**Decisions:**
- **D12 — `try_push` takes `T&` and moves only after the bounds check.** Taking by value would copy; moving before the check would consume the item on rejection, making `kBusy` impossible to return with the payload intact.
- **D13 — `capacity = 0` means unlimited**, preserving the old 6 tests. Broker always passes `kIngestCapacity` (non-zero) on Day 7.

**Verification:**
- `./build/aether_tests` → green (old + new tests).
- TSan → green.

---

## 📅 Day 7 — Broker

**What was done:**
- Added `include/broker.hpp` + `src/broker.cpp`: `Broker` wiring `ThreadSafeQueue` (ingest), `TopicLog` (per-topic), `OffsetTracker`. `produce`/`fetch`/`commit`/`start`/`stop`.
- Async worker (`std::jthread`) drains the ingest queue into `TopicLog`.
- Added `tests/test_broker.cpp`: produce-without-start fills queue then `kBusy`; produce/fetch after worker; 1000 messages in order; fetch/commit/fetch; unknown topic; commit beyond next_offset rejected; `stop()` drains accepted messages.

**Decisions:**
- **D14 — Constructor does not start the worker.** `start()`/`stop()` are explicit, so tests can create a broker without a worker (needed for deterministic overload tests on Day 25).
- **D15 — Topics are created in `produce`, not in the worker.** Creating them lazily in the worker would let unknown topics sit in the queue uncounted, exceeding `kMaxTopics`. `fetch`/`commit` never create topics (rule (i)).
- **D16 — `topics_` stores `unique_ptr<TopicLog>`.** Keeps `TopicLog` addresses stable across rehash, so the worker's raw pointer stays valid.

**Verification:**
- `./build/aether_tests --gtest_filter='Broker.*'` → green.
- TSan → green.

---

## 📅 Day 8 — Serve broker commands over the network

**What was done:**
- `session.cpp`: replaced `handle_echo` with `handle_session` (recv → FrameDecoder → decode_request → dispatch_request → encode_response → encode_frame → send_all). Extracted pure `dispatch_request(Broker&, const Request&) -> std::vector<uint8_t>` for reuse in Phase 5 and direct testing on Day 25.
- `message.hpp/cpp`: made `append_u16_be`/`append_u32_be`/`append_u64_be`/`append_bytes` public (were `static` in `message.cpp`).
- `tcp_server.hpp/cpp`: added `Broker broker_` before `ThreadPool pool_`; `run()` calls `broker_.start()`/`broker_.stop()`; submits `handle_session(conn_ptr, broker_)`.
- Bad v1 request → `kBadRequest`, connection kept. Bad frame (header > 1 MiB) → connection closed.
- Removed per-frame Info logging.
- `aether_frame_torture`: coalescing/fragmentation now send PING and check `kOk` (3 and 1 responses).

**Decisions:**
- **D17 — `dispatch_request` is a pure function.** No socket, no I/O. Phase 5 reuses it; Day 25 tests call it directly without a network.
- **D18 — `append_*` helpers are public in `message.hpp`.** They are general big-endian byte writers, used by both `message.cpp` and `session.cpp`.

**Verification:**
- `printf '\x00\x00\x00\x03\x04\x00\x00' | nc -q1 127.0.0.1 8080 | xxd -p` → `0000000100` (PING).
- PRODUCE vector → `0000000100`.
- `./build/aether_frame_torture` → `[ALL PASS]`.

--

## 📅 Day 9 — CLI and e2e quickstart

**What was done:**
- `aether_server` accepts port from `argv[1]`.
- `AetherClient::call(const Request&) -> std::optional<Response>`: encode_request → send_frame → recv_frame → decode_response.
- `aether_cli`: subcommands `ping`, `produce`, `fetch`, `commit`, with `--host`/`--port`.
- `tests/e2e/quickstart.sh`: starts server on a random port, waits with `nc -z`, runs produce/fetch/commit, uses `fetch_until` to handle ACK-before-visible (rule (h)).
- CI Release job runs the script (`ci: run e2e quickstart on Release`).

**Decisions:**
- **D19 — e2e waits via `fetch_until`, not fixed sleep.** ACK precedes log visibility (D7), so the script polls up to ~3s instead of sleeping.

**Verification:**
- `./tests/e2e/quickstart.sh build` → `E2E OK`.
- Manual: `ping` → `OK`, `produce t hello` → `OK`, `fetch t g 10` → `hello`, `commit t g 1` → `OK`.

---

## 🏁 Phase 4 Summary

**Message journey:**

```mermaid
flowchart LR
    P["Producer"] -->|"PRODUCE"| S["session<br/>(ThreadPool worker)"]
    S -->|"try_push (full → kBusy)"| Q[("IngestQueue<br/>kIngestCapacity")]
    S -.->|"ACK immediately"| P
    Q --> W["BrokerWorker<br/>(jthread)"]
    W -->|append| L[("TopicLog<br/>deque + offsets")]
    C["Consumer"] -->|"FETCH (topic, group)"| S
    S -->|read| L
    C -->|"COMMIT offset"| S
    S --> T[("OffsetTracker<br/>(topic, group) → offset")]
```

**Key decisions:**
- **D5** — `kOk` on `PRODUCE` = accepted into memory, not stored on disk.
- **D7** — ACK precedes visibility; consumers poll, tests use bounded waits.
- **D11** — `OffsetTracker` does not persist; a restart loses offsets.

**What is not in Phase 4 (deliberately):**
- `epoll` event loop — Phase 5.
- Bounded `TopicLog` retention (eviction) — Phase 6.
- Full CLI flags, graceful shutdown, packaging — Phase 7.
- No benchmarks yet; numbers land in Phase 6 with commit hashes.

**Test surface at tag `v0.4.0`:**
- GoogleTest (`<57>` tests): message codec, TopicLog, OffsetTracker, ThreadSafeQueue, Broker.
  - Counted with: `./build/aether_tests --gtest_list_tests | grep -c '^  '`
- Torture: coalescing, fragmentation, malicious frame.
- e2e: `tests/e2e/quickstart.sh`.
- Sanitizers: ASan, TSan, UBSan green.

**Fixes during wrap-up (Day 10):**
- FETCH `max_msgs` was not clamped to `kMaxFetchMessages` and `0` was not rejected. Fixed in `dispatch_request`: `0` → `kBadRequest`, `>1000` → clamp.
- FETCH response could exceed 1 MiB when the log had many large messages, causing `encode_frame` to throw and the connection to close (and the group to get stuck on retry). Fixed in `Broker::fetch`: `max_bytes = kMaxFrameSize - 13 - 4 * max_msgs`.

## 📅 Day N — *(next entry when there is something to document)*