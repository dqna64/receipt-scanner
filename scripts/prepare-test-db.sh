#!/usr/bin/env bash
# Rebuilds the tests' own database, <name>_test, from db/migrations/. ctest runs this before any
# test (the test_db fixture in tests/CMakeLists.txt). It drops the database first, because until
# the first deploy the initial migration is edited in place, which `dbmate up` wouldn't notice.
set -euo pipefail

repo_root="$(cd "$(dirname "$0")/.." && pwd)"
# The tests read DB_* from the same environment, and without a password they hang rather than fail.
# Failing here makes ctest skip them all at once.
if [ -z "${DATABASE_URL:-}" ] || [ -z "${DB_PASSWORD:-}" ]; then
  echo "prepare-test-db: DATABASE_URL and DB_PASSWORD must be set -- run 'set -a; source .env; set +a' first" >&2
  exit 1
fi

# postgres://user:pass@host:port/name?params -> the same with name_test.
if [[ ! "$DATABASE_URL" =~ ^([^?]*/)([^/?]+)(\?.*)?$ ]]; then
  echo "prepare-test-db: can't find the database name in DATABASE_URL" >&2
  exit 1
fi
test_url="${BASH_REMATCH[1]}${BASH_REMATCH[2]}_test${BASH_REMATCH[3]:-}"

cd "$repo_root"
dbmate --url "$test_url" --no-dump-schema drop
dbmate --url "$test_url" --no-dump-schema up
