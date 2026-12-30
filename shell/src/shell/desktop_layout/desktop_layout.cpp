#include "shell/desktop_layout/desktop_layout.h"

#include "compositors/settings_control.h"
#include "compositors/settings_writes.h"
#include "config/config_service.h"
#include "i18n/i18n.h"
#include "protocols/glass_material.h"
#include "render/core/renderer.h"
#include "render/scene/rect_node.h"
#include "shell/wallpaper_illustration.h"
#include "ui/builders.h"
#include "ui/controls/image.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <format>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <type_traits>
#include <variant>

namespace desktop_layout {

  namespace {

    constexpr std::array<std::string_view, 2> kGlassKeys{"appearance.glass_tint", "appearance.window_glass_tint"};
    // A saved state can hold these.
    constexpr std::array<std::string_view, 2> kOldGlassKeys{"appearance.glass_style", "appearance.glass"};

    struct Preset {
      bool islands;
      std::string_view barPosition;
      bool dock;
      std::string_view arrangement; // compositor layout.mode
      std::string_view overview;    // compositor overview.style
      std::string_view titleBarMode; // compositor appearance.title_bar.mode
      std::string_view titleBar;    // compositor appearance.title_bar.style
      std::string_view buttons;     // compositor appearance.title_bar.button_position
    };

    // macOS and Windows use a full-width bar until their own top bar (DL5) and taskbar (DL2) exist.
    const Preset* find(std::string_view name) {
      static const Preset andromeda{true, "top", true, "scrolling", "deck", "auto", "andromeda", "right"};
      static const Preset macos{false, "top", true, "floating", "spaces", "on", "macos", "left"};
      static const Preset windows{false, "bottom", false, "floating", "taskview", "on", "windows", "right"};
      static const Preset tiling{true, "top", false, "scrolling", "strip", "auto", "andromeda", "right"};
      if (name == "andromeda") {
        return &andromeda;
      }
      if (name == "macos") {
        return &macos;
      }
      if (name == "windows") {
        return &windows;
      }
      if (name == "tiling") {
        return &tiling;
      }
      return nullptr;
    }

    // A preset's own full-width bar row (board desktop-layouts.html sections 1 and 7): its lanes and thickness; the
    // row is flush to the screen edge and both ends, square.
    struct BarRow {
      std::vector<std::string_view> start;
      std::vector<std::string_view> center;
      std::vector<std::string_view> end;
      std::int64_t thickness;
      std::optional<double> solidOpacity; // bar solid_opacity; unset keeps glass
      std::int64_t padding;       // the leading end
      std::int64_t paddingEnd;    // the trailing end
      std::int64_t widgetSpacing; // between widgets in a lane
      double capsuleThickness;    // capsule and hover height as a fraction of thickness
      double capsuleRadius;       // capsule and hover corner radius; the default is a pill
      bool bare = false;          // no surface: body tint, blur, shadow and border off (macOS menu bar)
    };
    struct RowInt {
      std::string_view key;
      std::int32_t BarConfig::* member;
      std::int64_t value; // thickness, padding and widget_spacing take the BarRow's value instead
    };
    constexpr std::array<RowInt, 10> kRowGeometry{{
        {"thickness", &BarConfig::thickness, 0},
        {"margin_ends", &BarConfig::marginEnds, 0},
        {"margin_edge", &BarConfig::marginEdge, 0},
        {"padding", &BarConfig::padding, 0},
        {"padding_end", &BarConfig::paddingEnd, 0},
        {"radius_top_left", &BarConfig::radiusTopLeft, 0},
        {"radius_top_right", &BarConfig::radiusTopRight, 0},
        {"radius_bottom_left", &BarConfig::radiusBottomLeft, 0},
        {"radius_bottom_right", &BarConfig::radiusBottomRight, 0},
        {"widget_spacing", &BarConfig::widgetSpacing, 0},
    }};

    // Windows: Start and the window buttons centred; tray, one hover cell for Wi-Fi + volume + battery, the two-line
    // clock, the notifications bell, Show Desktop, the eye of the logo. macOS: brand menu and the bold app name
    // leading, the same status cell and the clock trailing. Insets and gaps: Windows lanes 4 apart with Show Desktop at
    // the right end; macOS 12 from the leading edge, 16 from the trailing edge and between items. A menu bar has no
    // pills by default (user, 2026-12-28): widgetSettings turns the stats off and leaves the live capsules to what runs.
    const BarRow* rowFor(std::string_view preset) {
      static const BarRow windows{
          {"stats", "live_places"}, {"start", "search_pill", "task_view", "windows_taskbar"},
          {"tray", "group:tools", "island_divider", "typing_language", "group:status", "control_center_button",
           "island_divider", "windows_clock", "notifications", "show_desktop"},
          48, std::nullopt, 12, 0, 4, 40.0 / 48.0, Tokens::radiusR12
      };
      static const BarRow macos{
          {"brand", "macos_app"}, {},
          {"stats", "live_capsules", "tray", "group:tools", "typing_language", "group:status", "launcher_button",
           "control_center_button", "macos_clock", "notifications"},
          32, std::nullopt, 12, 16, 16, 24.0 / 32.0, Tokens::radiusR12, true
      };
      return preset == "windows" ? &windows : preset == "macos" ? &macos : nullptr;
    }

    // The v1 rows: bars saved before Desktop Layouts v2 still read as their preset.
    const BarRow* legacyRowFor(std::string_view preset) {
      static const BarRow windows{
          {}, {"start", "task_view", "windows_taskbar"}, {"tray", "group:status", "windows_clock", "notifications", "show_desktop"}, 48,
          std::nullopt, 0, 0, 4, 40.0 / 48.0, Tokens::radiusR8
      };
      static const BarRow macos{
          {"brand", "macos_app"}, {}, {"group:status", "macos_clock", "notifications"}, 32, std::nullopt, 12, 16, 16, 24.0 / 32.0, Tokens::radiusR8
      };
      return preset == "windows" ? &windows : preset == "macos" ? &macos : nullptr;
    }

    // Per-widget settings a row writes: (widget, key, value).
    struct WidgetSetting {
      std::string_view widget;
      std::string_view key;
      std::variant<bool, std::int64_t, std::string_view> value;
    };
    std::span<const WidgetSetting> widgetSettings(std::string_view preset) {
      // Symbols keep one pitch: the Windows bell gets the 40 cell of its neighbours, the macOS search and Control Center
      // the 16 symbol box of the status row.
      static const std::array<WidgetSetting, 4> kWindows{{
          {"status_battery", "show_label", true},
          {"tray", "bar_slots", std::int64_t{3}},
          {"notifications", "show_count", true},
          {"notifications", "cell_size", std::int64_t{40}},
      }};
      static const std::array<WidgetSetting, 7> kMacos{{
          {"status_battery", "show_label", true},
          {"launcher_button", "glyph", std::string_view("search")},
          {"launcher_button", "cell_size", std::int64_t{16}},
          {"control_center_button", "cell_size", std::int64_t{16}},
          {"tray", "bar_slots", std::int64_t{5}},
          {"stats", "enabled", false},
          {"live_capsules", "show_at_rest", false},
      }};
      return preset == "windows" ? std::span<const WidgetSetting>(kWindows)
          : preset == "macos"    ? std::span<const WidgetSetting>(kMacos)
                                 : std::span<const WidgetSetting>{};
    }
    // Windows: Start opens 12 above the taskbar, centred on it, as every flyout does.
    std::vector<Write> shellSettings(std::string_view preset) {
      if (preset != "windows") {
        return {};
      }
      return {
          {Path{"shell", "launcher", "layout"}, std::string("start")},
          {Path{"shell", "panel", "launcher_position"}, std::string("auto")},
          {Path{"shell", "panel", "floating_offset"}, std::int64_t{12}},
      };
    }
    constexpr std::array<std::string_view, 3> kBareKeys{"compositor_blur", "shadow", "border_width"};

    std::span<const std::string_view> capsuledWidgets(std::string_view preset) {
      static constexpr std::array<std::string_view, 2> kWindows{"windows_clock", "notifications"};
      return preset == "windows" ? std::span<const std::string_view>(kWindows) : std::span<const std::string_view>{};
    }

    // Every override a preset row writes on the first bar `first`, for both rows.
    std::vector<Path> rowPaths(const std::string& first) {
      std::vector<Path> out;
      for (const std::string_view key : {"start", "center", "end", "capsule_group", "solid_opacity", "capsule_thickness", "capsule_radius"}) {
        out.push_back(Path{"bar", first, std::string(key)});
      }
      for (const std::string_view key : kBareKeys) {
        out.push_back(Path{"bar", first, std::string(key)});
      }
      for (const std::string_view preset : {"windows", "macos"}) {
        for (const WidgetSetting& setting : widgetSettings(preset)) {
          Path path{"widget", std::string(setting.widget), std::string(setting.key)};
          if (!std::ranges::contains(out, path)) {
            out.push_back(std::move(path));
          }
        }
      }
      for (const RowInt& field : kRowGeometry) {
        out.push_back(Path{"bar", first, std::string(field.key)});
      }
      out.push_back(Path{"shell", "panel", "control_center_placement"});
      for (const auto& [path, value] : shellSettings("windows")) {
        out.push_back(path);
      }
      for (const std::string_view widget : capsuledWidgets("windows")) {
        out.push_back(Path{"widget", std::string(widget), "capsule"});
        out.push_back(Path{"widget", std::string(widget), "capsule_fill"});
      }
      return out;
    }

    BarCapsuleGroupStyle statusGroup() {
      BarCapsuleGroupStyle group;
      group.id = "status";
      group.members = {"status_network", "status_volume", "status_battery"};
      group.fill = clearColorSpec();
      group.radius = Tokens::radiusR12;
      // Each icon opens its own page, so each lights alone.
      group.hoverAsOne = false;
      group.widgetSpacing = static_cast<std::int32_t>(Tokens::spaceP16);
      return group;
    }

    // What the user reaches for, apart from the state of the system: the Shelf, the clipboard history, capture and the
    // on-screen keyboard, which shows with a touch screen or where Settings says so.
    BarCapsuleGroupStyle toolsGroup() {
      BarCapsuleGroupStyle group = statusGroup();
      group.id = "tools";
      group.members = {"shelf", "clipboard", "screenshot", "on_screen_keyboard"};
      group.padding = 0.0F; // one row with the tray before it, and half again as far from the status group
      return group;
    }

    // Whether `lane` is the row's lane, with or without each of its optional widgets.
    bool isLane(std::span<const std::string> lane, std::span<const std::string_view> row, std::span<const std::string_view> optional) {
      auto at = lane.begin();
      for (const std::string_view widget : row) {
        if (at != lane.end() && *at == widget) {
          ++at;
        } else if (!std::ranges::contains(optional, widget)) {
          return false;
        }
      }
      return at == lane.end();
    }

    // The optional widgets are the ones a saved bar can lack: the row gained them later, and the config migrations add
    // them only to a bar whose groups are unchanged.
    bool isRow(const BarConfig& bar, const BarRow& row) {
      static constexpr std::array<std::string_view, 2> kCenter{"task_view", "search_pill"};
      static constexpr std::array<std::string_view, 3> kWindowsEnd{"group:tools", "typing_language", "control_center_button"};
      static constexpr std::array<std::string_view, 4> kMacosEnd{"stats", "live_capsules", "group:tools", "typing_language"};
      static constexpr std::array<std::string_view, 1> kStart{"stats"};
      return isLane(bar.startWidgets, row.start, kStart)
          && isLane(bar.centerWidgets, row.center, kCenter)
          && isLane(
              bar.endWidgets, row.end,
              &row == rowFor("windows") ? std::span<const std::string_view>(kWindowsEnd) : std::span<const std::string_view>(kMacosEnd)
          );
    }

    // The preset row the bar is set up as (its v1 row counts), if any.
    const BarRow* currentRow(const BarConfig& bar) {
      for (const std::string_view name : {"windows", "macos"}) {
        if (isRow(bar, *rowFor(name)) || isRow(bar, *legacyRowFor(name))) {
          return rowFor(name);
        }
      }
      return nullptr;
    }

    std::vector<std::pair<std::string, std::string_view>> compositorParts(const Preset& p) {
      return {
          {"layout.mode", p.arrangement},
          {"overview.style", p.overview},
          {"appearance.title_bar.mode", p.titleBarMode},
          {"appearance.title_bar.style", p.titleBar},
          {"appearance.title_bar.button_position", p.buttons},
      };
    }

    // Andromeda's overview before the Deck. A setup that saved it keeps it, and is still the Andromeda layout.
    constexpr std::string_view kFormerAndromedaOverview = "spaces";

    bool isPart(std::string_view name, std::string_view key, std::string_view saved, std::string_view part) {
      return saved == part || (name == "andromeda" && key == "overview.style" && saved == kFormerAndromedaOverview);
    }

    // macOS and Windows show desktop icons, from their own corner (DESIGN.md "Desktop icons").
    bool hasDesktopIcons(std::string_view name) { return name == "macos" || name == "windows"; }

    bool matches(std::string_view name, const Preset& p, const Config& cfg, const CompositorValue& compositor) {
      const std::vector<BarConfig>& shown = ::bars(cfg);
      if (!shown.empty() && currentRow(shown.front()) != rowFor(name)) {
        return false;
      }
      const bool bars = std::ranges::all_of(shown, [&](const BarConfig& bar) { return bar.islands == p.islands; })
          && (shown.empty() || shown.front().position == p.barPosition);
      // Desktop icons are a choice of their own (Settings › Desktop and Dock): a layout sets them, but turning them
      // on or off later keeps the layout.
      if (!bars || dockSettings(cfg).enabled != p.dock) {
        return false;
      }
      return std::ranges::all_of(compositorParts(p), [&](const auto& part) {
        return isPart(name, part.first, compositor(part.first), part.second);
      });
    }

  } // namespace

  namespace {
    Color miniatureGlass(bool light) {
      return light ? Color{1.0F, 1.0F, 1.0F, 0.62F} : Color{60 / 255.0F, 60 / 255.0F, 68 / 255.0F, 0.78F};
    }
    Color miniatureWindow(bool light) {
      return light ? Color{1.0F, 1.0F, 1.0F, 0.92F} : Color{48 / 255.0F, 48 / 255.0F, 54 / 255.0F, 0.95F};
    }
  } // namespace

  Miniature miniatureOf(const Config& cfg, bool light, std::string wallpaper) {
    Miniature desktop{.light = light, .wallpaper = std::move(wallpaper)};
    desktop.bar = !bars(cfg).empty() && bars(cfg).front().enabled;
    if (!bars(cfg).empty()) {
      desktop.islands = bars(cfg).front().islands;
      desktop.barPosition = bars(cfg).front().position;
    }
    const DockSettings& dock = dockSettings(cfg);
    desktop.dock = dock.enabled ? std::optional(dock.position) : std::nullopt;
    return desktop;
  }

  std::unique_ptr<Node> miniature(
      const Miniature& desktop, float width, float height, float scale, Renderer& renderer, std::function<void()> ready
  ) {
    // Mockup setup-file.html: shapes in percent of the picture, radius 8 on a 160 px high one.
    struct Shape {
      float x, y, w, h;
      bool round;
      bool window = false;
    };
    const float radius = Style::scaledRadius(Tokens::radiusR8, scale);
    auto card = ui::column({.radius = radius, .clipChildren = true, .width = width, .height = height});
    settings::applyWallpaperIllustration(*card);
    if (!desktop.wallpaper.empty()) {
      auto image = std::make_unique<Image>();
      image->setParticipatesInLayout(false);
      image->setFit(ImageFit::Cover);
      image->setRadius(radius);
      image->setFrameSize(width, height);
      image->load(renderer, desktop.wallpaper, {.targetSize = static_cast<int>(std::ceil(width))});
      // Set after the load: a cached picture would call it at once, and a caller that rebuilds would never stop.
      image->setAsyncReadyCallback(std::move(ready));
      card->addChild(std::move(image));
    }

    std::vector<Shape> shapes;
    const bool bottom = desktop.barPosition == "bottom";
    const bool vertical = desktop.barPosition == "left" || desktop.barPosition == "right";
    if (desktop.bar) {
      std::vector<Shape> bar = desktop.islands
          ? std::vector<Shape>{{2, 4, 16, 7, true}, {41, 4, 18, 7, true}, {82, 4, 16, 7, true}}
          : std::vector<Shape>{{0, 0, 100, 7, false}};
      for (Shape& shape : bar) {
        if (vertical) {
          // The same pieces along a side, as thick in px as the horizontal bar.
          const float thickness = shape.h * height / width;
          const float inset = desktop.islands ? 2.0F * height / width : 0.0F;
          shape = {desktop.barPosition == "left" ? inset : 100.0F - inset - thickness, shape.x, thickness, shape.w,
                   shape.round};
        } else if (bottom) {
          shape.y = 100.0F - shape.y - shape.h;
        }
        shapes.push_back(shape);
      }
    }
    shapes.push_back({14, 22, 40, 48, true, true});
    shapes.push_back({46, 32, 40, 46, true, true});
    if (desktop.dock.has_value()) {
      switch (*desktop.dock) {
      case DockEdge::Top:
        shapes.push_back({33, desktop.bar && !bottom ? 14.0F : 4.0F, 34, 10, true});
        break;
      case DockEdge::Bottom:
        shapes.push_back({33, desktop.bar && bottom ? 76.0F : 86.0F, 34, 10, true});
        break;
      case DockEdge::Left:
        shapes.push_back({2, 30, 5, 40, true});
        break;
      case DockEdge::Right:
        shapes.push_back({93, 30, 5, 40, true});
        break;
      }
    }

    const float inner = Style::scaledRadius(Tokens::radiusR8, height / 160.0F);
    for (const Shape& shape : shapes) {
      auto part = std::make_unique<RectNode>();
      part->setParticipatesInLayout(false);
      part->setPosition(shape.x * width / 100.0F, shape.y * height / 100.0F);
      part->setFrameSize(shape.w * width / 100.0F, shape.h * height / 100.0F);
      // Opaque windows: where they overlap, the front one hides the other.
      Color fill = shape.window ? miniatureWindow(desktop.light) : miniatureGlass(desktop.light);
      fill.a = shape.window ? 1.0F : fill.a;
      part->setStyle(RoundedRectStyle{
          .fill = fill,
          .border = clearColor(),
          .radius = shape.round ? inner : 0.0F,
          .softness = 1.0F,
          .borderWidth = 0.0F,
      });
      card->addChild(std::move(part));
    }
    return card;
  }

  std::unique_ptr<Node>
  preview(std::string_view preset, float width, float height, float scale, float pickerRadius) {
    // Board desktop-layouts.html section 6 pics, in its 200 x 124 px: glass shapes over the wallpaper, app windows.
    enum class Kind : std::uint8_t { Glass, Window };
    struct Shape {
      float x, y, w, h, r;
      Kind kind;
    };
    std::vector<Shape> shapes;
    const auto island = [](float x, float y) { return Shape{x, y, 36, 8, 4, Kind::Glass}; };
    if (preset == "andromeda") {
      shapes = {island(8, 6), {76, 6, 48, 8, 4, Kind::Glass}, island(156, 6), {24, 24, 72, 68, 4, Kind::Window},
                {104, 24, 72, 68, 4, Kind::Window}, {68, 102, 64, 16, 6, Kind::Glass}};
    } else if (preset == "macos") {
      shapes = {{0, 0, 200, 8, 0, Kind::Glass},     {28, 20, 96, 64, 4, Kind::Window}, {84, 40, 88, 56, 4, Kind::Window},
                {52, 102, 96, 16, 6, Kind::Glass}, {180, 16, 12, 12, 4, Kind::Glass}};
    } else if (preset == "windows") {
      shapes = {
          {24, 16, 100, 68, 4, Kind::Window},
          {84, 36, 92, 60, 4, Kind::Window},
          {0, 112, 200, 12, 0, Kind::Glass},
          {8, 8, 12, 12, 4, Kind::Glass}
      };
    } else if (preset == "tiling") {
      shapes = {island(8, 6), island(156, 6), {8, 20, 88, 96, 4, Kind::Window}, {104, 20, 88, 44, 4, Kind::Window},
                {104, 72, 88, 44, 4, Kind::Window}};
    }
    const bool light = isLightPalette();
    // Concentric with the picker's accent ring.
    const float cardRadius = (pickerRadius - Style::focusRingWidth - Style::focusRingGap) * scale;
    auto card = ui::column({.radius = cardRadius, .clipChildren = true, .width = width, .height = height});
    // The default wallpaper's night blue to teal, as a horizontal sweep, under a 0.5 px tokens.css --edge hairline.
    const Color night = rgbHex(0x0D1630);
    const Color teal = rgbHex(0x14455A);
    auto wallpaper = std::make_unique<RectNode>();
    wallpaper->setParticipatesInLayout(false);
    wallpaper->setFrameSize(width, height);
    wallpaper->setStyle(RoundedRectStyle{
        .fill = night,
        .border = Color{1.0F, 1.0F, 1.0F, light ? 0.749F : 0.122F},
        .fillMode = FillMode::LinearGradient,
        .gradientDirection = GradientDirection::Horizontal,
        .gradientStops = {GradientStop{0.0F, night}, GradientStop{0.55F, teal}, GradientStop{1.0F, night}},
        .radius = cardRadius,
        .softness = 1.0F,
        .borderWidth = 0.5F * scale,
    });
    card->addChild(std::move(wallpaper));
    const float sx = width / 200.0F;
    const float sy = height / 124.0F;
    const Color glass = miniatureGlass(light);
    const Color window = miniatureWindow(light);
    for (const Shape& shape : shapes) {
      const float x = shape.x * sx;
      const float y = shape.y * sy;
      const float w = shape.w * sx;
      const float h = shape.h * sy;
      if (shape.kind == Kind::Window) {
        // Board shadow 0 2 6 black 25 %.
        auto shadow = std::make_unique<RectNode>();
        shadow->setParticipatesInLayout(false);
        shadow->setPosition(x, y + 2.0F * sy);
        shadow->setFrameSize(w, h);
        RoundedRectStyle shadowStyle{
            .fill = Color{0.0F, 0.0F, 0.0F, 0.25F},
            .border = clearColor(),
            .radius = shape.r * sx,
            .borderWidth = 0.0F,
        };
        setDropShadow(shadowStyle, 6.0F * sx, 2.0F * sy);
        shadow->setStyle(shadowStyle);
        card->addChild(std::move(shadow));
      }
      auto part = std::make_unique<RectNode>();
      part->setParticipatesInLayout(false);
      part->setPosition(x, y);
      part->setFrameSize(w, h);
      part->setStyle(RoundedRectStyle{
          .fill = shape.kind == Kind::Glass ? glass : window,
          .border = clearColor(),
          .radius = shape.r * sx,
          .softness = 1.0F,
          .borderWidth = 0.0F,
      });
      card->addChild(std::move(part));
    }
    return card;
  }

  Snapshot snapshot(const Config& cfg, const SettingsControl* compositor, bool glassStashed, bool rowStashed) {
    Snapshot now{.bars = bars(cfg), .glassStashed = glassStashed, .rowStashed = rowStashed};
    if (compositor != nullptr && compositor->ready()) {
      for (const auto& [key, setting] : compositor->settings()) {
        if (key.starts_with("workspace.") && key.ends_with(".layout.mode") && !compositor->value(key).empty()) {
          now.workspaceModes.push_back(key);
        }
      }
      for (const std::string_view key : kGlassKeys) {
        if (compositor->customized(key)) {
          now.glass.emplace_back(std::string(key), compositor->value(key));
        }
      }
    }
    return now;
  }

  std::vector<Write> writes(std::string_view preset, const Snapshot& now) {
    const Preset* p = find(preset);
    if (p == nullptr) {
      return {};
    }
    std::vector<Write> out;
    for (const BarConfig& bar : now.bars) {
      out.emplace_back(Path{"bar", bar.name, "islands"}, p->islands);
    }
    if (!now.bars.empty()) {
      const std::string& first = now.bars.front().name;
      out.emplace_back(Path{"bar", first, "position"}, std::string(p->barPosition));
      if (const BarRow* row = rowFor(preset)) {
        const auto list = [](std::span<const std::string_view> names) {
          return std::vector<std::string>(names.begin(), names.end());
        };
        out.emplace_back(Path{"bar", first, "start"}, list(row->start));
        out.emplace_back(Path{"bar", first, "center"}, list(row->center));
        out.emplace_back(Path{"bar", first, "end"}, list(row->end));
        out.emplace_back(
            Path{"bar", first, "capsule_group"},
            overrideRows(std::vector<BarCapsuleGroupStyle>{toolsGroup(), statusGroup()})
        );
        out.emplace_back(Path{"bar", first, "capsule_thickness"}, row->capsuleThickness);
        out.emplace_back(Path{"bar", first, "capsule_radius"}, row->capsuleRadius);
        if (row->solidOpacity) {
          out.emplace_back(Path{"bar", first, "solid_opacity"}, *row->solidOpacity);
        }
        if (row->bare) {
          out.emplace_back(Path{"bar", first, "solid_opacity"}, 0.0);
          out.emplace_back(Path{"bar", first, "compositor_blur"}, false);
          out.emplace_back(Path{"bar", first, "shadow"}, false);
          out.emplace_back(Path{"bar", first, "border_width"}, 0.0);
        }
        for (const WidgetSetting& setting : widgetSettings(preset)) {
          Path path{"widget", std::string(setting.widget), std::string(setting.key)};
          std::visit(
              [&](const auto& v) {
                if constexpr (!std::is_same_v<std::decay_t<decltype(v)>, std::string_view>) {
                  out.emplace_back(std::move(path), v);
                } else {
                  out.emplace_back(std::move(path), std::string(v));
                }
              },
              setting.value
          );
        }
        for (const RowInt& field : kRowGeometry) {
          const std::int64_t value = field.key == "thickness" ? row->thickness
              : field.key == "padding"                    ? row->padding
              : field.key == "padding_end"                ? row->paddingEnd
              : field.key == "widget_spacing"             ? row->widgetSpacing
                                                          : field.value;
          out.emplace_back(Path{"bar", first, std::string(field.key)}, value);
        }
        // A clear capsule reserves capsule_padding on both sides: the mockup's wider clock and bell gaps.
        for (const std::string_view widget : capsuledWidgets(preset)) {
          out.emplace_back(Path{"widget", std::string(widget), "capsule"}, true);
          out.emplace_back(Path{"widget", std::string(widget), "capsule_fill"}, std::string("#00000000"));
        }
        // Status flyouts float with a gap off a full-width bar, as on macOS and Windows.
        out.emplace_back(Path{"shell", "panel", "control_center_placement"}, std::string("floating"));
        for (auto& [path, value] : shellSettings(preset)) {
          out.emplace_back(std::move(path), std::move(value));
        }
      }
    }
    out.emplace_back(Path{"dock", "enabled"}, p->dock);
    if (hasDesktopIcons(preset)) {
      out.emplace_back(Path{"desktop_icons", "start_corner"}, std::string(preset == "macos" ? "top_right" : "top_left"));
    }
    for (const auto& [key, value] : compositorParts(*p)) {
      out.emplace_back(settings::compositorSettingPath(key), std::string(value));
    }
    // Windows opens with frosted desktop and window glass.
    if (preset == "windows") {
      out.emplace_back(settings::compositorSettingPath("appearance.glass_tint"), std::string("0.92"));
      out.emplace_back(settings::compositorSettingPath("appearance.window_glass_tint"), std::string("0.84"));
    }
    return out;
  }

  std::vector<Path> clears(std::string_view preset, const Snapshot& now) {
    const Preset* p = find(preset);
    if (p == nullptr) {
      return {};
    }
    std::vector<Path> out;
    for (const std::string& key : now.workspaceModes) {
      out.push_back(settings::compositorSettingPath(key));
    }
    // Leaving a preset row (to another preset or to none) takes its lanes, group and geometry away.
    const BarRow* row = now.bars.empty() ? nullptr : currentRow(now.bars.front());
    // One the user changed since matches no row, and only what it saved on the way in tells that it stands.
    if (row != nullptr ? row != rowFor(preset) : now.rowStashed && !now.bars.empty()) {
      std::ranges::move(rowPaths(now.bars.front().name), std::back_inserter(out));
    }
    if (now.glassStashed && preset != "windows") {
      for (const std::string_view key : kGlassKeys) {
        out.push_back(settings::compositorSettingPath(key));
      }
    }
    if (!hasDesktopIcons(preset)) {
      out.push_back(Path{"desktop_icons", "start_corner"});
    }
    return out;
  }

  std::vector<OverrideStash> stash(std::string_view preset, const Snapshot& now) {
    if (find(preset) == nullptr || now.bars.empty()) {
      return {};
    }
    std::vector<OverrideStash> out;
    const bool inRow = now.rowStashed || currentRow(now.bars.front()) != nullptr;
    const bool toRow = rowFor(preset) != nullptr;
    if (inRow != toRow) {
      out.push_back(OverrideStash{
          .op = toRow ? OverrideStash::Op::Save : OverrideStash::Op::Restore,
          .owner = std::string(kBarStash),
          .paths = rowPaths(now.bars.front().name),
      });
    }
    const bool toWindows = preset == "windows";
    if (now.glassStashed != toWindows) {
      OverrideStash glass{
          .op = toWindows ? OverrideStash::Op::Save : OverrideStash::Op::Restore,
          .owner = std::string(kGlassStash),
      };
      if (toWindows) {
        // Every key, empty when not customized: a state without them was saved under the old keys.
        for (const std::string_view key : kGlassKeys) {
          const auto own = std::ranges::find(now.glass, key, &std::pair<std::string, std::string>::first);
          glass.outside.emplace_back(
              settings::compositorSettingPath(key), own != now.glass.end() ? own->second : std::string{}
          );
        }
      } else {
        for (const std::string_view key : kGlassKeys) {
          glass.outside.emplace_back(settings::compositorSettingPath(key), std::string{});
        }
        for (const std::string_view key : kOldGlassKeys) {
          glass.outside.emplace_back(settings::compositorSettingPath(key), std::string{});
        }
      }
      out.push_back(std::move(glass));
    }
    return out;
  }

  std::vector<std::pair<std::string, std::string>>
  restoredCompositor(const ConfigService& config, const OverrideStash& stash) {
    std::vector<std::pair<std::string, std::string>> out;
    if (stash.owner != kGlassStash) {
      return out;
    }
    glass::OldSettings old;
    bool hasOld = false;
    bool hasNew = false;
    for (const auto& [path, value] : config.stashedOutside(stash)) {
      const auto key = settings::compositorSettingKey(path);
      if (!key.has_value()) {
        continue;
      }
      if (*key == kOldGlassKeys[0]) {
        old.style = glass::oldStyle(value).value_or(old.style);
        hasOld = true;
      } else if (*key == kOldGlassKeys[1]) {
        (void)std::from_chars(value.data(), value.data() + value.size(), old.glass);
        hasOld = true;
      } else {
        hasNew = true;
        out.emplace_back(*key, value);
      }
    }
    // Windows entered under the old keys set a blur of its own, which only a reset takes back.
    if (!hasNew && !hasOld) {
      out.emplace_back("appearance.glass_blur", std::string{});
      out.emplace_back("appearance.window_glass_blur", std::string{});
    }
    if (hasOld) {
      const glass::Sliders sliders = glass::convert(old);
      out.emplace_back("appearance.glass_tint", std::format("{:g}", sliders.tint));
      out.emplace_back("appearance.glass_blur", std::format("{:g}", sliders.blur));
      out.emplace_back("appearance.window_glass_tint", std::format("{:g}", sliders.windowTint));
      out.emplace_back("appearance.window_glass_blur", std::format("{:g}", sliders.windowBlur));
    }
    return out;
  }

  bool apply(std::string_view preset, ConfigService& config, SettingsControl* compositor) {
    const Snapshot now = snapshot(config.config(), compositor, config.hasStash(kGlassStash), config.hasStash(kBarStash));
    std::vector<Write> shellWrites = writes(preset, now);
    if (shellWrites.empty()) {
      return false;
    }
    std::vector<Path> shellClears = clears(preset, now);
    const std::vector<OverrideStash> stashes = stash(preset, now);
    // Compositor clears go first, then writes, then restored values so they win.
    std::vector<std::pair<std::string, std::string>> compositorWrites;
    for (const Path& path : shellClears) {
      if (const auto key = settings::compositorSettingKey(path)) {
        compositorWrites.emplace_back(*key, std::string{});
      }
    }
    std::erase_if(shellClears, [](const Path& path) { return settings::compositorSettingKey(path).has_value(); });
    std::erase_if(shellWrites, [&compositorWrites](const Write& write) {
      const auto key = settings::compositorSettingKey(write.first);
      if (key.has_value()) {
        compositorWrites.emplace_back(*key, settings::compositorSettingText(write.second));
      }
      return key.has_value();
    });
    for (const OverrideStash& s : stashes) {
      if (s.op == OverrideStash::Op::Restore) {
        std::ranges::move(restoredCompositor(config, s), std::back_inserter(compositorWrites));
      }
    }
    if (!config.mutateOverrides(shellWrites, shellClears, nullptr, stashes)) {
      return false;
    }
    if (compositor != nullptr) {
      settings::commitCompositorWrites(*compositor, config, compositorWrites);
    }
    return true;
  }

  std::string current(const Config& cfg, const SettingsControl* compositor) {
    if (compositor == nullptr || !compositor->ready()) {
      return {};
    }
    const Snapshot now = snapshot(cfg, compositor, false, false);
    if (!now.workspaceModes.empty()) {
      return std::string(kCustom);
    }
    return named(cfg, [compositor](std::string_view key) { return compositor->value(key); });
  }

  std::string named(const Config& cfg, const CompositorValue& compositor) {
    for (const std::string_view name : kPresets) {
      if (matches(name, *find(name), cfg, compositor)) {
        return std::string(name);
      }
    }
    return std::string(kCustom);
  }

} // namespace desktop_layout
