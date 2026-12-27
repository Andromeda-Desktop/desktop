#include "dbus/notice_target.h"

#include <algorithm>
#include <nlohmann/json.hpp>
#include <string_view>

namespace notice_target {

  namespace {
    constexpr std::string_view kFile = "file";
    constexpr std::string_view kInFolder = "in-folder";
    constexpr std::string_view kSettingsPage = "settings-page";
    constexpr std::string_view kApp = "app";
    constexpr std::string_view kAppAction = "app-action";
    constexpr std::string_view kActivity = "activity";
    constexpr std::string_view kNotificationPanel = "notification-panel";
    constexpr std::string_view kLink = "link";
    constexpr std::string_view kNothing = "nothing";

    template <typename... Handlers> struct Overloaded : Handlers... {
      using Handlers::operator()...;
    };

    nlohmann::json entry(std::string_view kind, const std::string& value) {
      return {{"kind", kind}, {"value", value}};
    }

    // Empty unless the key holds an array of strings.
    std::vector<std::string> strings(const nlohmann::json& json, const char* key) {
      const auto it = json.find(key);
      if (it == json.end() || !it->is_array()
          || !std::ranges::all_of(*it, [](const nlohmann::json& item) { return item.is_string(); })) {
        return {};
      }
      return it->get<std::vector<std::string>>();
    }
  } // namespace

  nlohmann::json toJson(const NoticeTarget& target) {
    return std::visit(
        Overloaded{
            [](const NoticeTarget::File& file) { return entry(kFile, file.path); },
            [](const NoticeTarget::InFolder& items) {
              return nlohmann::json{{"kind", kInFolder}, {"value", items.paths}};
            },
            [](const NoticeTarget::SettingsPage& page) { return entry(kSettingsPage, page.page); },
            [](const NoticeTarget::App& app) { return entry(kApp, app.desktopId); },
            [](const NoticeTarget::AppAction& app) {
              return nlohmann::json{
                  {"kind", kAppAction}, {"value", app.desktopId}, {"action", app.action}, {"arguments", app.arguments}
              };
            },
            [](const NoticeTarget::Activity& activity) { return entry(kActivity, activity.row); },
            [](const NoticeTarget::NotificationPanel&) { return nlohmann::json{{"kind", kNotificationPanel}}; },
            [](const NoticeTarget::Link& link) { return entry(kLink, link.url); },
            [](const NoticeTarget::Nothing&) { return nlohmann::json{{"kind", kNothing}}; },
        },
        target.kind()
    );
  }

  NoticeTarget fromJson(const nlohmann::json& json) {
    if (!json.is_object()) {
      return NoticeTarget::Nothing{};
    }
    const auto text = [&json](const char* key) {
      const auto it = json.find(key);
      return it != json.end() && it->is_string() ? it->get<std::string>() : std::string();
    };
    const std::string kind = text("kind");
    if (kind == kNotificationPanel) {
      return NoticeTarget::NotificationPanel{};
    }
    if (kind == kInFolder) {
      std::vector<std::string> paths = strings(json, "value");
      if (paths.empty() || std::ranges::any_of(paths, &std::string::empty)) {
        return NoticeTarget::Nothing{};
      }
      return NoticeTarget::InFolder{std::move(paths)};
    }
    std::string value = text("value");
    if (value.empty()) {
      return NoticeTarget::Nothing{};
    }
    if (kind == kFile) {
      return NoticeTarget::File{std::move(value)};
    }
    if (kind == kSettingsPage) {
      return NoticeTarget::SettingsPage{std::move(value)};
    }
    if (kind == kApp) {
      return NoticeTarget::App{std::move(value)};
    }
    if (kind == kAppAction) {
      std::string action = text("action");
      if (action.empty()) {
        return NoticeTarget::Nothing{};
      }
      return NoticeTarget::AppAction{std::move(value), std::move(action), strings(json, "arguments")};
    }
    if (kind == kActivity) {
      return NoticeTarget::Activity{std::move(value)};
    }
    if (kind == kLink) {
      return NoticeTarget::Link{std::move(value)};
    }
    return NoticeTarget::Nothing{};
  }

} // namespace notice_target
