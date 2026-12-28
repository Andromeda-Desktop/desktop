#include "system/window_rules_service.h"

#include "core/log.h"
#include "dbus/andromeda/session_activity_watch.h"
#include "dbus/session_bus.h"

#include <algorithm>
#include <map>
#include <sdbus-c++/sdbus-c++.h>
#include <utility>

namespace {

  constexpr Logger kLog("window-rules");
  constexpr auto kInterface = "org.andromeda.Compositor1.Apps";
  using VariantMap = std::map<std::string, sdbus::Variant>;
  using Row = sdbus::Struct<std::vector<std::string>, std::string, VariantMap, bool, bool, std::string, std::uint32_t>;

  template <typename T> std::optional<T> read(const VariantMap& map, const char* key) {
    const auto it = map.find(key);
    return it != map.end() && it->second.containsValueOfType<T>() ? std::optional(it->second.get<T>()) : std::nullopt;
  }

  WindowRuleSettings fromMap(const VariantMap& map) {
    WindowRuleSettings out;
    out.workspace = read<std::int32_t>(map, "workspace");
    out.workspaceName = read<std::string>(map, "workspace").value_or("");
    out.output = read<std::string>(map, "output").value_or("");
    out.floating = read<bool>(map, "floating");
    out.pinned = read<bool>(map, "pinned");
    out.fullscreen = read<bool>(map, "fullscreen");
    out.maximize = read<bool>(map, "maximize");
    out.width = read<std::int32_t>(map, "width");
    out.height = read<std::int32_t>(map, "height");
    if (const auto x = read<std::int32_t>(map, "x"), y = read<std::int32_t>(map, "y"); x && y) {
      out.position = {.x = *x, .y = *y, .anchor = read<std::string>(map, "anchor").value_or("center")};
    }
    out.opacity = read<double>(map, "opacity");
    out.game = read<bool>(map, "game");
    out.tearing = read<bool>(map, "tearing");
    out.showFps = read<bool>(map, "show_fps");
    return out;
  }

  VariantMap toMap(const WindowRuleSettings& settings) {
    VariantMap out;
    const auto put = [&out](const char* key, const auto& value) {
      if (value.has_value()) {
        out.emplace(key, sdbus::Variant(*value));
      }
    };
    if (!settings.workspaceName.empty()) {
      out.emplace("workspace", sdbus::Variant(settings.workspaceName));
    } else {
      put("workspace", settings.workspace);
    }
    if (!settings.output.empty()) {
      out.emplace("output", sdbus::Variant(settings.output));
    }
    put("floating", settings.floating);
    put("pinned", settings.pinned);
    put("fullscreen", settings.fullscreen);
    put("maximize", settings.maximize);
    put("width", settings.width);
    put("height", settings.height);
    if (settings.position) {
      out.emplace("x", sdbus::Variant(settings.position->x));
      out.emplace("y", sdbus::Variant(settings.position->y));
      out.emplace("anchor", sdbus::Variant(settings.position->anchor));
    }
    put("opacity", settings.opacity);
    put("game", settings.game);
    put("tearing", settings.tearing);
    put("show_fps", settings.showFps);
    return out;
  }

} // namespace

WindowRulesService::WindowRulesService(SessionBus& bus)
    : m_apps(sdbus::createProxy(
          bus.connection(), sdbus::ServiceName{compositorBusName()},
          sdbus::ObjectPath{"/org/andromeda/Compositor1/Apps"}
      )) {
  m_apps->uponSignal("WindowRulesChanged").onInterface(kInterface).call([this] { refresh(); });
  refresh();
}

WindowRulesService::~WindowRulesService() = default;

void WindowRulesService::refresh(std::function<void()> first) {
  m_apps->callMethodAsync("WindowRules")
      .onInterface(kInterface)
      .uponReplyInvoke(
          [this, alive = std::weak_ptr<int>(m_alive),
           first = std::move(first)](std::optional<sdbus::Error> error, const std::vector<Row>& rows) {
            if (alive.expired()) {
              return;
            }
            if (error.has_value()) {
              kLog.debug("the compositor lists no window rules: {}", error->getMessage());
              if (first) {
                first();
              }
              return;
            }
            std::vector<WindowRuleInfo> rules;
            rules.reserve(rows.size());
            for (const Row& row : rows) {
              rules.push_back({
                  .apps = row.get<0>(),
                  .pattern = row.get<1>(),
                  .settings = fromMap(row.get<2>()),
                  .conditional = row.get<3>(),
                  .more = row.get<4>(),
                  .file = row.get<5>(),
                  .line = static_cast<std::int32_t>(row.get<6>()),
              });
            }
            const bool changed = !std::exchange(m_ready, true) || rules != m_rules;
            m_rules = std::move(rules);
            if (first) {
              first();
            }
            if (changed) {
              notify();
            }
          }
      );
}

void WindowRulesService::notify() {
  // A listener may remove itself.
  for (const auto& [token, listener] : std::vector(m_listeners)) {
    listener();
  }
}

void WindowRulesService::settle(const std::string& appId, int asked) {
  // A later change for the app is still on its way otherwise.
  if (const auto it = m_pending.find(appId); it != m_pending.end() && it->second.asked == asked) {
    m_pending.erase(it);
  }
}

WindowRuleSettings WindowRulesService::own(const std::string& appId) const {
  if (const auto pending = m_pending.find(appId); pending != m_pending.end()) {
    return pending->second.settings;
  }
  const auto it = std::ranges::find_if(m_rules, [&appId](const WindowRuleInfo& rule) {
    return rule.file.empty() && rule.apps.size() == 1 && rule.apps.front() == appId;
  });
  return it != m_rules.end() ? it->settings : WindowRuleSettings{};
}

void WindowRulesService::set(
    const std::string& appId, const WindowRuleSettings& settings, std::function<void(std::string)> failed
) {
  const int asked = ++m_asked;
  m_pending.insert_or_assign(appId, Pending{settings, asked});
  m_apps->callMethodAsync("SetWindowRule")
      .onInterface(kInterface)
      .withArguments(appId, toMap(settings))
      .uponReplyInvoke([this, alive = std::weak_ptr<int>(m_alive), appId, asked,
                        failed = std::move(failed)](std::optional<sdbus::Error> error) {
        if (alive.expired()) {
          return;
        }
        if (!error.has_value()) {
          refresh([this, appId, asked] { settle(appId, asked); });
          return;
        }
        kLog.warn("could not set how {} opens: {}", appId, error->getMessage());
        settle(appId, asked);
        if (failed) {
          failed(error->getMessage());
        }
        notify();
      });
}

int WindowRulesService::addListener(Listener listener) {
  m_listeners.emplace_back(m_nextToken, std::move(listener));
  return m_nextToken++;
}

void WindowRulesService::removeListener(int token) {
  std::erase_if(m_listeners, [token](const auto& entry) { return entry.first == token; });
}
