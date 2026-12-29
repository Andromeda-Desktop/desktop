#include "chrome/shell_notice.h"

#include "chrome/quit_confirm.h"
#include "core/color.h"
#include "core/log.h"
#include "core/render_device.h"
#include "core/session_state.h"
#include "model/model_events.h"
#include "output/screens.h"
#include "policy/policy_context.h"
#include "policy/server_requests.h"
#include "scene/border_rect.h"
#include "scene/text_buffer.h"
#include "settings/appearance_settings.h"
#include "settings/keybind_parse.h"
#include "settings/session_settings.h"
#include "wlr.h"

#include <algorithm>
#include <format>
#include <string>
#include <variant>
#include <wayland-server-core.h>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace andromeda {

  namespace {

    constexpr Logger kLog("shell-notice");

    // A shell that crashed once is back in two or three seconds, a slow first start takes longer.
    constexpr int kMissingMs = 10000;
    // One that ends sooner than this did not help: the notice stays through it.
    constexpr int kSettledMs = 3000;
    constexpr int kPadding = 20;
    constexpr int kBorderWidth = 2;
    constexpr int kMargin = 24;
    constexpr int kMaxWidth = 720;

    // The terminal picked in Settings (xdg-terminals.list), then Andromeda's own, then any known one.
    constexpr const char* kTerminal =
        "sh -c 'for t in xdg-terminal-exec andromeda-terminal foot kitty ghostty alacritty "
        "konsole gnome-terminal xterm; do command -v $t >/dev/null && exec $t; done'";

    enum class Role { None, Terminal, LogOut };

    Role shellCommandRole(std::string_view command) {
      if (command == "default-app-open terminal") {
        return Role::Terminal;
      }
      if (command == "panel-toggle control-center session"
          || command == "panel-toggle session"
          || command.starts_with("power-overlay")) {
        return Role::LogOut;
      }
      return Role::None;
    }

    Role bindRole(const Keybind& bind) {
      if (bind.action == KeybindAction::SessionQuit) {
        return Role::LogOut;
      }
      const auto* arg = std::get_if<SpawnArg>(&bind.payload);
      return bind.action == KeybindAction::Shell && arg != nullptr ? shellCommandRole(arg->command) : Role::None;
    }

    std::string_view modKeyName(bool nested) {
      if (!generalSettings().modKey) {
        return nested ? "Alt" : "Super";
      }
      switch (*generalSettings().modKey) {
      case ModifierKey::Super:
        return "Super";
      case ModifierKey::Alt:
        return "Alt";
      case ModifierKey::Control:
        return "Ctrl";
      case ModifierKey::Shift:
        return "Shift";
      }
      return "Super";
    }

    // The first keyboard shortcut for `role` as a person reads it; empty when the user removed them all.
    std::string shortcutFor(Role role, std::string_view modName) {
      for (const Keybind& bind : keybindSettings()) {
        if (bindRole(bind) != role || !bind.submap.empty() || bind.keysym == 0 || bind.keysym == XKB_KEY_XF86PowerOff) {
          continue;
        }
        std::string chord = formatChord(bind);
        if (bind.useMod && chord.starts_with("Mod+")) {
          chord.replace(0, 3, modName);
        }
        return chord;
      }
      return {};
    }

  } // namespace

  ShellNotice::ShellNotice(const PolicyContext& context, wlr_scene_tree* parent, bool nested)
      : m_context(context), m_parent(parent), m_nested(nested) {
    wl_event_loop* loop = wl_display_get_event_loop(context.model.device.display());
    m_missingTimer = wl_event_loop_add_timer(loop, onMissing, this);
    m_settledTimer = wl_event_loop_add_timer(loop, onSettled, this);
  }

  ShellNotice::~ShellNotice() {
    destroyTree();
    wl_event_source_remove(m_missingTimer);
    wl_event_source_remove(m_settledTimer);
  }

  void ShellNotice::shellMissing() {
    if (m_context.model.session.stopping() || m_context.requests.exitingSession()) {
      return;
    }
    m_bound = false;
    wl_event_source_timer_update(m_settledTimer, 0);
    if (m_due) {
      show();
    } else if (!m_counting) {
      m_counting = true;
      wl_event_source_timer_update(m_missingTimer, kMissingMs);
    }
  }

  void ShellNotice::shellBound() {
    m_bound = true;
    if (m_counting) {
      wl_event_source_timer_update(m_settledTimer, kSettledMs);
    }
  }

  void ShellNotice::show() {
    kLog.warn("the desktop shell is missing: saying so on the screen");
    render();
  }

  int ShellNotice::onMissing(void* data) {
    auto* self = static_cast<ShellNotice*>(data);
    self->m_due = true;
    if (!self->m_bound && !self->m_context.requests.exitingSession()) {
      self->show();
    }
    return 0;
  }

  int ShellNotice::onSettled(void* data) {
    auto* self = static_cast<ShellNotice*>(data);
    self->m_counting = false;
    self->m_due = false;
    wl_event_source_timer_update(self->m_missingTimer, 0);
    self->destroyTree();
    return 0;
  }

  bool ShellNotice::runWithoutShell(std::string_view command) {
    if (!visible() || m_bound || m_context.model.session.locked()) {
      return false;
    }
    switch (shellCommandRole(command)) {
    case Role::Terminal:
      m_context.model.ports.events->spawn(kTerminal, nullptr, true);
      return true;
    case Role::LogOut:
      if (QuitConfirm* confirm = m_context.parts.quitConfirm.get(); confirm != nullptr && !confirm->visible()) {
        confirm->show(QuitConfirm::Kind::SessionQuit);
      }
      return true;
    case Role::None:
      break;
    }
    return false;
  }

  void ShellNotice::relayout() {
    if (visible()) {
      render();
    }
  }

  void ShellNotice::destroyTree() {
    if (m_tree != nullptr) {
      m_shadow.reset();
      wlr_scene_node_destroy(&m_tree->node);
      m_tree = nullptr;
    }
  }

  void ShellNotice::render() {
    destroyTree();

    wlr_output* output = m_context.model.screens.preferred();
    double scale = 1.0;
    wlr_box outputBox{};
    if (output != nullptr) {
      scale = rasterScale(output);
      wlr_output_layout_get_box(m_context.model.screens.layout(), output, &outputBox);
    }
    const int maxTextWidth = outputBox.width > 0 ? std::clamp(outputBox.width - 80, 200, kMaxWidth) : kMaxWidth;

    const auto& colors = colorSettings();
    std::string markup = std::format(
        "<span weight='bold' foreground='{0}'>The desktop isn't running</span>\n"
        "<span foreground='{0}'>Andromeda keeps trying to open it. Your windows are still open.</span>",
        rgbaHex(colors.textPrimary)
    );
    std::string keys;
    const std::string_view modName = modKeyName(m_nested);
    if (const std::string terminal = shortcutFor(Role::Terminal, modName); !terminal.empty()) {
      keys = std::format("{} opens a terminal", terminal);
    }
    if (const std::string logOut = shortcutFor(Role::LogOut, modName); !logOut.empty()) {
      keys += std::format("{}{} logs out", keys.empty() ? "" : "     ", logOut);
    }
    if (!keys.empty()) {
      markup += std::format("\n<span foreground='{}'>{}</span>", rgbaHex(colors.textMuted), escapeMarkup(keys));
    }

    TextBufferResult rendered = renderTextBuffer({
        .markup = std::move(markup),
        .font = "sans 11",
        .maxWidth = maxTextWidth,
        .padding = kPadding,
        .scale = scale,
    });
    if (rendered.buffer == nullptr) {
      return;
    }

    m_tree = wlr_scene_tree_create(m_parent);
    const int cornerRadius = appearanceSettings().cornerRadius;
    m_shadow.update(m_tree, rendered.logicalWidth, rendered.logicalHeight, kBorderWidth, cornerRadius);

    float borderColor[4]{};
    premultiplied(borderColor, colors.warning, 1.0F);
    wlr_scene_border* border = wlr_scene_border_create(m_tree, borderColor, borderColor);
    applyBorderGeometry(
        border, makeBorderRing(rendered.logicalWidth, rendered.logicalHeight, cornerRadius, kBorderWidth, 0),
        kBorderWidth, 0
    );
    float panelColor[4]{};
    premultiplied(panelColor, colors.background, 1.0F);
    wlr_scene_rect* panel = wlr_scene_rect_create(m_tree, rendered.logicalWidth, rendered.logicalHeight, panelColor);
    wlr_scene_rect_set_corner_radius(panel, nestedRadius(cornerRadius, kBorderWidth));
    addTextNode(m_tree, rendered);

    // At the bottom: the configuration errors, which come without a shell too, are at the top.
    wlr_scene_node_set_position(
        &m_tree->node, outputBox.x + std::max(0, (outputBox.width - rendered.logicalWidth) / 2),
        outputBox.y + std::max(0, outputBox.height - rendered.logicalHeight - kMargin)
    );
  }

} // namespace andromeda
