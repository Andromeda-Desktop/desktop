// Every shell setting has a part in an exported setup, named by its exact path in protocol/settings-scopes.toml: a new
// setting cannot leave the computer, or be left out of an import, without a decision.

#include "cli/schema_msg.h"
#include "config/schema/config_schema.h"
#include "protocols/toml.h"
#include "shell/desktop/desktop_widget_settings_registry.h"
#include "shell/lockscreen/lockscreen_login_box.h"
#include "shell/settings/widget_settings_registry.h"

#include <map>
#include <print>
#include <set>
#include <string>
#include <string_view>

namespace {

  int g_failures = 0;

  void fail(std::string_view path, std::string_view problem) {
    std::println(stderr, "settings_scopes: {} {}", path, problem);
    ++g_failures;
  }

  std::map<std::string, std::string> listedParts(const toml::table& file) {
    const std::set<std::string_view> parts{"look",   "desktop", "desktop/action", "input", "input/action",
                                           "system", "machine", "command",        "never",  "derived"};
    std::map<std::string, std::string> partOf;
    const toml::table* shell = file["shell"].as_table();
    if (shell == nullptr) {
      fail("[shell]", "is missing");
      return partOf;
    }
    for (const auto& [part, paths] : *shell) {
      if (!parts.contains(part.str())) {
        fail(part.str(), "is not a part");
      }
      for (const toml::node& node : *paths.as_array()) {
        const std::string path = node.value<std::string>().value();
        if (!partOf.emplace(path, part.str()).second) {
          fail(path, "is listed twice");
        }
      }
    }
    return partOf;
  }

  std::set<std::string> declaredPaths() {
    const std::vector<std::string> schemaPaths = andromeda::config::schema::settingPaths();
    std::set<std::string> paths(schemaPaths.begin(), schemaPaths.end());
    paths.insert("widget.<name>.type");
    for (const settings::WidgetTypeSpec& type : settings::widgetTypeSpecs()) {
      for (const auto& field : settings::widgetSettingSchema(type.type)) {
        paths.insert("widget.<name>." + field.key);
      }
    }
    for (const desktop_settings::DesktopWidgetTypeSpec& type : desktop_settings::desktopWidgetTypeSpecs()) {
      for (const auto& field : desktop_settings::desktopWidgetSettingSchema(type.type)) {
        paths.insert("desktop_widgets.widget.<id>.settings." + field.key);
        paths.insert("lockscreen_widgets.widget.<id>.settings." + field.key);
      }
    }
    for (const auto& field : desktop_settings::desktopWidgetSettingSchema(lockscreen_login_box::kWidgetType)) {
      paths.insert("lockscreen_widgets.widget.<id>.settings." + field.key);
    }
    paths.insert("plugin_settings.<id>.<key>");
    return paths;
  }

  void checkMessages(const toml::table& file) {
    const toml::array* messages = file["action"]["message"].as_array();
    if (messages == nullptr) {
      fail("[action] message", "is missing");
      return;
    }
    for (const toml::node& node : *messages) {
      const std::string message = node.value<std::string>().value();
      if (noctalia::cli::findMsgCommand(message) == nullptr) {
        fail(message, "is listed but is no message of the shell");
      }
    }
  }

} // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::println(stderr, "usage: settings_scopes_test <settings-scopes.toml>");
    return 2;
  }
  const toml::table file = toml::parse_file(argv[1]);
  checkMessages(file);
  std::map<std::string, std::string> partOf = listedParts(file);
  for (const std::string& path : declaredPaths()) {
    if (partOf.erase(path) == 0) {
      fail(path, "has no part: add it to protocol/settings-scopes.toml");
    }
  }
  for (const auto& [path, part] : partOf) {
    fail(path, "is listed but is no setting");
  }
  return g_failures == 0 ? 0 : 1;
}
