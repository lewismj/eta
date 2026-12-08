#!/bin/sh
# eta-node - entrypoint of the Eta actor image.
#
#   eta-node worker        connect to $ETA_COORDINATOR and serve spawn requests
#   eta-node coordinator   listen for workers and run the jobs
#   eta-node selftest      check that every native sidecar loads (exit 1 if not)
#   eta-node <cmd> ...     run any other command (e.g. `eta repl`, `sh`)
#
# Extra arguments after the role are passed to the Eta program.
#
# Environment:
#   ETA_COOKIE_FILE        cookie file (default /run/secrets/eta-cookie)
#   ETA_NODE_NAME          node name (default eta@<hostname>, coordinator eta@coordinator)
#   ETA_INSECURE           1 (default) allows plain tcp beyond loopback; the
#                          cookie is not encrypted, so keep to a private network
#   ETA_FINGERPRINT        handshake fingerprint (default: the image's code hash)
#   worker:      ETA_COORDINATOR (required, e.g. tcp://coordinator:9100)
#                ETA_PARENT      exit when this node goes down (e.g. eta@coordinator)
#   coordinator: ETA_LISTEN (tcp://0.0.0.0:9100), ETA_MIN_NODES (1),
#                ETA_WORKERS_PER_NODE (2), ETA_JOBS (64), ETA_SAMPLES (200000),
#                ETA_WAIT_MS (120000)
set -eu

app="${ETA_APP:-/opt/eta/docker/cluster}"

role="${1:-worker}"
[ "$#" -gt 0 ] && shift

case "$role" in
  worker|coordinator) ;;
  selftest)
    # Load every native sidecar on the main thread and in an actor.
    cd "$app"
    out="$(eta run -p launcher --quiet -- selftest "$@" 2>&1)" || true
    printf '%s\n' "$out"
    case "$out" in *"selftest: ok"*) exit 0 ;; *) exit 1 ;; esac
    ;;
  *) exec "$role" "$@" ;;
esac

cookie_file="${ETA_COOKIE_FILE:-/run/secrets/eta-cookie}"
if [ ! -r "$cookie_file" ]; then
  echo "eta-node: cannot read the cookie file $cookie_file (mount it as a secret or set ETA_COOKIE_FILE)" >&2
  exit 2
fi
fingerprint="${ETA_FINGERPRINT:-$(cat "$app/FINGERPRINT")}"
insecure=""
[ "${ETA_INSECURE:-1}" = "1" ] && insecure="--insecure"

cd "$app"

if [ "$role" = "worker" ]; then
  : "${ETA_COORDINATOR:?set ETA_COORDINATOR, e.g. tcp://coordinator:9100}"
  set -- worker \
    --name "${ETA_NODE_NAME:-eta@$(hostname)}" \
    --connect "$ETA_COORDINATOR" \
    --cookie-file "$cookie_file" \
    --fingerprint "$fingerprint" \
    ${ETA_PARENT:+--parent "$ETA_PARENT"} \
    $insecure "$@"
else
  set -- coordinator \
    --name "${ETA_NODE_NAME:-eta@coordinator}" \
    --listen "${ETA_LISTEN:-tcp://0.0.0.0:9100}" \
    --cookie-file "$cookie_file" \
    --fingerprint "$fingerprint" \
    --min-nodes "${ETA_MIN_NODES:-1}" \
    --per-node "${ETA_WORKERS_PER_NODE:-2}" \
    --jobs "${ETA_JOBS:-64}" \
    --samples "${ETA_SAMPLES:-200000}" \
    --wait-ms "${ETA_WAIT_MS:-120000}" \
    $insecure "$@"
fi

# eta run loads the compiled .etac built into the image (see actor.dockerfile).
exec eta run -p launcher --quiet -- "$@"
