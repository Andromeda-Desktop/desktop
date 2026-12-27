#include "dbus/service_notice.h"
#include "i18n/i18n.h"

namespace service_notice {

  namespace {
    Sink& sink() {
      static Sink instance;
      return instance;
    }
  } // namespace

  void setSink(Sink next) { sink() = std::move(next); }

  void post(Level level, std::string app, std::string title, std::string body, NoticeTarget target) {
    if (sink()) {
      sink()(level, std::move(app), std::move(title), std::move(body), std::move(target));
    }
  }

  std::string failureReason(std::string_view name, std::string fallback) {
    if (name == "org.freedesktop.DBus.Error.AccessDenied" || name == "org.freedesktop.NetworkManager.PermissionDenied"
        || name == "org.freedesktop.UDisks2.Error.NotAuthorized"
        || name == "org.freedesktop.UDisks2.Error.NotAuthorizedCanObtain"
        || name == "org.freedesktop.DBus.Error.InteractiveAuthorizationRequired") {
      return i18n::tr("notifications.internal.action-not-authorized");
    }
    if (name == "org.freedesktop.DBus.Error.NoReply" || name == "org.freedesktop.DBus.Error.Timeout") {
      return i18n::tr("notifications.internal.action-no-reply");
    }
    if (name == "org.freedesktop.DBus.Error.ServiceUnknown" || name == "org.freedesktop.DBus.Error.NameHasNoOwner"
        || name.starts_with("org.freedesktop.DBus.Error.Spawn.")) {
      return i18n::tr("notifications.internal.action-no-service");
    }
    if (name == "org.freedesktop.UDisks2.Error.DeviceBusy") {
      return i18n::tr("notifications.internal.drive-busy");
    }
    return fallback.empty() ? i18n::tr("notifications.internal.action-retry") : fallback;
  }

  void actionFailed(std::string app, std::string title, NoticeTarget target, std::string_view name) {
    if (!cancelled(name)) {
      error(std::move(app), std::move(title), failureReason(name), std::move(target));
    }
  }

} // namespace service_notice
