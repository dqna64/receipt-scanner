# receipt-scanner

Personal receipt-scanning app. See `.agent_dqna64/spec.md` (what/why) and `.agent_dqna64/plans/plan.md` (how/when, step-by-step).

## Prerequisites (macOS, arm64 dev)

```
brew install autoconf autoconf-archive automake libtool cmake dbmate
```

These are needed by some vcpkg ports (e.g. libvips' libexif) that build via autotools.

Clang from the Xcode command line tools (C++20) is used locally; the vcpkg toolchain
picks it up automatically.

The frontend needs Node 20.19+ (Vite 8). On macOS 13 Homebrew builds Node from source, so this
machine uses the official nodejs.org tarball instead.

## First-time setup

```
git submodule update --init --recursive   # fetches vcpkg
git config core.hooksPath .githooks        # build+test before every push
```

vcpkg is a git submodule pinned to a specific commit (see `vcpkg.json`'s `builtin-baseline`),
not a system install — this keeps dependency versions reproducible across machines and CI.

## Running on the VPS

The laptop is too small to run Docker comfortably, so a VPS runs everything below this section.
Edit here, then:

```
scripts/sync-files-to-vps.sh serve   # copy the working tree, build, (re)start the dev server
scripts/sync-files-to-vps.sh test    # copy, build, run the test suite; the pre-push hook does this
scripts/sync-files-to-vps.sh         # copy only; enough for frontend changes, which Vite reloads
ssh -N -L 5173:127.0.0.1:5173 contabo-26-3   # leave open, then browse http://localhost:5173
```

One-time setup on the VPS: Docker, the apt packages from `.github/workflows/ci.yml` plus
`ninja-build`, `dbmate`, Node 20.19+, and a clone in `~/receipt-scanner` with
`git submodule update --init --depth 1 vcpkg && ./vcpkg/bootstrap-vcpkg.sh`, then a `.env` made from
`.env.example`. The script doesn't copy `vcpkg/`, so after a vcpkg bump, update it there by hand.

## Database

```
docker compose up -d postgres
dbmate up      # applies db/migrations/ -- reads DATABASE_URL from .env
```

`dbmate up`/`down` are both clean and reversible (plain SQL migrations, no native Postgres
ENUM types — see the schema comments). The app's own `DbClient` reads discrete `DB_*` vars
from `.env` (same credentials as `POSTGRES_*`, used by dbmate's `DATABASE_URL`).

Until the first deploy, schema changes edit the initial migration in place instead of adding
new ones, so after pulling one, rebuild the local database: `dbmate drop && dbmate up`.

## Build

```
cmake --preset dev
cmake --build --preset dev -j
```

The `dev` preset (`CMakePresets.json`) sets the vcpkg toolchain and the Ninja generator for
`build/`; VS Code's CMake Tools picks the same preset, so an editor configure and the pre-push
hook share one build directory.

The first build compiles Drogon and its dependencies from source via vcpkg — this takes
30-60 minutes. Subsequent builds are incremental. CI caches the vcpkg binary cache so this
cost is paid once, not on every push (see Step 3).

## Test

```
set -a; source .env; set +a
ctest --preset dev
```

Since Step 4 this includes DB integration tests — Postgres must be running, or they'll fail with
a connection error. `ctest` rebuilds their database from `db/migrations/` first
(`scripts/prepare-test-db.sh`, which needs `dbmate`). The pre-push
hook runs the same suite on the VPS.

## Run

```
./build/receipt_scanner_server
curl localhost:8080/api/v1/health
```

Frontend (TypeScript, no framework, + Vite), with the server above running natively on :8080:

```
cd frontend && npm ci && npm run dev
```

`npm run typecheck` runs `tsc` (strict); `npm run build` type-checks first. Vite serves on :5173, on the LAN too (`http://<mac-ip>:5173` from a phone), and proxies `/api`
to :8080, so the session cookie is same-origin.

The tests use their own database (`<DB_NAME>_test`) and bucket (`<S3_BUCKET>-test`), so running
them leaves the dev server's data alone.

## Auth (Step 5)

```
./build/receipt_scanner_server &
./scripts/smoke-test-auth.sh                    # against the native binary, localhost:8080
./scripts/smoke-test-auth.sh http://localhost:8080   # same script also works through Docker/Caddy
```

Open self-service registration (`POST /api/v1/auth/register`), login/logout, password
reset, and email verification. No email provider is wired up yet (spec Open Eng
Decisions) — verification/reset tokens are always created but only logged (`EMAIL_ENABLED=false`
by default), never actually sent. See `.env.example` for the auth-related config knobs
(session sliding-expiry touch interval, rate limits, cookie Secure flag).

## Object storage (Step 6)

```
docker compose up -d minio
ctest --test-dir build -R image_store --output-on-failure
```

`ImageStore` (S3-compatible: MinIO today, AWS S3/R2/B2 later with only a config change) and
its hand-rolled SigV4 signer. The SigV4 algorithm itself is unit-tested against an
independently-computed reference signature (`tests/sigv4_test.cpp`); `tests/image_store_test.cpp`
round-trips real bytes against MinIO. Wired into the running server as of Step 8 (upload).

## Image normalization (Step 7)

```
ctest --test-dir build -R image_normalizer --output-on-failure
```

`ImageNormalizer`: libvips pipeline (decode -> EXIF-orient -> strip ALL metadata -> downscale
to 2048px long edge, never upscale -> encode WebP q80), running on its own
`trantor::EventLoopThreadPool` and bridged back to the caller's coroutine via
`drogon::queueInLoopCoro` -- the CPU-bound work never runs on a Drogon IO loop. Test fixtures
(`tests/fixtures/`) are real images generated once with Pillow (rotated w/ EXIF orientation
tag, GPS-embedded, oversized, undersized) -- tests assert on actual decoded pixel content and
metadata field names, not just byte counts. Wired into the running server as of Step 8
(upload).

## Receipts: upload + image proxy (Step 8)

```
docker compose up -d postgres minio
ctest --test-dir build -R receipt --output-on-failure
```

`POST /api/v1/receipts` (multipart, one or more `image` files -> normalize -> hash -> exact-dup
409 unless `force=true` -> one receipt row + one `receipt_images` row per image, provisional
`kind=purchase`/`direction=outflow` until Step 10's scanner reclassifies); `POST
/api/v1/receipts/:id/images` (add images to any receipt, same dedup/cap rules); `GET
/api/v1/receipts` (paginated list), `GET /api/v1/receipts/:id`, `GET
/api/v1/receipts/:id/images`; `DELETE /api/v1/receipts/:id` (cascades to all stored images);
`GET /api/v1/images/:id` (proxy, auth via the owning receipt, immutable cache headers). All
routes are session-authed and ownership-scoped (missing/not-owned -> 404, never 403). Per-receipt
image cap is `MAX_IMAGES_PER_RECEIPT` (default 8, see `.env.example`) -- enforced at add time
only, bounds LLM vision cost on a rescan rather than storage.

## Docker / Compose (dev environment)

```
cp .env.example .env   # first time only
docker compose up -d
curl localhost:8080/api/v1/health   # through Caddy
docker compose down
```

Brings up app + Postgres + MinIO + Caddy. Postgres (`5432`) and MinIO (`9000`/`9001`) are
mapped to the host for dev convenience (psql, mc, the MinIO console); only Caddy (`8080`)
fronts the app, matching the eventual production posture even in dev. The app image builds
fresh from source inside Docker (vcpkg is cloned there directly, not copied from the host
submodule checkout — see the Dockerfile comment) — first build takes ~5-10 min, same as the
native build; a BuildKit cache mount keeps subsequent builds fast even after Dockerfile edits.

## Dual-architecture

Everything must build on arm64 (macOS dev, this machine) and x86_64 (Linux VPS, CI only).
Never cross-build the x86_64 image on the Mac (QEMU emulation of a C++ build is hours slow) —
the x86_64 deploy image is produced only in GitHub Actions.
