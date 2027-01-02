# Benchmarks

All numbers are from the same machine. Rows are append-only: old rows are never edited.

## Machine

| | |
|:--|:--|
| CPU | 11th Gen Intel(R) Core(TM) i5-11300H @ 3.10GHz |
| Cores (`nproc`) | 8 |
| Kernel | 6.18.33.2-microsoft-standard-WSL2 |
| Build | Release (`-DCMAKE_BUILD_TYPE=Release`) |
| Transport | loopback (127.0.0.1) — CPU-bound, not network-bound |
| Pinning | server `taskset -c 0-1`, bench `taskset -c 2-3` |

## Baseline — Phase 5 (v0.5.0)

Command:

```bash
taskset -c 0-1 ./build-release/aether_server 8080 2>/dev/null &
taskset -c 2-3 ./build-release/aether_bench --conns 4 --msgs 200000 --size 128
```

| Date | Commit | Conns | Msgs | Size | Pipeline | msg/s | MB/s | p50 µs | p99 µs | max µs | Notes |
|:--|:--|--:|--:|--:|--:|--:|--:|--:|--:|--:|:--|
| 2026-01-02 | 65857a7 | 4 | 200000 | 128 | 1 | 31242.6 | 3.81 | 120 | 224 | 2428 | median of 3; warm-up excluded; `TCP_NODELAY` on client + server |

Raw runs (msg/s, p50, p99, max):

| Run | msg/s | p50 µs | p99 µs | max µs |
|--:|--:|--:|--:|--:|
| 1 | 31242.6 | 120 | 224 | 2901 |
| 2 | 30381.6 | 122 | 243 | 2428 |
| 3 | 31298.2 | 120 | 219 | 1485 |

## Findings

- **Nagle + delayed ACK (fixed on Day 21).** Before setting `TCP_NODELAY` on the client socket, every `call` took ~44 ms (91 msg/s, p50 44001 µs): the client sent the 4-byte length and the payload as two small writes, Nagle held the second until the first was ACKed, and the server's delayed ACK added ~40 ms. Setting `TCP_NODELAY` in `AetherClient::connect` dropped p50 to 120 µs and raised throughput to ~31k msg/s. The server already had `TCP_NODELAY`; the client did not.
