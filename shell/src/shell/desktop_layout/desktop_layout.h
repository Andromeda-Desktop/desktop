#pragma once

#include "bar/bar_settings.h"
#include "config/config_types.h"
#include "config/override_stash.h"
#include "config/override_value.h"
#include "dock/dock_settings.h"

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class ConfigService;
class Node;
class Renderer;
class SettingsControl;

// Desktop Layouts (DESIGN.md "Desktop Layouts"): one pick sets the bar, dock, window arrangement, overview style and
// title bars together. The current layout is read back from those parts, so a later change to any part shows Custom.
namespace desktop_layout {

  inline constexpr std::array<std::string_view, 4> kPresets = {"andromeda", "macos", "windows", "tiling"};
  inline constexpr std::string_view kCustom = "custom";

  // A preset card on a 64 x 40 grid: the wallpaper with glass bar, dock or taskbar shapes and light windows (the
  // setup wizard's cards), `width` x `height` logical px at `scale`. `pickerRadius`: of the accent ring around it,
  // unscaled.
  [[nodiscard]] std::unique_ptr<Node>
  preview(std::string_view preset, float width, float height, float scale, float pickerRadius);

  // The small picture of one desktop (Settings › Your Setup): wallpaper, bar, dock and two windows.
  struct Miniature {
    bool bar = true;
    bool islands = true; // false: one full-width bar
    std::string barPosition = "top";
    std::optional<DockEdge> dock = DockEdge::Bottom;
    bool light = true;
    std::string wallpaper; // picture file; empty or unreadable: the illustration
  };
  [[nodiscard]] Miniature miniatureOf(const Config& cfg, bool light, std::string wallpaper);
  // `width` x `height` in surface px; `ready` runs when a wallpaper decoded after the first frame.
  [[nodiscard]] std::unique_ptr<Node> miniature(
      const Miniature& desktop, float width, float height, float scale, Renderer& renderer, std::function<void()> ready
  );

  // Settings paths: shell keys as in the config, compositor keys under the "andromeda" root.
  using Write = std::pair<std::vector<std::string>, ConfigOverrideValue>;
  using Path = std::vector<std::string>;

  // What a pick needs to know about the current parts, taken when the picker is built.
  struct Snapshot {
    std::vector<BarConfig> bars;
    std::vector<std::string> workspaceModes; // compositor "workspace.<N>.layout.mode" keys that hold a value
    std::vector<std::pair<std::string, std::string>> glass; // customized compositor glass keys
    bool glassStashed = false; // the Windows layout set the glass now in use; kGlassStash holds the user's own
    bool rowStashed = false; // a macOS or Windows bar stands, whatever was changed in it since; kBarStash holds the user's own
  };
  inline constexpr std::string_view kBarStash = "desktop_layout";
  inline constexpr std::string_view kGlassStash = "desktop_layout_glass";
  // `glassStashed` and `rowStashed`: ConfigService::hasStash of kGlassStash and kBarStash.
  [[nodiscard]] Snapshot
  snapshot(const Config& cfg, const SettingsControl* compositor, bool glassStashed, bool rowStashed);

  // The values that apply `preset`; empty for an unknown name. The first bar moves edge and, for Windows, becomes
  // the taskbar row.
  [[nodiscard]] std::vector<Write> writes(std::string_view preset, const Snapshot& now);
  // The overrides a pick takes away so the defaults return: the taskbar row when leaving Windows or macOS, the
  // radius 8 earlier builds wrote for Windows, and per-workspace arrangements. The user's own values stay.
  [[nodiscard]] std::vector<Path> clears(std::string_view preset, const Snapshot& now);
  // The user's own bar across a row and own glass across Windows: saved when a pick enters, put back when a pick
  // leaves.
  [[nodiscard]] std::vector<OverrideStash> stash(std::string_view preset, const Snapshot& now);
  // The compositor values a Restore stash puts back; old glass keys saved in it come back as the sliders they meant.
  [[nodiscard]] std::vector<std::pair<std::string, std::string>>
  restoredCompositor(const ConfigService& config, const OverrideStash& stash);
  // Applies `preset` in one config commit (writes, clears and stashes), then writes its compositor keys. False for an
  // unknown preset or a refused commit.
  bool apply(std::string_view preset, ConfigService& config, SettingsControl* compositor);
  // The preset whose parts all match, kCustom when none does, or empty while the compositor's settings are not known.
  [[nodiscard]] std::string current(const Config& cfg, const SettingsControl* compositor);
  // current() over the values a compositor reports, by key.
  using CompositorValue = std::function<std::string(std::string_view)>;
  [[nodiscard]] std::string named(const Config& cfg, const CompositorValue& compositor);

} // namespace desktop_layout
