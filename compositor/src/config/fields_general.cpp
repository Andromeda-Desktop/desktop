// [colors], [appearance], [overview], [hot_corners], [screen_corners], [general], [environment], [events], [workspaces],
// and [screencast].

#include "config/fields.h"
#include "settings/keybind_parse.h"

#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace andromeda {

  namespace {

    constexpr std::array<std::string_view, 8> kReservedEnvironmentNames{
        "WAYLAND_DISPLAY",     "WAYLAND_SOCKET",      "DISPLAY",          "ANDROMEDA_SOCKET", "LIBEI_SOCKET",
        "XDG_CURRENT_DESKTOP", "XDG_SESSION_DESKTOP", "XDG_SESSION_TYPE",
    };

    const registry::Fields<ColorSettings>& colorFields() {
      using registry::color;
      using C = ColorSettings;
      static const registry::Fields<C::TitleBar> titleBar{
          color("background", &C::TitleBar::background),
          color("background_unfocused", &C::TitleBar::backgroundUnfocused),
          color("text", &C::TitleBar::text),
          color("text_unfocused", &C::TitleBar::textUnfocused),
          color("close", &C::TitleBar::close),
          color("maximize", &C::TitleBar::maximize),
          color("minimize", &C::TitleBar::minimize),
      };
      static const registry::Fields<C::Border> border{
          color("focused", &C::Border::focused),
          color("unfocused", &C::Border::unfocused),
          color("outer", &C::Border::outer),
      };
      static const registry::Fields<C::Overview> overview{
          color("background_tint", &C::Overview::backgroundTint),
          color("workspace_background", &C::Overview::workspaceBackground),
          color("badge", &C::Overview::badge),
      };
      static const registry::Fields<C::TabBar> tabBar{
          color("background", &C::TabBar::background),
          color("text", &C::TabBar::text),
          color("active", &C::TabBar::active),
          color("active_text", &C::TabBar::activeText),
          color("active_unfocused", &C::TabBar::activeUnfocused),
          color("active_unfocused_text", &C::TabBar::activeUnfocusedText),
          color("urgent", &C::TabBar::urgent),
          color("urgent_text", &C::TabBar::urgentText),
      };
      static const registry::Fields<C> fields{
          color("background", &C::background),
          color("text_primary", &C::textPrimary),
          color("text_muted", &C::textMuted),
          color("accent_primary", &C::accentPrimary),
          color("accent_secondary", &C::accentSecondary),
          color("warning", &C::warning),
          color("error", &C::error),
          color("insert_hint", &C::insertHint),
          color("backdrop", &C::backdrop),
          color("shadow", &C::shadow),
          registry::table("border", &C::border, border),
          registry::table("overview", &C::overview, overview),
          registry::table("tab_bar", &C::tabBar, tabBar),
          registry::table("title_bar", &C::titleBar, titleBar),
      };
      return fields;
    }

    const registry::Fields<AppearanceSettings>& appearanceFields() {
      using registry::boolean;
      using registry::integer;
      using registry::real;
      using A = AppearanceSettings;
      static const registry::Fields<A::TitleBar> titleBar{
          registry::choice(
              "mode", &A::TitleBar::mode,
              {{.name = "forced", .value = TitleBarMode::Forced},
               {.name = "off", .value = TitleBarMode::Off},
               {.name = "on", .value = TitleBarMode::On},
               {.name = "auto", .value = TitleBarMode::Negotiated},
               {.name = "negotiated", .value = TitleBarMode::Negotiated, .alias = true}}
          ),
          integer("height", 16, 128, &A::TitleBar::height),
          integer("button_corner_radius", -1, 100, &A::TitleBar::buttonCornerRadius),
          registry::text("font", &A::TitleBar::font),
          registry::choice(
              "button_position", &A::TitleBar::buttonPosition,
              {
                  {.name = "left", .value = TitleBarButtonSide::Left},
                  {.name = "right", .value = TitleBarButtonSide::Right},
              }
          ),
          registry::choice(
              "style", &A::TitleBar::style,
              {
                  {.name = "andromeda", .value = TitleBarStyle::Andromeda},
                  {.name = "macos", .value = TitleBarStyle::Macos},
                  {.name = "windows", .value = TitleBarStyle::Windows},
              }
          ),
          registry::custom<A::TitleBar>(
              "buttons", registry::KeyDescription("string_array").withValues(titleBarButtonNames()),
              [](const toml::node& node, const std::string& path, A::TitleBar& target, registry::ReadContext&) {
                if (auto buttons = parseTitleBarButtons(node, path)) {
                  target.buttons = std::move(*buttons);
                }
              },
              [](const A::TitleBar& defaults) { return titleBarButtonsJson(defaults.buttons); }
          ),
      };
      static const registry::Fields<A::Blur> blur{
          boolean("enabled", &A::Blur::enabled),
          boolean("optimized", &A::Blur::optimized),
          integer("passes", 0, 8, &A::Blur::passes),
          integer("radius", 0, 100, &A::Blur::radius),
          real("saturation", 0.0, 2.0, &A::Blur::saturation),
      };
      static const registry::Fields<A::Shadow> shadow{
          boolean("enabled", &A::Shadow::enabled),
          integer("softness", 0, 200, &A::Shadow::softness),
          integer("offset_x", -200, 200, &A::Shadow::offsetX),
          integer("offset_y", -200, 200, &A::Shadow::offsetY),
          boolean("dim_unfocused", &A::Shadow::dimUnfocused),
      };
      static const registry::Fields<A::TabBar> tabBar{
          registry::choice(
              "style", &A::TabBar::style,
              {
                  {.name = "titles", .value = TabBarLook::Titles},
                  {.name = "indicator", .value = TabBarLook::Indicator},
              }
          ),
          registry::choice(
              "position", &A::TabBar::position,
              {
                  {.name = "top", .value = TabBarPosition::Top},
                  {.name = "bottom", .value = TabBarPosition::Bottom},
                  {.name = "left", .value = TabBarPosition::Left},
                  {.name = "right", .value = TabBarPosition::Right},
              }
          ),
          integer("height", 2, 400, &A::TabBar::height),
          registry::text("font", &A::TabBar::font),
          integer("padding", 0, 64, &A::TabBar::padding),
          integer("tab_gap", 0, 64, &A::TabBar::tabGap),
          integer("gap", -1, 500, &A::TabBar::gap),
          integer("corner_radius", -1, 100, &A::TabBar::cornerRadius),
          registry::text("title_format", &A::TabBar::titleFormat),
          registry::choice(
              "title_align", &A::TabBar::titleAlign,
              {
                  {.name = "left", .value = TitleAlign::Left},
                  {.name = "center", .value = TitleAlign::Center},
                  {.name = "right", .value = TitleAlign::Right},
              }
          ),
          boolean("visible", &A::TabBar::visible),
          boolean("hide_when_single", &A::TabBar::hideWhenSingle),
          integer("max_tabs", 0, 64, &A::TabBar::maxTabs),
          registry::choice(
              "overflow", &A::TabBar::overflow,
              {
                  {.name = "scroll", .value = TabOverflow::Scroll},
                  {.name = "shrink", .value = TabOverflow::Shrink},
              }
          ),
      };
      static const registry::Fields<A> fields{
          integer("border_width", 0, 100, &A::borderWidth),
          integer("outer_border_width", 0, 100, &A::outerBorderWidth),
          boolean("window_edge", &A::windowEdge),
          integer("corner_radius", 0, 100, &A::cornerRadius),
          real("corner_scale", 0.0, 2.0, &A::cornerScale),
          real("ui_scale", 0.5, 2.0, &A::uiScale),
          registry::text("language", &A::language),
          real("drag_opacity", 0.0, 1.0, &A::dragOpacity),
          boolean("prefer_no_csd", &A::preferNoCsd),
          boolean("opaque_fullscreen", &A::opaqueFullscreen),
          registry::choice(
              "scheme", &A::scheme,
              {
                  {.name = "dark", .value = ColorScheme::Dark},
                  {.name = "light", .value = ColorScheme::Light},
              }
          ),
          registry::color("accent", &A::accent),
          real("glass_tint", 0.0, 1.0, &A::glassTint),
          real("glass_blur", 0.0, 1.0, &A::glassBlur),
          real("glass_lens", 0.0, 1.0, &A::glassLens),
          boolean("edge_reflection", &A::edgeReflection),
          real("edge_reflection_strength", 0.0, 1.0, &A::edgeReflectionStrength),
          real("window_glass_tint", 0.0, 1.0, &A::windowGlassTint),
          real("window_glass_blur", 0.0, 1.0, &A::windowGlassBlur),
          boolean("reduce_transparency", &A::reduceTransparency),
          boolean("increase_contrast", &A::increaseContrast),
          boolean("pure_black", &A::pureBlack),
          boolean("reduce_motion", &A::reduceMotion),
          registry::table("blur", &A::blur, blur),
          registry::table("shadow", &A::shadow, shadow),
          registry::table("tab_bar", &A::tabBar, tabBar),
          registry::table("title_bar", &A::titleBar, titleBar),
      };
      return fields;
    }

    const registry::Fields<OverviewSettings>& overviewFields() {
      using registry::boolean;
      using registry::real;
      using O = OverviewSettings;
      static const registry::Fields<O> fields{
          registry::choice(
              "style", &O::style,
              {{"spaces", OverviewStyle::Spaces},
               {"taskview", OverviewStyle::TaskView},
               {"strip", OverviewStyle::Strip},
               {"deck", OverviewStyle::Deck},
               {"grid", OverviewStyle::Grid}}
          ),
          registry::choice(
              "titles", &O::titles, {{"hover", OverviewTitles::Hover}, {"always", OverviewTitles::Always}}
          ),
          real("zoom", 0.1, 0.75, &O::zoom),
          real("scroll_factor_horizontal", 0.1, 10.0, &O::scrollFactorHorizontal),
          real("scroll_factor_vertical", 0.1, 10.0, &O::scrollFactorVertical),
          boolean("background_blur", &O::backgroundBlur),
          boolean("workspace_wallpaper", &O::workspaceWallpaper),
      };
      return fields;
    }

    // A compositor action, as a keybind names it. Scratchpads it names must already be declared.
    std::optional<Keybind> parseActionKey(const toml::node& node, const std::string& path, const Config& loaded) {
      const auto value = node.value<std::string>();
      if (!value) {
        warnAt(node.source(), "{} must be a string", path);
        return std::nullopt;
      }
      Keybind bind;
      if (!parseAction(*value, bind)) {
        warnAt(node.source(), R"(invalid {} "{}")", path, *value);
        return std::nullopt;
      }
      if (const auto invalid =
              scratchpadSelectorError(loaded, bind).or_else([&] { return effectActionError(loaded, bind); })) {
        warnAt(node.source(), "ignoring {} ({})", path, *invalid);
        return std::nullopt;
      }
      return bind;
    }

    const registry::Fields<HotCornersSettings>& hotCornerFields() {
      using Corners = HotCornersSettings;
      using Corner = HotCornerSettings;
      static const registry::Fields<Corner> corner{
          registry::boolean("enabled", &Corner::enabled),
          registry::integer("delay_ms", 0, 10000, &Corner::delayMs),
          registry::custom<Corner>(
              "action", registry::KeyDescription("string").withFormat("action"),
              [](const toml::node& node, const std::string& path, Corner& target, registry::ReadContext& context) {
                if (auto bind = parseActionKey(node, path, context.loaded)) {
                  target.action = std::move(*bind);
                }
              }
          ),
      };
      // Corners are ordered top-left, top-right, bottom-left, bottom-right.
      static const registry::Fields<Corners> fields{
          registry::table<Corners>(
              "top_left", [](auto& c) -> auto& { return c.corners[0]; }, corner
          ),
          registry::table<Corners>(
              "top_right", [](auto& c) -> auto& { return c.corners[1]; }, corner
          ),
          registry::table<Corners>(
              "bottom_left", [](auto& c) -> auto& { return c.corners[2]; }, corner
          ),
          registry::table<Corners>("bottom_right", [](auto& c) -> auto& { return c.corners[3]; }, corner),
      };
      return fields;
    }

    using Gesture = GestureSettings;

    template <std::size_t Index> registry::Field<Gesture> gestureAction(std::string_view key) {
      return registry::custom<Gesture>(
          key, registry::KeyDescription("string").withFormat("action"),
          [](const toml::node& node, const std::string& path, Gesture& target, registry::ReadContext& context) {
            if (auto bind = parseActionKey(node, path, context.loaded)) {
              target.actions[Index] = std::move(*bind);
            }
          }
      );
    }

    // `first` and `second` name the two ways the fingers can go, in the order of Gesture::actions.
    registry::Fields<Gesture>
    gestureFields(registry::Choices<GestureUse> uses, std::string_view first, std::string_view second) {
      return {
          registry::choice("use", &Gesture::use, std::move(uses)),
          gestureAction<0>(first),
          gestureAction<1>(second),
          registry::boolean("repeat", &Gesture::repeat),
      };
    }

    const registry::Fields<GesturesSettings>& gesturesFields() {
      using G = GesturesSettings;
      // The overview rises and falls with the fingers, so a sideways swipe can only open it as an action.
      static const registry::Fields<Gesture> horizontal = gestureFields(
          {{"auto", GestureUse::Auto},
           {"workspaces", GestureUse::Workspaces},
           {"windows", GestureUse::Windows},
           {"actions", GestureUse::Actions},
           {"none", GestureUse::None}},
          "left", "right"
      );
      static const registry::Fields<Gesture> vertical = gestureFields(
          {{"auto", GestureUse::Auto},
           {"workspaces", GestureUse::Workspaces},
           {"windows", GestureUse::Windows},
           {"overview", GestureUse::Overview},
           {"actions", GestureUse::Actions},
           {"none", GestureUse::None}},
          "up", "down"
      );
      static const registry::Fields<Gesture> pinch = gestureFields(
          {{"auto", GestureUse::Auto},
           {"overview", GestureUse::Overview},
           {"actions", GestureUse::Actions},
           {"none", GestureUse::None}},
          "in", "out"
      );
      static const registry::Fields<G> fields{
          registry::table("three_horizontal", &G::threeHorizontal, horizontal),
          registry::table("three_vertical", &G::threeVertical, vertical),
          registry::table("four_horizontal", &G::fourHorizontal, horizontal),
          registry::table("four_vertical", &G::fourVertical, vertical),
          registry::table("four_pinch", &G::fourPinch, pinch),
      };
      return fields;
    }

    const registry::Fields<ScreenCornersSettings>& screenCornerFields() {
      using C = ScreenCornersSettings;
      static const registry::Fields<C> fields{
          registry::boolean("enabled", &C::enabled),
          registry::integer("size", 1, 100, &C::size),
      };
      return fields;
    }

    const registry::Fields<WorkspacesSettings>& workspaceSettingFields() {
      using W = WorkspacesSettings;
      static const registry::Fields<W> fields{
          registry::boolean("back_and_forth", &W::backAndForth),
          registry::boolean("empty_above", &W::emptyAbove),
      };
      return fields;
    }

    const registry::Fields<ScreenCastSettings>& screenCastFields() {
      using S = ScreenCastSettings;
      static const registry::Fields<S> fields{
          registry::boolean("disable_dynamic_confirmation", &S::disableDynamicConfirmation),
      };
      return fields;
    }

    const registry::Fields<GeneralSettings>& generalFields() {
      using registry::boolean;
      using G = GeneralSettings;
      static const registry::Fields<G> fields{
          registry::choice(
              "mod_key", &G::modKey,
              {
                  {.name = "Super", .value = ModifierKey::Super},
                  {.name = "Logo", .value = ModifierKey::Super, .alias = true},
                  {.name = "Win", .value = ModifierKey::Super, .alias = true},
                  {.name = "Alt", .value = ModifierKey::Alt},
                  {.name = "Ctrl", .value = ModifierKey::Control},
                  {.name = "Control", .value = ModifierKey::Control, .alias = true},
                  {.name = "Shift", .value = ModifierKey::Shift},
              },
              registry::Case::Fold
          ),
          boolean("xwayland", &G::xwayland),
          boolean("developer_diagnostics", &G::developerDiagnostics),
          custom<G>(
              "xwayland_native_resolution", registry::KeyDescription("enum").withValues({"off", "on", "games"}),
              [](const toml::node& node, const std::string& path, G& target, registry::ReadContext&) {
                if (const auto flag = node.value_exact<bool>()) {
                  target.xwaylandNativeResolution = *flag ? XwaylandResolution::On : XwaylandResolution::Off;
                } else if (const auto word = node.value<std::string_view>(); word == "games") {
                  target.xwaylandNativeResolution = XwaylandResolution::Games;
                } else if (word == "on" || word == "off") {
                  target.xwaylandNativeResolution = word == "on" ? XwaylandResolution::On : XwaylandResolution::Off;
                } else {
                  warnAt(node.source(), "ignoring {} (expected \"games\", \"on\" or \"off\")", path);
                }
              },
              [](const G& general) -> nlohmann::ordered_json {
                switch (general.xwaylandNativeResolution) {
                case XwaylandResolution::Off: return "off";
                case XwaylandResolution::On: return "on";
                case XwaylandResolution::Games: break;
                }
                return "games";
              }
          ),
          boolean("xwayland_xsettings", &G::xwaylandXsettings),
          boolean("focus_on_activate", &G::focusOnActivate),
          boolean("attach_modal_dialogs", &G::attachModalDialogs),
          boolean("honor_restored_maximize", &G::honorRestoredMaximize),
          boolean("freeze_background_apps", &G::freezeBackgroundApps),
          boolean("freeze_hidden_apps", &G::freezeHiddenApps),
          boolean("optimize_background_apps", &G::optimizeBackgroundApps),
          registry::strings("autostart", &G::autostart),
      };
      return fields;
    }

    void readEnvironmentVariables(Section& s, EnvironmentSettings& environment) {
      std::vector<std::pair<std::string, std::string>> parsed;
      parsed.reserve(s.table().size());
      for (const auto& [key, value] : s.table()) {
        const auto entry = value.value<std::string>();
        if (!entry) {
          warnAt(value.source(), "ignoring environment.{} (expected string)", key.str());
          continue;
        }
        if (!isEnvironmentVariableName(key.str())) {
          warnAt(key.source(), R"(ignoring environment key "{}" (expected [A-Za-z_][A-Za-z0-9_]*))", key.str());
          continue;
        }
        if (std::ranges::find(kReservedEnvironmentNames, key.str()) != kReservedEnvironmentNames.end()) {
          warnAt(key.source(), "ignoring environment.{} (reserved by Andromeda)", key.str());
          continue;
        }
        if (entry->contains('\0')) {
          warnAt(value.source(), "ignoring environment.{} (value contains NUL)", key.str());
          continue;
        }
        parsed.emplace_back(std::string(key.str()), *entry);
      }
      environment.variables = std::move(parsed);
    }

    const registry::Fields<EventSettings>& eventFields() {
      using E = EventSettings;
      static const registry::Fields<E> fields{
          registry::text("lid_close", &E::lidClose),
          registry::text("lid_open", &E::lidOpen),
      };
      return fields;
    }

  } // namespace

  namespace {
    constexpr std::array<std::pair<std::string_view, TitleBarButton>, kTitleBarButtonCount> kTitleBarButtonNames{{
        {"minimize", TitleBarButton::Minimize},
        {"maximize", TitleBarButton::Maximize},
        {"close", TitleBarButton::Close},
    }};
  } // namespace

  std::vector<std::string_view> titleBarButtonNames() {
    return kTitleBarButtonNames | std::views::keys | std::ranges::to<std::vector>();
  }

  std::optional<std::vector<TitleBarButton>> parseTitleBarButtons(const toml::node& node, const std::string& path) {
    const std::vector<std::string_view> names = titleBarButtonNames();
    const auto* array = node.as_array();
    if (array == nullptr) {
      warnAt(node.source(), "ignoring {} (expected an array of {})", path, registry::quotedList(names));
      return std::nullopt;
    }
    std::vector<TitleBarButton> buttons;
    for (const toml::node& entry : *array) {
      const auto* value = entry.as_string();
      const auto found = value != nullptr
          ? std::ranges::find(kTitleBarButtonNames, value->get(), &std::pair<std::string_view, TitleBarButton>::first)
          : kTitleBarButtonNames.end();
      if (found == kTitleBarButtonNames.end()) {
        warnAt(entry.source(), "ignoring {} entry (expected {})", path, registry::quotedList(names));
        continue;
      }
      if (std::ranges::contains(buttons, found->second)) {
        warnAt(entry.source(), R"(ignoring repeated {} entry "{}")", path, found->first);
        continue;
      }
      buttons.push_back(found->second);
    }
    return buttons;
  }

  nlohmann::ordered_json titleBarButtonsJson(const std::vector<TitleBarButton>& buttons) {
    nlohmann::ordered_json names = nlohmann::ordered_json::array();
    for (const TitleBarButton button : buttons) {
      names.push_back(kTitleBarButtonNames[static_cast<size_t>(button)].first);
    }
    return names;
  }

  registry::Field<Config> colorsTable() { return registry::table("colors", &Config::colors, colorFields()); }

  registry::Field<Config> appearanceTable() {
    return registry::table("appearance", &Config::appearance, appearanceFields());
  }

  registry::Field<Config> overviewTable() { return registry::table("overview", &Config::overview, overviewFields()); }

  registry::Field<Config> hotCornersTable() {
    return registry::table("hot_corners", &Config::hotCorners, hotCornerFields());
  }

  registry::Field<Config> gesturesTable() { return registry::table("gestures", &Config::gestures, gesturesFields()); }

  registry::Field<Config> screenCornersTable() {
    return registry::table("screen_corners", &Config::screenCorners, screenCornerFields());
  }

  registry::Field<Config> generalTable() { return registry::table("general", &Config::general, generalFields()); }

  registry::Field<Config> environmentTable() {
    return registry::map<Config>(
        "environment", registry::KeyDescription("string"),
        [](Section& s, Config& c, registry::ReadContext&) { readEnvironmentVariables(s, c.environment); }, {}, "table"
    );
  }

  registry::Field<Config> eventsTable() { return registry::table("events", &Config::events, eventFields()); }

  registry::Field<Config> workspaceSettingsTable() {
    return registry::table("workspaces", &Config::workspaces, workspaceSettingFields());
  }

  registry::Field<Config> screencastTable() {
    return registry::table("screencast", &Config::screenCast, screenCastFields());
  }

} // namespace andromeda
