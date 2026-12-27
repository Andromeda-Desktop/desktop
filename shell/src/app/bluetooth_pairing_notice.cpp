#include "app/bluetooth_pairing_notice.h"

#include "i18n/i18n.h"
#include "notification/notification_manager.h"

#include <utility>

namespace {

  // BlueZ gives up on a question after a minute.
  constexpr std::int32_t kTimeoutMs = 60'000;

} // namespace

BluetoothPairingNotice::BluetoothPairingNotice(NotificationManager& notifications, Hooks hooks)
    : m_notifications(notifications), m_hooks(std::move(hooks)) {
  m_notifications.addInternalActionCallback(
      [this](std::uint32_t id, const std::string& action, const std::string& /*token*/, const std::string& /*sender*/) {
        if (id != 0 && id == m_notification && (action == "default" || action == "show")) {
          m_hooks.openPage();
        }
      }
  );
}

void BluetoothPairingNotice::show(const BluetoothPairingRequest& request, const std::string& device, bool startedHere) {
  // A shown passkey is reported again at every digit; a page taking or leaving the question asks anew.
  if (request.id == m_request && request.heldByPage == m_heldByPage) {
    return;
  }
  m_request = request.id;
  m_heldByPage = request.heldByPage;
  if (const std::uint32_t old = std::exchange(m_notification, 0); old != 0) {
    m_notifications.close(old);
  }
  if (request.kind == BluetoothPairingKind::None || request.heldByPage || m_hooks.pageShown()) {
    return;
  }
  if (startedHere && m_hooks.pageMayOpen()) {
    m_hooks.openPage();
    return;
  }
  NotificationRequest notification;
  notification.appName = i18n::tr("notifications.internal.bluetooth");
  notification.summary = i18n::tr("control-center.bluetooth.pair-title", "device", device);
  notification.origin = NotificationOrigin::Internal;
  notification.icon = std::string("andromeda-glyph:bluetooth");
  notification.timeout = kTimeoutMs;
  const std::string label = i18n::tr("notifications.internal.activity-show");
  notification.actions = {"default", label, "show", label};
  m_notification = m_notifications.addOrReplace(std::move(notification));
}
