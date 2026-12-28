#include "Notifier.h"

namespace receipt_scanner::notify {

Notifier &notifier() {
  static NoopNotifier instance;
  return instance;
}

} // namespace receipt_scanner::notify
