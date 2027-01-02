#include "auth/SodiumInit.h"
#include "config/Env.h"
#include "jobs/ScheduledJobs.h"
#include "scan/ScanServices.h"
#include "storage/VipsInit.h"

#include <drogon/drogon.h>
#include <drogon/orm/DbConfig.h>

#include <cstdio>

// HealthController/AuthController (METHOD_LIST_BEGIN/END) self-register via static
// initialization in their own translation units — see CMakeLists.txt for why
// receipt_scanner_lib is an OBJECT library (a STATIC library would let the linker drop
// those unreferenced .o files entirely).

int main() {
  using receipt_scanner::config::envOr;

  // stdout is fully-buffered (not line-buffered) whenever it isn't a TTY -- i.e. always,
  // once this runs under Docker/CI/nohup. Without this, log lines (including the
  // EMAIL_ENABLED=false verification/reset token logs) can sit invisible in a buffer
  // indefinitely instead of reaching `docker logs`/a redirected file promptly.
  setvbuf(stdout, nullptr, _IOLBF, 0);

  receipt_scanner::auth::ensureSodiumInitialized();
  receipt_scanner::storage::initVips("receipt_scanner");

  // A receipt can carry up to MAX_IMAGES_PER_RECEIPT images (default 8) at 15MB
  // each (spec Upload constraints) -- generous headroom over that worst case for multipart
  // framing overhead. Caddy enforces its own copy of the per-file limit in front of this
  // (docker-compose); this is the app-layer backstop.
  drogon::app().setClientMaxBodySize(130 * 1024 * 1024);

  // Serve no files off disk. Drogon's static-file router otherwise serves the process's
  // working directory for a default allowlist of extensions (html, js, css, svg, png, jpg,
  // ...), which would expose anything beside the binary -- receipt photos, node_modules HTML
  // on this origin -- with no auth. The frontend is served by Caddy, never by this process,
  // so an empty file-type set is the whole static surface we want.
  drogon::app().setFileTypes({});

  drogon::orm::PostgresConfig dbConfig{
      .host = envOr("DB_HOST", "localhost"),
      .port = static_cast<unsigned short>(std::stoi(envOr("DB_PORT", "5432"))),
      .databaseName = envOr("DB_NAME", "receipt_scanner"),
      .username = envOr("DB_USER", "receipt_scanner"),
      .password = envOr("DB_PASSWORD", ""),
      .connectionNumber = 4,
      .name = "default",
      .isFast = false,
      .characterSet = "",
      .timeout = -1.0,
      .autoBatch = false,
      .connectOptions = {},
  };
  drogon::app().addDbClient(dbConfig);

  drogon::app()
      .addListener(envOr("LISTEN_ADDRESS", "0.0.0.0"), static_cast<uint16_t>(std::stoi(envOr("LISTEN_PORT", "8080"))))
      .setThreadNum(4);
  // The timers need the running main loop (and the DB client and S3 store, which come up with
  // it), hence a beginning advice rather than starting them here.
  drogon::app().registerBeginningAdvice([] {
    receipt_scanner::scan::startScanWorker();
    receipt_scanner::jobs::startScheduledJobs();
  });
  drogon::app().run();
  return 0;
}
