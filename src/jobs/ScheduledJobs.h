#pragma once

namespace receipt_scanner::jobs {

// Every SCHEDULE_TICK_SECONDS (default 60), and once at startup: creates the receipts of recurring
// transactions that have come due, and sends the weekly digests that are due. Both do nothing when
// nothing is due, so a short interval is cheap. Call once, after drogon::app().run() has started
// the loop (i.e. from a beginning advice).
void startScheduledJobs();

} // namespace receipt_scanner::jobs
