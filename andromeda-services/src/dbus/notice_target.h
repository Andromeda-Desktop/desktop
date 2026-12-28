#pragma once

#include <nlohmann/json_fwd.hpp>
#include <string>
#include <utility>
#include <variant>
#include <vector>

// What a tap on a message of the shell or an Andromeda service opens. It has no default: "nothing" is written out.
class NoticeTarget {
public:
  struct File {
    std::string path;
    bool operator==(const File&) const = default;
  };
  // The items at `paths`, selected in their folder.
  struct InFolder {
    std::vector<std::string> paths;
    bool operator==(const InFolder&) const = default;
  };
  struct SettingsPage {
    std::string page; // a page or part id of Settings
    bool operator==(const SettingsPage&) const = default;
  };
  struct App {
    std::string desktopId;
    bool operator==(const App&) const = default;
  };
  // An action of a D-Bus activatable app, such as opening one of its items.
  struct AppAction {
    std::string desktopId;
    std::string action;
    std::vector<std::string> arguments;
    bool operator==(const AppAction&) const = default;
  };
  // The Activity window, on one app's row.
  struct Activity {
    std::string row;
    bool operator==(const Activity&) const = default;
  };
  // The list of notifications itself: only for a message that sums up what arrived unseen.
  struct NotificationPanel {
    bool operator==(const NotificationPanel&) const = default;
  };
  struct Link {
    std::string url;
    bool operator==(const Link&) const = default;
  };
  struct Nothing {
    bool operator==(const Nothing&) const = default;
  };
  using Kind = std::variant<File, InFolder, SettingsPage, App, AppAction, Activity, NotificationPanel, Link, Nothing>;

  NoticeTarget(File file) : m_kind(std::move(file)) {}
  NoticeTarget(InFolder items) : m_kind(std::move(items)) {}
  NoticeTarget(SettingsPage page) : m_kind(std::move(page)) {}
  NoticeTarget(App app) : m_kind(std::move(app)) {}
  NoticeTarget(AppAction action) : m_kind(std::move(action)) {}
  NoticeTarget(Activity activity) : m_kind(std::move(activity)) {}
  NoticeTarget(NotificationPanel panel) : m_kind(panel) {}
  NoticeTarget(Link link) : m_kind(std::move(link)) {}
  NoticeTarget(Nothing nothing) : m_kind(nothing) {}

  [[nodiscard]] const Kind& kind() const noexcept { return m_kind; }
  [[nodiscard]] bool nothing() const noexcept { return std::holds_alternative<Nothing>(m_kind); }

  bool operator==(const NoticeTarget&) const = default;

private:
  Kind m_kind;
};

namespace notice_target {
  [[nodiscard]] nlohmann::json toJson(const NoticeTarget& target);
  // A kind this version does not know, or a damaged entry, is Nothing.
  [[nodiscard]] NoticeTarget fromJson(const nlohmann::json& json);
} // namespace notice_target
