#include "dbus/preview/quick_look_client.h"
#include "../src/preview_service.h"

int main() {
  using namespace preview;
  static_assert(QuickLookClient::selectionStep(direction::Left) == -1);
  static_assert(QuickLookClient::selectionStep(direction::Up) == -1);
  static_assert(QuickLookClient::selectionStep(direction::Right) == 1);
  static_assert(QuickLookClient::selectionStep(direction::Down) == 1);
  static_assert(QuickLookClient::selectionStep(0) == 0);
  static_assert(QuickLookClient::selectionStep(1) == 0);
  static_assert(QuickLookClient::selectionStep(6) == 0);
  static_assert(QuickLookClient::selectionStep(-1) == 0);
}
