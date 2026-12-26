# Scope of unsupervised action

Decided 2026-10-12, during Step 8 CI troubleshooting.

Default allowed scope: code in this repo, and package dependencies installed and run inside
the Docker containers defined here (docker-compose.yml, Dockerfile).

Beyond that:

- **This repo's GitHub remote (pushes to `main`, triggering/re-running CI)** — allowed
  unsupervised. Still never force-push, never touch repo/branch settings or Actions
  permissions, never delete a workflow run, without asking first.
- **Host machine, outside Docker** — may USE what's already installed (compilers, CLI
  tools, etc.) for diagnosis or builds. May NOT install anything new or upgrade anything
  existing (brew/apt/npm -g/pip/toolchain installs, OS-level config) without explicit
  permission first.
- **External accounts/credentials** (Anthropic API key, email provider, VPS/DNS/TLS for
  the eventual deploy, a container registry for a self-hosted image) — never set up or
  spend against unsupervised. Implement the code path; the user provisions the actual
  account/credential.
  - Specifically: if a self-hosted patched image on a registry (e.g. GHCR) ever becomes
    the right fix for the MinIO Docker Hub situation (see .agent_dqna64/plans/plan.md Step 8 / .agent_dqna64/log.md
    2026-10-05), ask first — the user provisions the registry.

# Edit on the laptop, run on the VPS

Decided 2026-12-26 (user). The dev laptop (8 GB M1) can't run Docker comfortably, so:

- Edit, review and commit only on the laptop. Never edit `~/receipt-scanner` on the VPS
  (`ssh contabo-26-3`): the next sync overwrites it. Its git history isn't kept up to date either.
- `scripts/sync-files-to-vps.sh` copies the working tree there, uncommitted changes included. Add
  `serve` to rebuild and restart the dev server, or `test` to run the test suite.
- The pre-push hook runs `sync-files-to-vps.sh test`, so a push needs the VPS to be reachable.
- The VPS is on the public internet: publish container ports on 127.0.0.1 only (Docker bypasses
  ufw), and reach the app through an SSH tunnel.
- `.env` and `sample-receipts/` are never synced. The VPS has its own `.env`.

# Schema changes before the first deploy

Decided 2026-11-08 (user). Until the app is deployed with a live database, change the schema by
editing `db/migrations/20260906000000_initial_schema.sql` instead of adding a migration, then
rebuild the database on the VPS with `dbmate drop && dbmate up` (this deletes the
dev server's data; the tests have their own database, which `ctest` rebuilds by itself). From the
first deploy on, every schema change is a new migration again.
