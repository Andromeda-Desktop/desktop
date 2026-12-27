#include "compositors/settings_writes.h"

#include "compositors/settings_control.h"
#include "config/change_journal.h"
#include "config/config_service.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cstdint>
#include <format>
#include <ranges>
#include <type_traits>
#include <variant>

namespace settings {

  std::string compositorSettingText(const ConfigOverrideValue& value) {
    return std::visit(
        []<typename T>(const T& v) -> std::string {
          if constexpr (std::is_same_v<T, bool>) {
            return v ? "true" : "false";
          } else if constexpr (std::is_same_v<T, std::int64_t> || std::is_same_v<T, double>) {
            return std::format("{}", v);
          } else if constexpr (std::is_same_v<T, std::string>) {
            return v;
          } else {
            return {};
          }
        },
        value
    );
  }

  std::optional<std::string> compositorSettingKey(const std::vector<std::string>& path) {
    if (path.size() < 2 || path.front() != ConfigService::kCompositorRoot) {
      return std::nullopt;
    }
    return StringUtils::join(std::vector<std::string>(path.begin() + 1, path.end()), ".");
  }

  std::vector<std::string> compositorSettingPath(std::string_view key) {
    std::vector<std::string> path{std::string(ConfigService::kCompositorRoot)};
    for (const auto part : std::views::split(key, '.')) {
      path.emplace_back(std::string_view(part));
    }
    return path;
  }

  void commitCompositorWrites(
      SettingsControl& compositor, ConfigService& config,
      const std::vector<std::pair<std::string, std::string>>& writes
  ) {
    using namespace andromeda::config;
    std::vector<SettingChange> changes;
    for (const auto& [key, value] : writes) {
      std::vector<std::string> path{std::string(ConfigService::kCompositorRoot), key};
      const auto held = std::ranges::find(changes, path, &SettingChange::path);
      if (held != changes.end()) {
        held->after = value.empty() ? std::string{} : storedText(value);
        continue;
      }
      changes.push_back({
          .path = std::move(path),
          .before = compositor.customized(key) ? storedText(compositor.value(key)) : std::string{},
          .after = value.empty() ? std::string{} : storedText(value),
      });
    }
    config.noteChanges(std::move(changes));
    compositor.commitBatch([&] {
      for (const auto& [key, value] : writes) {
        compositor.set(key, value);
      }
    });
  }

} // namespace settings
