#include "app/bluetooth_pairing_notice.h"
#include "i18n/i18n_service.h"
#include "notification/notification_manager.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

// A pairing question that no open page shows is brought on screen: the page for a pairing the user started, a
// notification that opens the page for one from outside.
TEST_MAIN(bluetooth_pairing_notice) {
  i18n::Service::instance().init("en");
  NotificationManager notifications;
  bool shown = false;
  bool mayOpen = true;
  int opened = 0;
  BluetoothPairingNotice notice(
      notifications,
      {
          .pageShown = [&] { return shown; },
          .pageMayOpen = [&] { return mayOpen; },
          .openPage = [&] { ++opened; },
      }
  );
  std::uint64_t lastId = 0;
  const auto question = [&](BluetoothPairingKind kind) {
    return BluetoothPairingRequest{.id = ++lastId, .kind = kind, .devicePath = "/org/bluez/hci0/dev_a"};
  };
  const BluetoothPairingRequest none;

  // On the open page: nothing more to do.
  shown = true;
  notice.show(question(BluetoothPairingKind::Confirm), "Phone", true);
  TEST_CHECK(opened == 0 && notifications.all().empty());
  notice.show(none, "", false);
  shown = false;

  // Started here, such as from Settings: the page opens, once for all digits of a passkey.
  BluetoothPairingRequest keyboard = question(BluetoothPairingKind::DisplayPasskey);
  notice.show(keyboard, "Keyboard", true);
  TEST_CHECK(opened == 1 && notifications.all().empty());
  ++keyboard.entered;
  notice.show(keyboard, "Keyboard", true);
  TEST_CHECK(opened == 1);
  notice.show(none, "", false);

  // From outside: a notification with the device's name; its button opens the page.
  notice.show(question(BluetoothPairingKind::Authorize), "Stranger", false);
  TEST_CHECK(opened == 1 && notifications.all().size() == 1);
  TEST_CHECK(notifications.all().front().summary.contains("Stranger"));
  TEST_CHECK(notifications.invokeAction(notifications.all().front().id, "show"));
  TEST_CHECK(opened == 2);

  // The end of a question takes its notification away.
  notice.show(question(BluetoothPairingKind::Confirm), "Stranger", false);
  TEST_CHECK(notifications.all().size() == 1);
  notice.show(none, "", false);
  TEST_CHECK(notifications.all().empty());

  notice.show(none, "", false);

  // Settings holds it: nothing else asks. Left during pairing, the same question opens the panel; taken back, the
  // notification goes.
  BluetoothPairingRequest held = question(BluetoothPairingKind::Confirm);
  held.heldByPage = true;
  notice.show(held, "Phone", true);
  TEST_CHECK(opened == 2 && notifications.all().empty());
  held.heldByPage = false;
  notice.show(held, "Phone", true);
  TEST_CHECK(opened == 3 && notifications.all().empty());
  BluetoothPairingRequest incoming = question(BluetoothPairingKind::Authorize);
  notice.show(incoming, "Stranger", false);
  TEST_CHECK(notifications.all().size() == 1);
  incoming.heldByPage = true;
  notice.show(incoming, "Stranger", false);
  TEST_CHECK(opened == 3 && notifications.all().empty());
  notice.show(none, "", false);

  // An open panel or the lock screen is not replaced.
  mayOpen = false;
  notice.show(question(BluetoothPairingKind::Confirm), "Phone", true);
  TEST_CHECK(opened == 3 && notifications.all().size() == 1);
  return 0;
}
