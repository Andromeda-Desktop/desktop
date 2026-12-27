#pragma once

#include "dbus/notice_target.h"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>

// User-facing notices from andromeda-services services (a failed Bluetooth connect, a Wi-Fi auth error). The host
// routes them to its notification UI; without a sink they are dropped.
namespace service_notice {

  enum class Level : std::uint8_t { Info, Error };
  using Sink =
      std::function<void(Level level, std::string app, std::string title, std::string body, NoticeTarget target)>;

  void setSink(Sink sink);
  void post(Level level, std::string app, std::string title, std::string body, NoticeTarget target);

  [[nodiscard]] constexpr bool cancelled(std::string_view name) {
    return name == "org.freedesktop.PolicyKit1.Error.Cancelled"
        || name == "org.freedesktop.UDisks2.Error.NotAuthorizedDismissed"
        || name == "org.freedesktop.UDisks2.Error.Cancelled";
  }

  [[nodiscard]] std::string failureReason(std::string_view name, std::string fallback = {});
  void actionFailed(std::string app, std::string title, NoticeTarget target, std::string_view name = {});

  inline void info(std::string app, std::string title, std::string body, NoticeTarget target) {
    post(Level::Info, std::move(app), std::move(title), std::move(body), std::move(target));
  }
  inline void error(std::string app, std::string title, std::string body, NoticeTarget target) {
    post(Level::Error, std::move(app), std::move(title), std::move(body), std::move(target));
  }

} // namespace service_notice
