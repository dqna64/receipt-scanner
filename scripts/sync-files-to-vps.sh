#!/usr/bin/env bash
# Copies this working tree, uncommitted changes included, to the VPS, which runs everything the
# laptop is too small for. Code is edited only on the laptop: a sync overwrites the VPS copy.
#
#   sync-files-to-vps.sh         copy the files only (Vite reloads frontend changes by itself)
#   sync-files-to-vps.sh serve   ... then build, and (re)start the API server and Vite
#   sync-files-to-vps.sh test    ... then build, and run the whole test suite (the pre-push hook)
#
# Don't sync again while a test run is building: the build would mix the two versions.
# VPS_HOST (an ssh host) and VPS_DIR (relative to its home) override the destination.
set -euo pipefail

host="${VPS_HOST:-contabo-26-3}"
dir="${VPS_DIR:-receipt-scanner}"
mode="${1:-files}"
case "$mode" in
  files | serve | test) ;;
  *)
    echo "usage: $(basename "$0") [serve|test]" >&2
    exit 2
    ;;
esac

repo_root="$(cd "$(dirname "$0")/.." && pwd)"
ssh_opts=(-o BatchMode=yes -o ConnectTimeout=10)

# A wrong VPS_DIR would let --delete empty some other folder.
if ! ssh "${ssh_opts[@]}" "$host" "test -f '$dir/.env' && test -f '$dir/vcpkg.json'"; then
  echo "sync-files-to-vps: can't reach $host, or ~/$dir there isn't a receipt-scanner checkout with a .env" >&2
  exit 1
fi

# --delete never touches a path that is excluded here, so the VPS keeps its own .env (and vim's
# swap file while someone edits it), build/ and node_modules/. No --times: a copied file must look
# newer than the VPS's last build, or ninja could skip it; --checksum then decides what to copy.
rsync -rlz --executability --checksum --delete --itemize-changes -e "ssh ${ssh_opts[*]}" \
  --exclude=.git --exclude=/vcpkg --exclude=/.env --exclude=/sample-receipts --exclude=/build \
  --exclude=/.agent_dqna64 --exclude=/.cache --exclude=/.claude --exclude=/notes.md \
  --exclude='.*.sw?' \
  --filter=':- .gitignore' \
  "$repo_root/" "$host:$dir/"

[ "$mode" = files ] && exit 0

# In a function with no stdin, because bash is reading this script from stdin as it runs.
ssh "${ssh_opts[@]}" "$host" "bash -s -- '$dir' '$mode'" <<'REMOTE'
main() {
  set -euo pipefail
  cd "$1"
  set -a
  source .env
  set +a

  docker compose --progress quiet up -d --wait postgres minio
  cmake --preset dev >/dev/null
  if [ "$2" = test ]; then
    cmake --build --preset dev
    scripts/run-tests-in-shards.sh
    return
  fi

  cmake --build --preset dev --target receipt_scanner_server
  dbmate --no-dump-schema up
  pkill -f '^build/receipt_scanner_server$' && sleep 1
  setsid nohup build/receipt_scanner_server >/tmp/receipt-scanner-server.log 2>&1 &

  cd frontend
  local vite="$PWD/node_modules/.bin/vite"
  if [ package-lock.json -nt node_modules/.package-lock.json ]; then
    pkill -f "$vite" && sleep 1
    npm ci --no-fund --no-audit
  fi
  if ! pgrep -f "$vite" >/dev/null; then
    setsid nohup npx vite --host 127.0.0.1 >/tmp/receipt-scanner-vite.log 2>&1 &
  fi

  for _ in $(seq 1 20); do
    if curl -sf -o /dev/null http://127.0.0.1:5173/ && curl -sf -o /dev/null http://127.0.0.1:8080/api/v1/health; then
      echo "Serving. Logs: /tmp/receipt-scanner-{server,vite}.log on the VPS."
      return
    fi
    sleep 1
  done
  tail -n 20 /tmp/receipt-scanner-server.log /tmp/receipt-scanner-vite.log
  echo "sync-files-to-vps: the servers didn't come up within 20s" >&2
  return 1
}
main "$@" </dev/null
REMOTE

if [ "$mode" = serve ]; then
  echo "Open the tunnel with: ssh -N -L 5173:127.0.0.1:5173 $host   then browse http://localhost:5173"
fi
