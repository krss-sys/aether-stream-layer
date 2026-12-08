#!/usr/bin/env bash
set -euo pipefail

BUILD_DIR="${1:-build}"
SERVER="./${BUILD_DIR}/aether_server"
CLI="./${BUILD_DIR}/aether_cli"
PORT=$((20000 + RANDOM % 20000))
HOST=127.0.0.1

if [[ ! -x "$SERVER" ]]; then
    echo "Server binary not found: $SERVER" >&2
    exit 1
fi
if [[ ! -x "$CLI" ]]; then
    echo "CLI binary not found: $CLI" >&2
    exit 1
fi

"$SERVER" "$PORT" &
SRV=$!
trap 'kill $SRV 2>/dev/null || true' EXIT

for _ in $(seq 1 50); do
    if nc -z "$HOST" "$PORT" 2>/dev/null; then
        break
    fi
    sleep 0.1
done

if ! nc -z "$HOST" "$PORT" 2>/dev/null; then
    echo "Server did not start on port $PORT" >&2
    exit 1
fi

fetch_until() {
    local expected="$1"
    local deadline="$2"
    local out=""
    for _ in $(seq 1 30); do
        out=$("$CLI" --host "$HOST" --port "$PORT" fetch t g 100 2>/dev/null || true)
        local count
        count=$(printf '%s\n' "$out" | grep -c . || true)
        if [[ "$count" -ge "$expected" ]]; then
            printf '%s\n' "$out"
            return 0
        fi
        sleep 0.1
    done
    printf '%s\n' "$out"
    return 1
}

run() { "$CLI" --host "$HOST" --port "$PORT" "$@"; }

run produce t msg1 >/dev/null
run produce t msg2 >/dev/null
run produce t msg3 >/dev/null

diff <(fetch_until 3 3) <(printf 'msg1\nmsg2\nmsg3\n') || { echo "FAIL: initial fetch mismatch" >&2; exit 1; }

run commit t g 3 >/dev/null

diff <(run fetch t g 100) <(printf '') || { echo "FAIL: fetch after commit not empty" >&2; exit 1; }

run produce t msg4 >/dev/null

diff <(fetch_until 1 3) <(printf 'msg4\n') || { echo "FAIL: fetch after new produce mismatch" >&2; exit 1; }

echo "E2E OK"