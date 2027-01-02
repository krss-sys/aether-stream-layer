# Phase 6 — AP characteristics: memory limits, overload, measurement

> **Status:** 🚧 in progress

## 📅 Day 21 — Benchmark tool and baseline

**What was done:**
- Added `tools/aether_bench.cpp`: `--host --port --conns --msgs --size --pipeline --topic`. Each connection is one `std::jthread` using `AetherClient`; per-thread latency samples are kept in a local vector and merged after join (no mutex per sample). Reports msg/s, MB/s, p50/p99/max latency in µs, and counts `kOk` / `kBusy` / `kBadRequest` / no-response separately; throughput is computed on `kOk` only.
- Fixed `AetherClient::connect` to set `TCP_NODELAY` on the client socket. The server already set it (`event_loop.cpp:96`); the client did not.
- Ran the baseline on `build-release` with `taskset` pinning (server `0-1`, bench `2-3`), 3 runs, warm-up excluded, median reported.
- Wrote `docs/BENCHMARKS.md` with machine info, raw runs, median, and the Nagle finding.

**Decisions:**
- **D40 — Benchmark tool is single-thread-per-connection, not non-blocking.** `AetherClient::call` is blocking request-response; one thread per connection keeps the tool simple and matches the pipeline-1 scenario. A non-blocking/pipelined client is a later change if the baseline ever needs it.
- **D41 — `TCP_NODELAY` belongs on both ends.** The server had it; the client did not. Without it, a 4-byte length write followed by the payload hits Nagle + delayed ACK: every `call` took ~44 ms (91 msg/s, p50 44001 µs). With it, p50 is 120 µs and throughput ~31k msg/s. This was found by the benchmark, not predicted by the roadmap.
- **D42 — Baseline numbers are machine-bound and commit-bound.** `docs/BENCHMARKS.md` records CPU model, kernel, build type, pinning, and commit hash; rows are append-only. A number without a machine and a commit is not a baseline.

**Verification:**
- `aether_bench --conns 4 --msgs 1000 --size 128`: ok=1000, busy=0, p50=121 µs (after the `TCP_NODELAY` fix).
- Baseline N=200000, 3 runs, median: **31242.6 msg/s, 3.81 MB/s, p50 120 µs, p99 224 µs, max 2428 µs**; `busy=0`.
- `docs/BENCHMARKS.md` written; commit `<hash>`.

---

