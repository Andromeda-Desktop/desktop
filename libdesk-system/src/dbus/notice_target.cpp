#include "dbus/notice_target.h"

#include <nlohmann/json.hpp>
#include <string_view>

namespace notice_target {

  namespace {
    constexpr std::string_view kFile = "file";
    constexpr std::string_view kInFolder = "in-folder";
    constexpr std::string_view kSettingsPage = "settings-page";
    constexpr std::string_view kApp = "app";
    constexpr std::string_view kLink = "link";
    constexpr std::string_view kNothing = "nothing";

    template <typename... Handlers> struct Overloaded : Handlers... {
      using Handlers::operator()...;
    };

    nlohmann::json entry(std::string_view kind, const std::string& value) {
      return {{"kind", kind}, {"value", value}};
    }
  } // namespace

  nlohmann::json toJson(const NoticeTarget& target) {
    return std::visit(
        Overloaded{
            [](const NoticeTarget::File& file) { return entry(kFile, file.path); },
            [](const NoticeTarget::InFolder& item) { return entry(kInFolder, item.path); },
            [](const NoticeTarget::SettingsPage& page) { return entry(kSettingsPage, page.page); },
            [](const NoticeTarget::App& app) { return entry(kApp, app.desktopId); },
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
    std::string value = text("value");
    if (value.empty()) {
      return NoticeTarget::Nothing{};
    }
    if (kind == kFile) {
      return NoticeTarget::File{std::move(value)};
    }
    if (kind == kInFolder) {
      return NoticeTarget::InFolder{std::move(value)};
    }
    if (kind == kSettingsPage) {
      return NoticeTarget::SettingsPage{std::move(value)};
    }
    if (kind == kApp) {
      return NoticeTarget::App{std::move(value)};
    }
    if (kind == kLink) {
      return NoticeTarget::Link{std::move(value)};
    }
    return NoticeTarget::Nothing{};
  }

} // namespace notice_target
