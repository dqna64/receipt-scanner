#!/usr/bin/env bash
# Runs the whole test suite as parallel shards, for speed. The tests TRUNCATE their tables, so each
# shard gets a database of its own, <DB_NAME>_shard<N>_test, rebuilt from db/migrations/ first.
# CI runs plain ctest instead, which gives every test its own process.
#
# Usage: run-tests-in-shards.sh [shards]   (default 6). Build first. Reads DB_* and DATABASE_URL from
# the environment, like the tests. Prints the full output of a shard that fails.
set -euo pipefail

repo_root="$(cd "$(dirname "$0")/.." && pwd)"
shards="${1:-6}"
logs="$(mktemp -d)"
trap 'rm -rf "$logs"' EXIT

if [[ ! "${DATABASE_URL:-}" =~ ^([^?]*/)([^/?]+)(\?.*)?$ ]]; then
  echo "run-tests-in-shards: DATABASE_URL must be set and name a database" >&2
  exit 1
fi
url_start="${BASH_REMATCH[1]}"
url_params="${BASH_REMATCH[3]:-}"
name="${DB_NAME:-${BASH_REMATCH[2]}}"

run_shard() {
  export DB_NAME="${name}_shard$1"
  DATABASE_URL="$url_start$DB_NAME$url_params" "$repo_root/scripts/prepare-test-db.sh" || return 1
  # The timeout turns a hung connection into a failure.
  # The fixed order makes the shards add up to the whole suite: Catch2 shuffles by default, each
  # shard differently, so tests would be repeated in some and missing from all.
  timeout 300 "$repo_root/build/tests/unit_tests" --order lex --shard-count "$shards" --shard-index "$1"
}

pids=()
for ((i = 0; i < shards; i++)); do
  run_shard "$i" >"$logs/$i" 2>&1 &
  pids+=($!)
done

failed=0
for ((i = 0; i < shards; i++)); do
  if wait "${pids[$i]}"; then
    echo "shard $((i + 1))/$shards: $(grep 'All tests passed' "$logs/$i")"
  else
    failed=1
    echo "shard $((i + 1))/$shards FAILED:"
    cat "$logs/$i"
  fi
done
exit "$failed"
