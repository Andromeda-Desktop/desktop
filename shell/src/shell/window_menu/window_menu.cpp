#include "shell/window_menu/window_menu.h"

#include "app_catalog/app_identity.h"
#include "app_catalog/desktop_entry.h"
#include "cli/schema_msg.h"
#include "compositors/andromeda/andromeda_runtime.h"
#include "compositors/compositor_platform.h"
#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "config/shadow_settings.h"
#include "core/deferred_call.h"
#include "i18n/i18n.h"
#include "ipc/ipc_arg_parse.h"
#include "ipc/ipc_service.h"
#include "render/render_context.h"
#include "render/scene/node.h"
#include "shell/panel/panel_manager.h"
#include "system/window_rules_service.h"
#include "tokens/menu.h"
#include "ui/controls/context_menu.h"
#include "ui/style.h"
#include "wayland/layer_surface.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <charconv>
#include <optional>
#include <utility>

namespace {

  using shell::window_menu::Always;

  enum Action : std::int32_t {
    Minimize = 1,
    Maximize,
    Fullscreen,
    OnTop,
    MoveTo,
    AlwaysMenu,
    Close,
    MoreRules,
    // Rows of the two submenus: the workspace's place in workspacesForWindow, and an Always.
    kAlwaysBase = 50,
    kWorkspaceBase = 100,
  };

  std::optional<std::int32_t> number(std::string_view text) {
    std::int32_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return error == std::errc{} && end == text.data() + text.size() ? std::optional(value) : std::nullopt;
  }

  std::string workspaceLabel(const WindowWorkspace& place, bool severalOutputs) {
    std::string name =
        place.name.empty() ? i18n::tr("window-menu.workspace", "index", std::to_string(place.position)) : place.name;
    return severalOutputs ? i18n::tr("window-menu.workspace-on", "workspace", name, "display", place.output) : name;
  }

  ContextMenuControlEntry check(std::int32_t id, std::string label, bool on, bool enabled = true) {
    return {.id = id, .label = std::move(label), .enabled = enabled, .checkmark = true, .toggleState = on ? 1 : 0};
  }

} // namespace

WindowMenu::WindowMenu() = default;

WindowMenu::~WindowMenu() {
  // The popup closes in its destructor and goes before the surface it hangs from.
  if (m_menu != nullptr) {
    m_menu->setOnDismissed({});
  }
  m_menu.reset();
}

void WindowMenu::initialize(CompositorPlatform& platform, ConfigService* config, RenderContext* renderContext) {
  m_platform = &platform;
  m_config = config;
  m_renderContext = renderContext;
}

void WindowMenu::registerIpc(IpcService& ipc) {
  ipc.bind(noctalia::cli::msg::windowMenu, [this](const std::string& args) -> std::string {
    const std::vector<std::string> words = noctalia::ipc::splitWords(args);
    const auto x = words.size() == 4 ? number(words[2]) : std::nullopt;
    const auto y = words.size() == 4 ? number(words[3]) : std::nullopt;
    if (!x || !y) {
      return "error: window-menu <window-id> <output> <x> <y>\n";
    }
    return show(words[0], words[1], *x, *y) ? "ok\n" : "error: no such window or output\n";
  });
}

bool WindowMenu::show(const std::string& windowId, std::string_view output, std::int32_t x, std::int32_t y) {
  close();
  if (m_platform == nullptr || m_renderContext == nullptr || !m_platform->menuWindow(windowId)) {
    return false;
  }
  const auto& outputs = m_platform->outputs();
  const auto place = std::ranges::find(outputs, output, &WaylandOutput::connectorName);
  if (place == outputs.end() || place->output == nullptr) {
    return false;
  }
  if (PanelManager::instance().isOpen()) {
    PanelManager::instance().closePanel();
  }
  m_windowId = windowId;
  m_output = place->output;
  m_anchor = std::make_unique<LayerSurface>(
      m_platform->wayland(),
      LayerSurfaceConfig{
          .nameSpace = "andromeda-window-menu",
          .layer = LayerShellLayer::Overlay,
          .anchor = LayerShellAnchor::Top | LayerShellAnchor::Left,
          .width = 1,
          .height = 1,
          .exclusiveZone = -1,
          .marginTop = std::max(0, y),
          .marginLeft = std::max(0, x),
      }
  );
  m_anchorScene = std::make_unique<Node>();
  m_anchorScene->setSize(1.0F, 1.0F);
  m_anchor->setClickThrough(true);
  m_anchor->setClosedCallback([this] { close(); });
  m_anchor->callOnNextPresent([this] {
    // Opening a popup dispatches Wayland events, which must not happen inside the frame that maps its parent.
    DeferredCall::callLaterIfAlive(m_alive, [this] {
      if (m_anchor != nullptr && (m_menu == nullptr || !m_menu->isOpen())) {
        openPopup();
      }
    });
  });
  if (!m_anchor->initialize(m_output)) {
    m_anchor.reset();
    return false;
  }
  m_anchor->setRenderContext(m_renderContext);
  m_anchor->setSceneRoot(m_anchorScene.get());
  m_anchor->requestRedraw();
  return true;
}

void WindowMenu::close() {
  if (m_menu != nullptr && m_menu->isOpen()) {
    m_menu->close();
  }
  m_anchor.reset();
  m_anchorScene.reset();
}

bool WindowMenu::onPointerEvent(const PointerEvent& event) {
  if (m_menu == nullptr || !m_menu->isOpen()) {
    return false;
  }
  const bool consumed = m_menu->onPointerEvent(event);
  if (!consumed && event.type == PointerEvent::Type::Button && event.pressed) {
    close();
    return true;
  }
  return consumed;
}

shell::window_menu::WindowNow WindowMenu::windowNow() const {
  shell::window_menu::WindowNow now;
  const auto window = m_platform->menuWindow(m_windowId);
  if (!window) {
    return now;
  }
  const auto places = m_platform->workspacesForWindow(m_windowId);
  if (const auto it = std::ranges::find(places, true, &WindowWorkspace::current); it != places.end()) {
    now.workspace = static_cast<std::int32_t>(it->position);
    now.workspaceName = it->name;
    if (m_platform->outputs().size() > 1) {
      now.output = it->output;
    }
    now.width = window->width;
    now.height = window->height;
    now.x = window->x;
    now.y = window->y;
    // A rule counts from the space between the bar and the dock, not from the edge of the display.
    if (const auto outputs = m_platform->andromedaRuntime().commandResult("outputs"); outputs && outputs->is_array()) {
      for (const auto& output : *outputs) {
        const auto area = output.find("usable_area");
        if (output.value("name", std::string{}) == it->output && area != output.end() && area->is_object()) {
          now.x -= area->value("x", 0);
          now.y -= area->value("y", 0);
        }
      }
    }
  }
  return now;
}

std::vector<ContextMenuControlEntry> WindowMenu::entries() const {
  const auto window = m_platform->menuWindow(m_windowId);
  if (!window) {
    return {};
  }
  const auto places = m_platform->workspacesForWindow(m_windowId);
  const bool severalOutputs = std::ranges::any_of(places, [&places](const WindowWorkspace& place) {
    return place.output != places.front().output;
  });

  ContextMenuControlEntry moveTo{
      .id = MoveTo, .label = i18n::tr("window-menu.move-to"), .enabled = places.size() > 1, .hasSubmenu = true
  };
  std::string here;
  for (std::size_t i = 0; i < places.size(); ++i) {
    const std::string label = workspaceLabel(places[i], severalOutputs);
    if (places[i].current) {
      here = label;
    }
    moveTo.children.push_back(check(kWorkspaceBase + static_cast<std::int32_t>(i), label, places[i].current));
  }

  const bool maximized = window->maximized || window->maximizedToEdges;
  std::vector<ContextMenuControlEntry> rows{
      {.id = Minimize,
       .label = i18n::tr("window-menu.minimize"),
       .enabled = window->minimizeState && window->minimizeState->minimizable},
      {.id = Maximize, .label = i18n::tr(maximized ? "window-menu.restore" : "window-menu.maximize")},
      {.id = Fullscreen,
       .label = i18n::tr(window->fullscreen ? "window-menu.leave-full-screen" : "window-menu.full-screen")},
      {.separator = true},
      check(OnTop, i18n::tr("window-menu.keep-on-top"), window->pinned, !window->fullscreen),
      std::move(moveTo),
  };

  if (m_rules != nullptr && m_rules->ready() && !window->appId.empty()) {
    const auto entry = app_identity::findDesktopEntry(window->appId, windowDesktopEntries());
    const WindowRuleSettings settings = m_rules->own(window->appId);
    const auto now = windowNow();
    const auto row = [&](Always what, std::string label) {
      return check(
          kAlwaysBase + static_cast<std::int32_t>(what), std::move(label),
          shell::window_menu::chosen(settings, what, now)
      );
    };
    ContextMenuControlEntry always{
        .id = AlwaysMenu,
        .label = i18n::tr(
            "window-menu.always-for", "app", entry.has_value() && !entry->name.empty() ? entry->name : window->appId
        ),
        .hasSubmenu = true,
    };
    if (!here.empty()) {
      always.children.push_back(row(Always::Workspace, i18n::tr("window-menu.always.workspace", "workspace", here)));
    }
    // A tiled window has the size and place its layout gives it.
    if (window->floating) {
      always.children.push_back(row(Always::Size, i18n::tr("window-menu.always.size")));
      always.children.push_back(row(Always::Place, i18n::tr("window-menu.always.place")));
    }
    always.children.push_back(row(Always::Float, i18n::tr("window-menu.always.float")));
    always.children.push_back(row(Always::OnTop, i18n::tr("window-menu.always.on-top")));
    if (m_openRule) {
      always.children.push_back({.separator = true});
      always.children.push_back({.id = MoreRules, .label = i18n::tr("window-menu.always.more")});
    }
    rows.push_back(std::move(always));
  }
  rows.push_back({.separator = true});
  rows.push_back({.id = Close, .label = i18n::tr("window-menu.close")});
  return rows;
}

void WindowMenu::openPopup() {
  std::vector<ContextMenuControlEntry> rows = entries();
  if (rows.empty()) {
    close();
    return;
  }
  if (m_menu == nullptr) {
    m_menu = std::make_unique<ContextMenuPopup>(m_platform->wayland(), *m_renderContext);
    m_menu->setOnActivate([this](const ContextMenuControlEntry& entry) { activate(entry.id); });
    m_menu->setOnDismissed([this] {
      // After the popup itself is gone: its parent goes last.
      DeferredCall::callLaterIfAlive(m_alive, [this] {
        if (m_menu != nullptr && !m_menu->isOpen()) {
          close();
        }
      });
    });
  }
  float scale = 1.0F;
  if (m_config != nullptr) {
    m_menu->setShadowConfig(shadowSettings(m_config->config()));
    scale = std::max(0.1F, accessibilitySettings(m_config->config()).uiScale);
  }
  m_menu->open({
      .entries = std::move(rows),
      .minMenuWidth = Tokens::componentMenuFixedWidth * scale,
      .maxMenuWidth = Tokens::componentMenuMaxWidth * scale,
      .contentScale = scale,
      .maxVisible = 32,
      .anchor = {.x = 0, .y = 0, .width = 1, .height = 1},
      .parent = {.surface = m_anchor.get(), .output = m_platform->wayland().outputId(m_output)},
      .placement = ContextMenuPopup::pointerPlacement(),
  });
  if (!m_menu->isOpen()) {
    close();
  }
}

void WindowMenu::activate(std::int32_t id) {
  const auto window = m_platform->menuWindow(m_windowId);
  if (!window) {
    return;
  }
  auto& runtime = m_platform->andromedaRuntime();
  // The menu holds the keyboard, so an action on the focused window names its window first.
  const auto onWindow = [&](std::string_view action) {
    (void)runtime.requestAction("window-focus:" + m_windowId);
    (void)runtime.requestAction(action);
  };
  switch (id) {
  case Minimize:
    (void)runtime.requestAction("window-minimize:" + m_windowId);
    return;
  case Maximize:
    onWindow(window->maximizedToEdges ? "window-toggle-maximize-to-edges" : "window-toggle-maximize");
    return;
  case Fullscreen:
    onWindow("window-toggle-fullscreen");
    return;
  case OnTop:
    onWindow("window-toggle-pinned");
    return;
  case MoreRules:
    m_openRule(window->appId);
    return;
  case Close:
    (void)runtime.requestAction("window-close:" + m_windowId);
    return;
  default:
    break;
  }
  if (id >= kWorkspaceBase) {
    const auto places = m_platform->workspacesForWindow(m_windowId);
    if (const auto index = static_cast<std::size_t>(id - kWorkspaceBase); index < places.size()) {
      (void)m_platform->moveWindowToWorkspace(m_windowId, places[index]);
    }
  } else if (id >= kAlwaysBase && m_rules != nullptr) {
    m_rules->set(
        window->appId,
        shell::window_menu::toggled(m_rules->own(window->appId), static_cast<Always>(id - kAlwaysBase), windowNow())
    );
  }
}
