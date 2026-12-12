#include "shell/bar/widgets/dbus_menu_client.h"

#include "core/log.h"
#include "dbus/reply_log.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <map>
#include <optional>
#include <utility>
#include <sdbus-c++/sdbus-c++.h>

namespace {
  constexpr Logger kLog("app-menu");
  constexpr auto kInterface = "com.canonical.dbusmenu";
  constexpr auto kTimeout = std::chrono::milliseconds(2000);

  using Layout = sdbus::Struct<std::int32_t, std::map<std::string, sdbus::Variant>, std::vector<sdbus::Variant>>;
  using PropertiesUpdate = std::vector<sdbus::Struct<std::int32_t, std::map<std::string, sdbus::Variant>>>;
  using PropertiesRemoved = std::vector<sdbus::Struct<std::int32_t, std::vector<std::string>>>;

  template <typename T> std::optional<T> get(const std::map<std::string, sdbus::Variant>& props, const char* key) {
    const auto it = props.find(key);
    if (it == props.end() || !it->second.containsValueOfType<T>()) {
      return std::nullopt;
    }
    return it->second.get<T>();
  }

  // "_File" -> "File", "__" -> "_" (mnemonics show only after F10, board A5).
  std::string stripMnemonic(const std::string& label) {
    std::string out;
    out.reserve(label.size());
    for (std::size_t i = 0; i < label.size(); ++i) {
      if (label[i] == '_' && i + 1 < label.size()) {
        out += label[++i] == '_' ? '_' : label[i];
        continue;
      }
      out += label[i];
    }
    return out;
  }

  // dbusmenu "shortcut" is aas: [["Control", "Shift", "z"]] -> "Ctrl+Shift+Z".
  std::string shortcutText(const std::vector<std::vector<std::string>>& chords) {
    if (chords.empty()) {
      return {};
    }
    std::string out;
    for (const std::string& key : chords.front()) {
      std::string name = key == "Control" ? "Ctrl" : key == "Super" ? "Super" : key;
      if (name.size() == 1) {
        name[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
      }
      out += (out.empty() ? "" : "+") + name;
    }
    return out;
  }

  DbusMenuNode decode(const Layout& layout) {
    const auto& props = std::get<1>(layout);
    DbusMenuNode node;
    node.id = std::get<0>(layout);
    node.label = stripMnemonic(get<std::string>(props, "label").value_or(""));
    node.submenu = get<std::string>(props, "children-display").value_or("") == "submenu";
    node.enabled = get<bool>(props, "enabled").value_or(true);
    node.visible = get<bool>(props, "visible").value_or(true);
    node.separator = get<std::string>(props, "type").value_or("") == "separator";
    const std::string toggle = get<std::string>(props, "toggle-type").value_or("");
    node.checkmark = toggle == "checkmark";
    node.radio = toggle == "radio";
    node.toggleState = get<std::int32_t>(props, "toggle-state").value_or(-1);
    using Shortcuts = std::vector<std::vector<std::string>>;
    node.shortcut = shortcutText(get<Shortcuts>(props, "shortcut").value_or(Shortcuts{}));
    for (const sdbus::Variant& child : std::get<2>(layout)) {
      if (child.containsValueOfType<Layout>()) {
        node.children.push_back(decode(child.get<Layout>()));
      }
    }
    return node;
  }
} // namespace

DbusMenuClient::DbusMenuClient(
    sdbus::IConnection& bus, std::string service, std::string path, std::function<void()> onChanged, Depth depth
)
    : m_service(std::move(service)), m_path(std::move(path)), m_onChanged(std::move(onChanged)),
      m_depth(depth) {
  try {
    m_proxy = sdbus::createProxy(bus, sdbus::ServiceName{m_service}, sdbus::ObjectPath{m_path});
    m_proxy->uponSignal("LayoutUpdated").onInterface(kInterface).call([this](std::uint32_t, std::int32_t parent) {
      if (!m_loaded || m_depth == Depth::Tree || parent == 0) {
        load();
      }
    });
    m_proxy->uponSignal("ItemsPropertiesUpdated")
        .onInterface(kInterface)
        .call([this](const PropertiesUpdate& updates, const PropertiesRemoved& removed) {
          // Lazy submenus advertise individual track changes while opening; only the launcher caches those rows.
          const auto atRoot = [this](const auto& entry) {
            const auto id = std::get<0>(entry);
            return id == 0 || std::ranges::find(m_root.children, id, &DbusMenuNode::id) != m_root.children.end();
          };
          if (!m_loaded || m_depth == Depth::Tree || std::ranges::any_of(updates, atRoot)
              || std::ranges::any_of(removed, atRoot)) {
            load();
          }
        });
  } catch (const sdbus::Error& e) {
    kLog.debug("no menu proxy for {} {}: {}", m_service, m_path, e.what());
    m_proxy.reset();
    return;
  }
  load();
}

DbusMenuClient::~DbusMenuClient() { *m_alive = false; }

void DbusMenuClient::retryLoad() {
  if (m_proxy != nullptr && !m_loading && !m_loaded) {
    load();
  }
}

void DbusMenuClient::load() {
  if (m_loading) {
    m_invalidated = true;
    return;
  }
  m_loading = true;
  getLayout(0, [this](std::optional<DbusMenuNode> root) {
    m_loading = false;
    const bool refresh = std::exchange(m_invalidated, false);
    if (refresh) {
      load();
    }
    if (root && (!refresh || !m_loaded)) {
      m_root = std::move(*root);
      m_loaded = true;
      if (m_onChanged) {
        m_onChanged();
      }
    }
  });
}

void DbusMenuClient::getLayout(std::int32_t id, LayoutReply reply, Attempt attempt) {
  try {
    m_proxy->callMethodAsync("GetLayout")
        .onInterface(kInterface)
        .withTimeout(attempt == Attempt::Retry ? std::chrono::milliseconds(std::chrono::seconds(25)) : kTimeout)
        .withArguments(id, static_cast<std::int32_t>(m_depth), std::vector<std::string>{})
        .uponReplyInvoke([this, alive = std::weak_ptr<bool>(m_alive), id, reply, attempt](
                             std::optional<sdbus::Error> error, std::uint32_t /*revision*/, Layout layout
                         ) {
          if (alive.expired()) {
            return;
          }
          if (error.has_value()) {
            kLog.debug("GetLayout {} failed: {}", m_service, error->what());
            if (attempt == Attempt::First && error->getName() == "org.freedesktop.DBus.Error.NoReply") {
              getLayout(id, reply, Attempt::Retry);
              return;
            }
            reply(std::nullopt);
            return;
          }
          reply(decode(layout));
        });
  } catch (const sdbus::Error& e) {
    kLog.debug("GetLayout {} failed: {}", m_service, e.what());
    reply(std::nullopt);
  }
}

void DbusMenuClient::event(std::int32_t id, const char* name) {
  if (m_proxy == nullptr) {
    return;
  }
  const auto now = static_cast<std::uint32_t>(
      std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count()
  );
  try {
    m_proxy->callMethodAsync("Event")
        .onInterface(kInterface)
        .withTimeout(kTimeout)
        .withArguments(id, std::string(name), sdbus::Variant{std::int32_t{0}}, now)
        .uponReplyInvoke(logReply(kLog, "Event", ReplyFailure::Debug));
  } catch (const sdbus::Error& e) {
    kLog.debug("Event {} on {} failed: {}", name, m_service, e.what());
  }
}

void DbusMenuClient::prepare(const DbusMenuNode& menu, Ready ready) {
  const auto id = menu.id;
  event(id, "opened");
  if (m_proxy == nullptr) {
    ready(menu);
    return;
  }
  try {
    m_proxy->callMethodAsync("AboutToShow")
        .onInterface(kInterface)
        .withTimeout(kTimeout)
        .withArguments(id)
        .uponReplyInvoke([this, alive = std::weak_ptr<bool>(m_alive), id, ready](std::optional<sdbus::Error>, bool) {
          if (alive.expired()) {
            return;
          }
          // Qt reports false even when aboutToShow replaces the entire submenu.
          getLayout(
              id, [ready](std::optional<DbusMenuNode> node) { ready(node ? *node : DbusMenuNode{}); }, Attempt::Once
          );
        });
  } catch (const sdbus::Error& e) {
    kLog.debug("AboutToShow on {} failed: {}", m_service, e.what());
    ready(menu);
  }
}

void DbusMenuClient::closed(std::int32_t id) { event(id, "closed"); }

void DbusMenuClient::activate(std::int32_t id) { event(id, "clicked"); }
