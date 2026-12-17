#!/usr/bin/env bash
# Measure one ui:serve process with 1, 20 and 200 pages open, behind Caddy
# with HTTPS: first with nothing changing, then with a board update a second.
#
#   eta/qa/bench/ui_serve/run.sh [path/to/etai]
#
# Linux, with Node.js 22 and caddy on PATH. PAGES, SECONDS_EACH and BOARDS
# change what is run. Results go to the screen and to results.jsonl in OUT.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../../../.." && pwd)"
ETAI="${1:-$ROOT/build-release/eta/tools/interpreter/etai}"
PAGES="${PAGES:-1 20 200}"
BOARDS="${BOARDS:-0 1000}"
SECONDS_EACH="${SECONDS_EACH:-20}"
OUT="${OUT:-$(mktemp -d)}"

[ -x "$ETAI" ] || { echo "no etai at $ETAI" >&2; exit 1; }
for tool in node caddy; do
    command -v "$tool" >/dev/null || { echo "$tool is not on PATH" >&2; exit 1; }
done

# Keep the port, the token and Caddy's certificate out of your own settings.
export XDG_CONFIG_HOME="$OUT/config" XDG_DATA_HOME="$OUT/data"
export ETA_UI=none BOARD_PORT="${BOARD_PORT:-28080}" HTTPS_PORT="${HTTPS_PORT:-8443}" BOARD_PAGES=1000
unset ETA_UI_HOST
URL_FILE="$XDG_CONFIG_HOME/eta/ui/eta.cookbook.many-users.url"

eta_pid=""
caddy_pid=""
finish() {
    [ -z "$caddy_pid" ] || kill "$caddy_pid" 2>/dev/null || true
    [ -z "$eta_pid" ] || kill "$eta_pid" 2>/dev/null || true
    wait 2>/dev/null || true
    eta_pid=""
    caddy_pid=""
}
trap finish EXIT

wait_for() { # what, then a command that succeeds once it is there
    local what="$1"; shift
    for _ in $(seq 150); do
        if "$@" >/dev/null 2>&1; then return 0; fi
        sleep 0.2
    done
    echo "$what did not start; see $OUT" >&2
    return 1
}

for board_ms in $BOARDS; do
    for pages in $PAGES; do
        # A new process each time, so memory is not left over from the last run.
        rm -f "$URL_FILE"
        BOARD_MS="$board_ms" "$ETAI" --path "$ROOT/stdlib" "$ROOT/cookbook/ui/many-users.eta" \
            >"$OUT/eta.log" 2>&1 &
        eta_pid=$!
        wait_for etai test -s "$URL_FILE"
        caddy run --config "$HERE/Caddyfile" --adapter caddyfile >"$OUT/caddy.log" 2>&1 &
        caddy_pid=$!
        wait_for caddy curl -ks "https://localhost:$HTTPS_PORT/"

        token="$(sed 's/.*?t=//' "$URL_FILE" | tr -d '\n')"
        # Only for this run's own certificate, on this machine.
        line="$(NODE_TLS_REJECT_UNAUTHORIZED=0 NODE_NO_WARNINGS=1 node "$HERE/load.mjs" \
            --url "https://localhost:$HTTPS_PORT/?t=$token" --pages "$pages" --seconds "$SECONDS_EACH" \
            --pid "eta=$eta_pid" --pid "caddy=$caddy_pid")"
        echo "{\"board_ms\":$board_ms,\"result\":$line}" | tee -a "$OUT/results.jsonl"
        finish
        sleep 1
    done
done
echo "Saved in $OUT/results.jsonl"
