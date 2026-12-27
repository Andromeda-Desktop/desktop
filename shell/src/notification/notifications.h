#pragma once

#include "dbus/service_notice.h"
#include "notification/notification_manager.h"

#include <optional>
#include <string>
#include <utility>

namespace notify {

  inline NotificationManager*& instancePtr() {
    static NotificationManager* ptr = nullptr;
    return ptr;
  }

  inline void setInstance(NotificationManager* manager) {
    instancePtr() = manager;
    service_notice::setSink(
        manager == nullptr
            ? service_notice::Sink{}
            : [manager](
                  service_notice::Level level, std::string app, std::string title, std::string body, NoticeTarget target
              ) {
                manager->addInternal(
                    {.appName = std::move(app),
                     .summary = std::move(title),
                     .body = std::move(body),
                     .target = std::move(target),
                     .urgency = level == service_notice::Level::Error ? Urgency::Critical : Urgency::Normal}
                );
              }
    );
  }

  inline NotificationManager* instance() { return instancePtr(); }

  inline void error(std::string app, std::string title, std::string body, NoticeTarget target) {
    if (auto* m = instancePtr()) {
      m->addInternal(
          {.appName = std::move(app),
           .summary = std::move(title),
           .body = std::move(body),
           .target = std::move(target),
           .urgency = Urgency::Critical}
      );
    }
  }

  // `icon`: a file or an icon name; none shows the bell.
  inline void info(
      std::string app, std::string title, std::string body, NoticeTarget target,
      std::optional<std::string> icon = std::nullopt
  ) {
    if (auto* m = instancePtr()) {
      m->addInternal(
          {.appName = std::move(app),
           .summary = std::move(title),
           .body = std::move(body),
           .target = std::move(target),
           .icon = std::move(icon)}
      );
    }
  }

} // namespace notify
