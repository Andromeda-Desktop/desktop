#include "config/managed_settings.h"

#include "andromeda_data_dir.h"
#include "config/config_registry.h"
#include "config/generated_file.h"
#include "config/keybind_parse.h"
#include "config/resolve.h"
#include "config/store.h"
#include "config/value_parse.h"
#include "config/window_rule_settings.h"
#include "protocols/glass_material.h"
#include "protocols/setup_layer.h"
#include "protocols/xdg_dirs.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <format>
#include <functional>
#include <map>
#include <sstream>
#include <vector>

namespace andromeda {

  namespace {

    constexpr std::string_view kHeader = "# Written by Andromeda when settings are changed from a settings app.\n"
                                         "# Loaded after config.toml and its includes, so these values win.\n\n";

    enum class Kind : uint8_t { Bool, Int, Real, Choice, Layout, Text, Color, Action };

    // In ZoomStyle's and ZoomPointer's order.
    constexpr std::array<std::string_view, 2> kZoomStyles = {"full", "lens"};
    constexpr std::array<std::string_view, 3> kZoomPointers = {"centred", "edge", "proportional"};
    constexpr std::array<std::string_view, 3> kDragToggle = {"none", "floating", "pinned"};
    constexpr std::array<std::string_view, 2> kTrackLayout = {"global", "window"};
    constexpr std::array<std::string_view, 2> kAccel = {"flat", "adaptive"};
    constexpr std::array<std::string_view, 2> kClickMethod = {"button_areas", "clickfinger"};
    constexpr std::array<std::string_view, 2> kTapMap = {"left_right_middle", "left_middle_right"};
    constexpr std::array<std::string_view, 3> kDragLock = {"off", "timeout", "sticky"};
    constexpr std::array<std::string_view, 2> kScheme = {"dark", "light"};
    constexpr std::array<std::string_view, 5> kButtons = {
        "MouseLeft", "MouseRight", "MouseMiddle", "MouseBack", "MouseForward",
    };

    std::string text(bool value) { return value ? "true" : "false"; }
    std::string text(int value) { return std::to_string(value); }
    std::string text(double value) { return std::format("{:g}", value); }
    template <typename T> std::string text(const std::optional<T>& value) { return value ? text(*value) : ""; }

    std::string text(const std::optional<AccelProfile>& profile) {
      if (!profile) {
        return "";
      }
      switch (profile->kind) {
      case AccelProfile::Kind::Flat:
        return "flat";
      case AccelProfile::Kind::Adaptive:
        return "adaptive";
      case AccelProfile::Kind::Custom:
        return "custom";
      }
      return "";
    }

    std::string text(const std::optional<ClickMethod>& method) {
      if (!method) {
        return "";
      }
      return *method == ClickMethod::ButtonAreas ? "button_areas" : "clickfinger";
    }

    std::string text(const std::optional<DragLock>& lock) {
      return lock ? std::string(kDragLock[static_cast<size_t>(*lock)]) : "";
    }

    std::string text(const std::optional<TapButtonMap>& map) {
      if (!map) {
        return "";
      }
      return *map == TapButtonMap::LeftRightMiddle ? "left_right_middle" : "left_middle_right";
    }

    constexpr std::array<std::string_view, 5> kWindowsInStyles = {"popin", "zoom", "slide", "fade", "none"};
    constexpr std::array<std::string_view, 4> kWindowsOutStyles = {"fade", "slide", "popin", "zoom"};
    constexpr std::array<std::string_view, 4> kLayoutModes = {"scrolling", "dwindle", "master", "floating"};
    constexpr std::array<std::string_view, 3> kCenterFocused = {"never", "always", "on_overflow"};
    constexpr std::array<std::string_view, 3> kMasterPositions = {"left", "right", "center"};
    constexpr std::array<std::string_view, 4> kModKeys = {"Super", "Alt", "Ctrl", "Shift"};

    // Enumerators and choice arrays share their order.
    constexpr std::array<std::string_view, 5> kOverviewStyles = {"spaces", "taskview", "strip", "deck", "grid"};
    std::string text(OverviewStyle style) { return std::string(kOverviewStyles[static_cast<size_t>(style)]); }
    constexpr std::array<std::string_view, 2> kOverviewTitles = {"hover", "always"};
    std::string text(OverviewTitles titles) { return std::string(kOverviewTitles[static_cast<size_t>(titles)]); }
    constexpr std::array<std::string_view, 3> kTitleBarStyles = {"andromeda", "macos", "windows"};
    std::string text(TitleBarStyle style) { return std::string(kTitleBarStyles[static_cast<size_t>(style)]); }
    constexpr std::array<std::string_view, 2> kButtonSides = {"left", "right"};
    // In TitleBarMode order.
    constexpr std::array<std::string_view, 5> kTitleBarModes = {"on", "negotiated", "forced", "off", "auto"};
    std::string text(TitleBarMode mode) { return std::string(kTitleBarModes[static_cast<size_t>(mode)]); }
    std::string text(TitleBarButtonSide side) { return std::string(kButtonSides[static_cast<size_t>(side)]); }
    std::string text(LayoutMode mode) { return std::string(kLayoutModes[static_cast<size_t>(mode)]); }
    std::string text(CenterFocusedColumn center) { return std::string(kCenterFocused[static_cast<size_t>(center)]); }
    // Unset keeps the runtime default (Super on hardware, Alt nested), which has no fixed text.
    std::string text(const std::optional<ModifierKey>& key) {
      return key ? std::string(kModKeys[static_cast<size_t>(*key)]) : "";
    }
    std::string text(MasterPosition position) { return std::string(kMasterPositions[static_cast<size_t>(position)]); }

    std::string text(const std::optional<Keybind>& action) { return action ? formatAction(*action) : ""; }

    // In GestureUse order. The overview follows fingers that move up and down or pinch, never sideways.
    constexpr std::array<std::string_view, 6> kGestureUses = {"auto",     "workspaces", "windows",
                                                              "overview", "actions",    "none"};
    constexpr std::array<std::string_view, 5> kSidewaysUses = {"auto", "workspaces", "windows", "actions", "none"};
    constexpr std::array<std::string_view, 4> kPinchUses = {"auto", "overview", "actions", "none"};
    std::string text(GestureUse use) { return std::string(kGestureUses[static_cast<size_t>(use)]); }

    std::string text(WindowDragToggle toggle) { return std::string(kDragToggle[static_cast<size_t>(toggle)]); }
    std::string text(TrackLayout track) { return track == TrackLayout::Global ? "global" : "window"; }
    std::string text(ColorScheme scheme) { return std::string(kScheme[static_cast<size_t>(scheme)]); }
    std::string text(const std::optional<std::array<float, 4>>& color) {
      return color ? registry::formatColor(*color) : "";
    }

    std::string scrollFactorText(const std::optional<InputSettings::Touchpad::ScrollFactor>& factor) {
      if (!factor) {
        return "";
      }
      return text(factor->horizontal ? factor->horizontal : factor->vertical);
    }

    std::string buttonText(const std::optional<uint32_t>& button) {
      const char* name = button ? mouseButtonName(*button) : nullptr;
      return name != nullptr ? name : "";
    }

    struct Spec {
      std::string_view key;
      Kind kind;
      double min = 0.0;
      double max = 0.0;
      std::span<const std::string_view> choices{};
      std::string (*get)(const Config&) = nullptr;
      bool isVolatile = false; // applied and sent to subscribers, never written to the settings file
      bool shellMirror = false; // the shell's runtime layer writes it; a base set is refused (AR6)
    };

    // Every entry maps to a key the config reader accepts; the ranges repeat the reader's own.
    const std::array kSpecs = {
        Spec{
            "input.middle_click_paste",
            Kind::Bool,
            0,
            0,
            {},
            [](const Config& c) { return text(c.input.middleClickPaste); }
        },
        Spec{
            "input.mac_edit_shortcuts",
            Kind::Bool,
            0,
            0,
            {},
            [](const Config& c) { return text(c.input.macEditShortcuts); }
        },
        Spec{
            "input.window_drag_toggle", Kind::Choice, 0, 0, kDragToggle,
            [](const Config& c) { return text(c.input.windowDragToggle); }
        },
        Spec{"input.keyboard.layout", Kind::Layout, 0, 0, {}, [](const Config& c) { return c.input.keyboard.layout; }},
        Spec{
            "input.keyboard.variant", Kind::Layout, 0, 0, {}, [](const Config& c) { return c.input.keyboard.variant; }
        },
        Spec{
            "input.keyboard.options", Kind::Layout, 0, 0, {}, [](const Config& c) { return c.input.keyboard.options; }
        },
        Spec{
            "input.keyboard.repeat_rate",
            Kind::Int,
            0,
            1000,
            {},
            [](const Config& c) { return text(c.input.keyboard.repeatRate); }
        },
        Spec{
            "input.keyboard.repeat_delay",
            Kind::Int,
            0,
            10000,
            {},
            [](const Config& c) { return text(c.input.keyboard.repeatDelay); }
        },
        Spec{
            "input.keyboard.numlock_toggle",
            Kind::Bool,
            0,
            0,
            {},
            [](const Config& c) { return text(c.input.keyboard.numlockToggle); }
        },
        Spec{
            "input.keyboard.track_layout", Kind::Choice, 0, 0, kTrackLayout,
            [](const Config& c) { return text(c.input.keyboard.trackLayout); }
        },
        Spec{"input.touchpad.tap", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.input.touchpad.tap); }},
        Spec{
            "input.touchpad.natural_scroll",
            Kind::Bool,
            0,
            0,
            {},
            [](const Config& c) { return text(c.input.touchpad.naturalScroll); }
        },
        Spec{
            "input.touchpad.natural_swipe",
            Kind::Bool,
            0,
            0,
            {},
            [](const Config& c) { return text(c.input.touchpad.naturalSwipe); }
        },
        Spec{
            "input.touchpad.tap_and_drag",
            Kind::Bool,
            0,
            0,
            {},
            [](const Config& c) { return text(c.input.touchpad.tapAndDrag.value_or(true)); }
        },
        Spec{
            "input.touchpad.drag_lock", Kind::Choice, 0, 0, kDragLock,
            [](const Config& c) { return text(c.input.touchpad.dragLock); }
        },
        Spec{
            "input.touchpad.enabled", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.input.touchpad.enabled); }
        },
        Spec{"input.touch.enabled", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.input.touch.enabled); }},
        Spec{"input.accessibility.sticky_keys", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.input.accessibility.stickyKeys); }},
        Spec{"input.accessibility.sticky_keys_off_on_chord", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.input.accessibility.stickyKeysOffOnChord); }},
        Spec{"input.accessibility.slow_keys", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.input.accessibility.slowKeys); }},
        Spec{"input.accessibility.slow_keys_delay", Kind::Int, 100, 2000, {}, [](const Config& c) { return text(c.input.accessibility.slowKeysDelayMs); }},
        Spec{"input.accessibility.bounce_keys", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.input.accessibility.bounceKeys); }},
        Spec{"input.accessibility.bounce_keys_delay", Kind::Int, 50, 1000, {}, [](const Config& c) { return text(c.input.accessibility.bounceKeysDelayMs); }},
        Spec{"input.accessibility.mouse_keys", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.input.accessibility.mouseKeys); }},
        Spec{"input.accessibility.mouse_keys_speed", Kind::Real, 0.1, 1.0, {}, [](const Config& c) { return text(c.input.accessibility.mouseKeysSpeed); }},
        Spec{"input.accessibility.accessibility_shortcuts", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.input.accessibility.accessibilityShortcuts); }},
        Spec{"input.accessibility.hover_click", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.input.accessibility.hoverClick); }},
        Spec{"input.accessibility.hover_click_delay", Kind::Int, 400, 3000, {}, [](const Config& c) { return text(c.input.accessibility.hoverClickDelayMs); }},
        Spec{"input.accessibility.large_text", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.input.accessibility.largeText); }},
        Spec{"input.accessibility.screen_reader", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.input.accessibility.screenReader); }},
        Spec{"input.accessibility.zoom", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.input.accessibility.zoom.enabled); }},
        Spec{"input.accessibility.zoom_level", Kind::Real, ZoomSettings::kMinLevel, ZoomSettings::kMaxLevel, {}, [](const Config& c) { return text(c.input.accessibility.zoom.level); }},
        Spec{"input.accessibility.zoom_style", Kind::Choice, 0, 0, kZoomStyles, [](const Config& c) { return std::string(kZoomStyles[static_cast<size_t>(c.input.accessibility.zoom.style)]); }},
        Spec{"input.accessibility.zoom_pointer", Kind::Choice, 0, 0, kZoomPointers, [](const Config& c) { return std::string(kZoomPointers[static_cast<size_t>(c.input.accessibility.zoom.pointer)]); }},
        Spec{"input.accessibility.zoom_follow_caret", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.input.accessibility.zoom.followCaret); }},
        Spec{"input.accessibility.zoom_follow_focus", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.input.accessibility.zoom.followFocus); }},
        Spec{
            "input.snap_layouts_hover", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.input.snapLayoutsHover); }
        },
        Spec{"input.snap_groups", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.input.snapGroups); }},
        Spec{
            "input.window_snapping",
            Kind::Bool,
            0,
            0,
            {},
            [](const Config& c) { return text(c.input.windowSnapping); }
        },
        Spec{
            "input.touchpad.left_handed",
            Kind::Bool,
            0,
            0,
            {},
            [](const Config& c) { return text(c.input.touchpad.leftHanded); }
        },
        Spec{
            "input.touchpad.accel_profile", Kind::Choice, 0, 0, kAccel,
            [](const Config& c) { return text(c.input.touchpad.accelProfile); }
        },
        Spec{
            "input.touchpad.sensitivity",
            Kind::Real,
            -1.0,
            1.0,
            {},
            [](const Config& c) { return text(c.input.touchpad.sensitivity); }
        },
        Spec{
            "input.touchpad.scroll_factor",
            Kind::Real,
            0.1,
            10.0,
            {},
            [](const Config& c) { return scrollFactorText(c.input.touchpad.scrollFactor); }
        },
        Spec{
            "input.touchpad.disable_while_typing",
            Kind::Bool,
            0,
            0,
            {},
            [](const Config& c) { return text(c.input.touchpad.disableWhileTyping); }
        },
        Spec{
            "input.touchpad.disable_on_external_mouse",
            Kind::Bool,
            0,
            0,
            {},
            [](const Config& c) { return text(c.input.touchpad.disableOnExternalMouse); }
        },
        Spec{
            "input.touchpad.click_method", Kind::Choice, 0, 0, kClickMethod,
            [](const Config& c) { return text(c.input.touchpad.clickMethod); }
        },
        Spec{
            "input.touchpad.tap_button_map", Kind::Choice, 0, 0, kTapMap,
            [](const Config& c) { return text(c.input.touchpad.tapButtonMap); }
        },
        Spec{
            "input.mouse.natural_scroll",
            Kind::Bool,
            0,
            0,
            {},
            [](const Config& c) { return text(c.input.mouse.naturalScroll); }
        },
        Spec{
            "input.mouse.left_handed",
            Kind::Bool,
            0,
            0,
            {},
            [](const Config& c) { return text(c.input.mouse.leftHanded); }
        },
        Spec{
            "input.mouse.accel_profile", Kind::Choice, 0, 0, kAccel,
            [](const Config& c) { return text(c.input.mouse.accelProfile); }
        },
        Spec{
            "input.mouse.sensitivity",
            Kind::Real,
            -1.0,
            1.0,
            {},
            [](const Config& c) { return text(c.input.mouse.sensitivity); }
        },
        Spec{
            "input.mouse.scroll_button", Kind::Choice, 0, 0, kButtons,
            [](const Config& c) { return buttonText(c.input.mouse.scrollButton); }
        },
        Spec{
            "input.mouse.scroll_button_lock",
            Kind::Bool,
            0,
            0,
            {},
            [](const Config& c) { return text(c.input.mouse.scrollButtonLock); }
        },
        Spec{"input.cursor.theme", Kind::Text, 0, 0, {}, [](const Config& c) { return c.input.cursor.theme; }},
        Spec{"input.cursor.size", Kind::Int, 1, 512, {}, [](const Config& c) { return text(c.input.cursor.size); }},
        Spec{
            "input.cursor.hide_when_typing",
            Kind::Bool,
            0,
            0,
            {},
            [](const Config& c) { return text(c.input.cursor.hideWhenTyping); }
        },
        Spec{
            "input.cursor.hide_timeout_ms",
            Kind::Int,
            0,
            3600000,
            {},
            [](const Config& c) { return text(c.input.cursor.hideTimeoutMs); }
        },
        Spec{
            "input.cursor.shake_to_find",
            Kind::Bool,
            0,
            0,
            {},
            [](const Config& c) { return text(c.input.cursor.shakeToFind); }
        },
        Spec{
            "input.cursor.follows_focus",
            Kind::Bool,
            0,
            0,
            {},
            [](const Config& c) { return text(c.input.cursor.followsFocus); }
        },
        Spec{
            "input.cursor.follows_focus_floating",
            Kind::Bool,
            0,
            0,
            {},
            [](const Config& c) { return text(c.input.cursor.followsFocusFloating); }
        },
        Spec{
            "input.focus.follows_mouse",
            Kind::Choice,
            0,
            0,
            kFollowsMouseNames,
            [](const Config& c) {
              return std::string(kFollowsMouseNames[static_cast<size_t>(c.input.focus.followsMouse)]);
            }
        },
        Spec{
            "input.focus.follows_mouse_floating",
            Kind::Bool,
            0,
            0,
            {},
            [](const Config& c) { return text(c.input.focus.followsMouseFloating); }
        },
        Spec{
            "input.focus.follows_mouse_max_scroll",
            Kind::Real,
            0.0,
            100.0,
            {},
            [](const Config& c) { return text(c.input.focus.followsMouseMaxScroll); }
        },
        Spec{
            "input.tablet.enabled", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.input.tablet.enabled); }
        },
        Spec{
            "input.tablet.map_to_output",
            Kind::Text,
            0,
            0,
            {},
            [](const Config& c) { return c.input.tablet.mapToOutput; }
        },
        Spec{"input.tablet.left_handed", Kind::Bool, 0, 0, {}, [](const Config& c) {
               return text(c.input.tablet.leftHanded);
             }},
        Spec{"appearance.border_width", Kind::Int, 0, 100, {}, [](const Config& c) { return text(c.appearance.borderWidth); }},
        Spec{"appearance.outer_border_width", Kind::Int, 0, 100, {}, [](const Config& c) { return text(c.appearance.outerBorderWidth); }},
        Spec{"appearance.corner_radius", Kind::Int, 0, 100, {}, [](const Config& c) { return text(c.appearance.cornerRadius); }},
        Spec{"appearance.corner_scale", Kind::Real, 0.0, 2.0, {}, [](const Config& c) { return text(c.appearance.cornerScale); }, false, true},
        Spec{"appearance.ui_scale", Kind::Real, 0.5, 2.0, {}, [](const Config& c) { return text(c.appearance.uiScale); }, false, true},
        Spec{"appearance.language", Kind::Text, 0, 0, {}, [](const Config& c) { return c.appearance.language; }, false, true},
        Spec{"appearance.title_bar.mode", Kind::Choice, 0, 0, kTitleBarModes, [](const Config& c) {
               return text(c.appearance.titleBar.mode);
             }},
        Spec{"appearance.title_bar.style", Kind::Choice, 0, 0, kTitleBarStyles, [](const Config& c) {
               return text(c.appearance.titleBar.style);
             }},
        Spec{"appearance.title_bar.button_position", Kind::Choice, 0, 0, kButtonSides, [](const Config& c) {
               return text(c.appearance.titleBar.buttonPosition);
             }},
        Spec{"appearance.drag_opacity", Kind::Real, 0.0, 1.0, {}, [](const Config& c) { return text(c.appearance.dragOpacity); }},
        Spec{"appearance.prefer_no_csd", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.appearance.preferNoCsd); }},
        Spec{"appearance.opaque_fullscreen", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.appearance.opaqueFullscreen); }},
        Spec{"appearance.scheme", Kind::Choice, 0, 0, kScheme, [](const Config& c) { return text(c.appearance.scheme); }},
        Spec{"appearance.accent", Kind::Color, 0, 0, {}, [](const Config& c) { return text(c.appearance.accent); }},
        Spec{"appearance.glass_tint", Kind::Real, 0.0, 1.0, {}, [](const Config& c) { return text(c.appearance.glassTint); }},
        Spec{"appearance.glass_blur", Kind::Real, 0.0, 1.0, {}, [](const Config& c) { return text(c.appearance.glassBlur); }},
        Spec{"appearance.glass_lens", Kind::Real, 0.0, 1.0, {}, [](const Config& c) { return text(c.appearance.glassLens); }},
        Spec{"appearance.edge_reflection", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.appearance.edgeReflection); }},
        Spec{"appearance.edge_reflection_strength", Kind::Real, 0.0, 1.0, {}, [](const Config& c) { return text(c.appearance.edgeReflectionStrength); }},
        Spec{"appearance.window_glass_tint", Kind::Real, 0.0, 1.0, {}, [](const Config& c) { return text(c.appearance.windowGlassTint); }},
        Spec{"appearance.window_glass_blur", Kind::Real, 0.0, 1.0, {}, [](const Config& c) { return text(c.appearance.windowGlassBlur); }},
        Spec{"appearance.reduce_transparency", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.appearance.reduceTransparency); }},
        Spec{"appearance.increase_contrast", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.appearance.increaseContrast); }},
        Spec{"appearance.pure_black", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.appearance.pureBlack); }},
        Spec{"appearance.reduce_motion", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.appearance.reduceMotion); }},
        Spec{"appearance.blur.enabled", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.appearance.blur.enabled); }},
        Spec{"appearance.blur.optimized", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.appearance.blur.optimized); }},
        Spec{"appearance.blur.passes", Kind::Int, 0, 8, {}, [](const Config& c) { return text(c.appearance.blur.passes); }},
        Spec{"appearance.blur.radius", Kind::Int, 0, 100, {}, [](const Config& c) { return text(c.appearance.blur.radius); }},
        Spec{"appearance.blur.saturation", Kind::Real, 0.0, 2.0, {}, [](const Config& c) { return text(c.appearance.blur.saturation); }},
        Spec{"appearance.shadow.enabled", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.appearance.shadow.enabled); }},
        Spec{"appearance.shadow.softness", Kind::Int, 0, 200, {}, [](const Config& c) { return text(c.appearance.shadow.softness); }},
        Spec{"appearance.shadow.offset_x", Kind::Int, -200, 200, {}, [](const Config& c) { return text(c.appearance.shadow.offsetX); }},
        Spec{"appearance.shadow.offset_y", Kind::Int, -200, 200, {}, [](const Config& c) { return text(c.appearance.shadow.offsetY); }},
        Spec{"animation.enabled", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.animation.enabled); }},
        Spec{"animation.speed", Kind::Real, 0.05, 4.0, {}, [](const Config& c) { return text(c.animation.speed); }},
        Spec{"animation.duration_ms", Kind::Int, 1, 10000, {}, [](const Config& c) { return text(c.animation.durationMs); }},
        Spec{"animation.windows_in.enabled", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.animation.windowsIn.enabled); }},
        Spec{"animation.windows_out.enabled", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.animation.windowsOut.enabled); }},
        Spec{"animation.windows_move.enabled", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.animation.windowsMove.enabled); }},
        Spec{"animation.workspaces.enabled", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.animation.workspaces.enabled); }},
        Spec{"animation.overview.enabled", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.animation.overview.enabled); }},
        Spec{"animation.scratchpad.enabled", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.animation.scratchpad.enabled); }},
        Spec{"animation.border.enabled", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.animation.border.enabled); }},
        Spec{"animation.dim_unfocused.enabled", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.animation.dimUnfocused.enabled); }},
        Spec{"animation.layers.enabled", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.animation.layers.enabled); }},
        Spec{"animation.windows_in.style", Kind::Choice, 0, 0, kWindowsInStyles, [](const Config& c) { return c.animation.windowsIn.style; }},
        Spec{"animation.windows_out.style", Kind::Choice, 0, 0, kWindowsOutStyles, [](const Config& c) { return c.animation.windowsOut.style; }},
        Spec{"animation.dim_unfocused.dim", Kind::Real, 0.0, 1.0, {}, [](const Config& c) { return text(c.animation.dimUnfocused.dim); }},
        Spec{"layout.mode", Kind::Choice, 0, 0, kLayoutModes, [](const Config& c) { return text(c.layout.mode); }},
        Spec{"layout.gap", Kind::Int, 0, 500, {}, [](const Config& c) { return text(c.layout.gap); }},
        Spec{"layout.scrolling.center_focused", Kind::Choice, 0, 0, kCenterFocused, [](const Config& c) { return text(c.layout.scrolling.centerFocused); }},
        Spec{"layout.scrolling.center_underfull_strip", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.layout.scrolling.centerUnderfullStrip); }},
        Spec{"layout.dwindle.preserve_split", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.layout.dwindle.preserveSplit); }},
        Spec{"layout.master.position", Kind::Choice, 0, 0, kMasterPositions, [](const Config& c) { return text(c.layout.master.position); }},
        Spec{"layout.master.default_width_fraction", Kind::Real, 0.1, 0.9, {}, [](const Config& c) { return text(c.layout.master.defaultWidthFraction); }},
        Spec{"layout.master.new_on_top", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.layout.master.newOnTop); }},
        Spec{"layout.master.new_becomes_master", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.layout.master.newBecomesMaster); }},
        Spec{"workspaces.back_and_forth", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.workspaces.backAndForth); }},
        Spec{"workspaces.empty_above", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.workspaces.emptyAbove); }},
        Spec{"overview.style", Kind::Choice, 0, 0, kOverviewStyles, [](const Config& c) { return text(c.overview.style); }},
        Spec{"overview.titles", Kind::Choice, 0, 0, kOverviewTitles, [](const Config& c) { return text(c.overview.titles); }},
        Spec{"overview.zoom", Kind::Real, 0.1, 0.75, {}, [](const Config& c) { return text(c.overview.zoom); }},
        Spec{"overview.background_blur", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.overview.backgroundBlur); }},
        Spec{"overview.workspace_wallpaper", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.overview.workspaceWallpaper); }},
        Spec{"general.developer_diagnostics", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.general.developerDiagnostics); }},
        Spec{"general.focus_on_activate", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.general.focusOnActivate); }},
        Spec{"general.freeze_background_apps", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.general.freezeBackgroundApps); }},
        Spec{"general.freeze_hidden_apps", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.general.freezeHiddenApps); }},
        Spec{"general.optimize_background_apps", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.general.optimizeBackgroundApps); }},
        Spec{"screen_corners.enabled", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.screenCorners.enabled); }},
        Spec{"screen_corners.size", Kind::Int, 1, 100, {}, [](const Config& c) { return text(c.screenCorners.size); }},
        Spec{"hot_corners.top_left.enabled", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.hotCorners.corners[0].enabled); }},
        Spec{"hot_corners.top_left.delay_ms", Kind::Int, 0, 10000, {}, [](const Config& c) { return text(c.hotCorners.corners[0].delayMs); }},
        Spec{"hot_corners.top_left.action", Kind::Action, 0, 0, {}, [](const Config& c) { return text(c.hotCorners.corners[0].action); }},
        Spec{"hot_corners.top_right.enabled", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.hotCorners.corners[1].enabled); }},
        Spec{"hot_corners.top_right.delay_ms", Kind::Int, 0, 10000, {}, [](const Config& c) { return text(c.hotCorners.corners[1].delayMs); }},
        Spec{"hot_corners.top_right.action", Kind::Action, 0, 0, {}, [](const Config& c) { return text(c.hotCorners.corners[1].action); }},
        Spec{"hot_corners.bottom_left.enabled", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.hotCorners.corners[2].enabled); }},
        Spec{"hot_corners.bottom_left.delay_ms", Kind::Int, 0, 10000, {}, [](const Config& c) { return text(c.hotCorners.corners[2].delayMs); }},
        Spec{"hot_corners.bottom_left.action", Kind::Action, 0, 0, {}, [](const Config& c) { return text(c.hotCorners.corners[2].action); }},
        Spec{"hot_corners.bottom_right.enabled", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.hotCorners.corners[3].enabled); }},
        Spec{"hot_corners.bottom_right.delay_ms", Kind::Int, 0, 10000, {}, [](const Config& c) { return text(c.hotCorners.corners[3].delayMs); }},
        Spec{"hot_corners.bottom_right.action", Kind::Action, 0, 0, {}, [](const Config& c) { return text(c.hotCorners.corners[3].action); }},
        Spec{"gestures.three_horizontal.use", Kind::Choice, 0, 0, kSidewaysUses, [](const Config& c) { return text(c.gestures.threeHorizontal.use); }},
        Spec{"gestures.three_horizontal.left", Kind::Action, 0, 0, {}, [](const Config& c) { return text(c.gestures.threeHorizontal.actions[0]); }},
        Spec{"gestures.three_horizontal.right", Kind::Action, 0, 0, {}, [](const Config& c) { return text(c.gestures.threeHorizontal.actions[1]); }},
        Spec{"gestures.three_horizontal.repeat", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.gestures.threeHorizontal.repeat); }},
        Spec{"gestures.three_vertical.use", Kind::Choice, 0, 0, kGestureUses, [](const Config& c) { return text(c.gestures.threeVertical.use); }},
        Spec{"gestures.three_vertical.up", Kind::Action, 0, 0, {}, [](const Config& c) { return text(c.gestures.threeVertical.actions[0]); }},
        Spec{"gestures.three_vertical.down", Kind::Action, 0, 0, {}, [](const Config& c) { return text(c.gestures.threeVertical.actions[1]); }},
        Spec{"gestures.three_vertical.repeat", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.gestures.threeVertical.repeat); }},
        Spec{"gestures.four_horizontal.use", Kind::Choice, 0, 0, kSidewaysUses, [](const Config& c) { return text(c.gestures.fourHorizontal.use); }},
        Spec{"gestures.four_horizontal.left", Kind::Action, 0, 0, {}, [](const Config& c) { return text(c.gestures.fourHorizontal.actions[0]); }},
        Spec{"gestures.four_horizontal.right", Kind::Action, 0, 0, {}, [](const Config& c) { return text(c.gestures.fourHorizontal.actions[1]); }},
        Spec{"gestures.four_horizontal.repeat", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.gestures.fourHorizontal.repeat); }},
        Spec{"gestures.four_vertical.use", Kind::Choice, 0, 0, kGestureUses, [](const Config& c) { return text(c.gestures.fourVertical.use); }},
        Spec{"gestures.four_vertical.up", Kind::Action, 0, 0, {}, [](const Config& c) { return text(c.gestures.fourVertical.actions[0]); }},
        Spec{"gestures.four_vertical.down", Kind::Action, 0, 0, {}, [](const Config& c) { return text(c.gestures.fourVertical.actions[1]); }},
        Spec{"gestures.four_vertical.repeat", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.gestures.fourVertical.repeat); }},
        Spec{"gestures.four_pinch.use", Kind::Choice, 0, 0, kPinchUses, [](const Config& c) { return text(c.gestures.fourPinch.use); }},
        Spec{"gestures.four_pinch.in", Kind::Action, 0, 0, {}, [](const Config& c) { return text(c.gestures.fourPinch.actions[0]); }},
        Spec{"gestures.four_pinch.out", Kind::Action, 0, 0, {}, [](const Config& c) { return text(c.gestures.fourPinch.actions[1]); }},
        Spec{"gestures.four_pinch.repeat", Kind::Bool, 0, 0, {}, [](const Config& c) { return text(c.gestures.fourPinch.repeat); }},
        Spec{"general.mod_key", Kind::Choice, 0, 0, kModKeys, [](const Config& c) { return text(c.general.modKey); }},
        Spec{"power.on_battery", Kind::Bool, 0, 0, {}, [](const Config&) { return std::string("false"); }, true},
    };

    // Keys the settings file and the config reader know; volatile keys are in neither.
    const std::vector<std::string_view> kKeys = [] {
      std::vector<std::string_view> keys;
      for (const Spec& spec : kSpecs) {
        if (!spec.isVolatile) {
          keys.push_back(spec.key);
        }
      }
      return keys;
    }();

    const std::vector<std::string_view> kVolatileKeys = [] {
      std::vector<std::string_view> keys;
      for (const Spec& spec : kSpecs) {
        if (spec.isVolatile) {
          keys.push_back(spec.key);
        }
      }
      return keys;
    }();

    std::map<std::string, std::string, std::less<>> volatileValues;
    std::string runtimeOverlay;

    const Spec* findSpec(std::string_view key) {
      const auto it = std::ranges::find(kSpecs, key, &Spec::key);
      return it != kSpecs.end() ? &*it : nullptr;
    }

    // XKB layout, variant, and option names: lowercase words joined by the separators XKB uses.
    bool isXkbList(std::string_view text) {
      return text.size() <= 256 && std::ranges::all_of(text, [](char c) {
               return (c >= 'a' && c <= 'z')
                   || (c >= '0' && c <= '9')
                   || c == '_'
                   || c == ','
                   || c == ':'
                   || c == '+'
                   || c == '-'
                   || c == '('
                   || c == ')';
             });
    }

    bool isPlainText(std::string_view text) {
      return text.size() <= 256
          && std::ranges::none_of(text, [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7F; });
    }

    std::vector<std::string_view> splitKey(std::string_view key) {
      std::vector<std::string_view> parts;
      for (size_t start = 0;;) {
        const size_t dot = key.find('.', start);
        parts.push_back(key.substr(start, dot - start));
        if (dot == std::string_view::npos) {
          return parts;
        }
        start = dot + 1;
      }
    }

    constexpr std::array<std::string_view, 4> kWorkspaceLayoutModes{"scrolling", "dwindle", "master", "floating"};

    // Replaces the [[workspace]] index = `index` rule with one holding only `value` as its layout mode, or drops it.
    void applyWorkspaceLayout(toml::table& root, int64_t index, const ManagedSettingValue& value) {
      if (root["workspace"].as_array() == nullptr) {
        root.insert_or_assign("workspace", toml::array{});
      }
      toml::array& rules = *root["workspace"].as_array();
      for (auto it = rules.begin(); it != rules.end();) {
        const toml::table* rule = it->as_table();
        it = rule != nullptr && (*rule)["index"].value<int64_t>() == index ? rules.erase(it) : it + 1;
      }
      if (const auto* mode = std::get_if<std::string>(&value)) {
        rules.push_back(toml::table{{"index", index}, {"layout", toml::table{{"mode", *mode}}}});
      }
      if (rules.empty()) {
        root.erase("workspace");
      }
    }

    constexpr std::array<std::string_view, 5> kGlassSliders{
        "appearance.glass_tint", "appearance.glass_blur", "appearance.glass_lens", "appearance.window_glass_tint",
        "appearance.window_glass_blur"
    };

    // One value per slider, in kGlassSliders order.
    using GlassValues = std::array<double, kGlassSliders.size()>;

    struct OldGlass {
      glass::OldSettings settings;
      // The sliders the old keys taken from a table stand for.
      std::array<bool, kGlassSliders.size()> replaces{};
    };

    // Removes the old glass keys of `appearance`. One whose value the old reader refused stays, so the config reader
    // still reports it.
    OldGlass takeOldGlass(toml::table& appearance) {
      glass::OldSettings old;
      const auto takeReal = [&](std::string_view key, double& into) {
        const auto number = appearance[key].value<double>();
        if (!number) {
          return false;
        }
        into = std::clamp(*number, 0.0, 1.0);
        appearance.erase(key);
        return true;
      };
      bool style = false;
      if (const auto name = appearance["glass_style"].value<std::string>()) {
        if (const auto parsed = glass::oldStyle(*name)) {
          old.style = *parsed;
          appearance.erase("glass_style");
          style = true;
        }
      }
      const bool liquidTint = takeReal("liquid_tint", old.liquidTint);
      const bool liquidBlur = takeReal("liquid_blur", old.liquidBlur);
      const bool tint = takeReal("glass", old.glass);
      const bool frost = takeReal("frost", old.frost);
      const bool lens = takeReal("liquid", old.liquid);
      const bool tints = style || liquidTint || tint;
      const bool blurs = style || liquidBlur || frost;
      return {.settings = old, .replaces = {tints, blurs, lens, tints, blurs}};
    }

    void fillReplaced(toml::table& appearance, const OldGlass& old, const GlassValues& values) {
      for (std::size_t i = 0; i < kGlassSliders.size(); ++i) {
        const std::string_view leaf = kGlassSliders[i].substr(kGlassSliders[i].find('.') + 1);
        if (old.replaces[i] && !appearance.contains(leaf)) {
          appearance.insert(leaf, values[i]);
        }
      }
    }

    GlassValues glassValues(const Config& config) {
      GlassValues values{};
      for (std::size_t i = 0; i < kGlassSliders.size(); ++i) {
        const std::string text = findSpec(kGlassSliders[i])->get(config);
        std::from_chars(text.data(), text.data() + text.size(), values[i]);
      }
      return values;
    }

    // `running`: what the sliders are now, for the write that retires the old keys of the settings file. Their other
    // inputs can sit in config.toml, so the file alone does not say. Unset for a document that holds no old keys.
    void applySetting(
        toml::table& root, std::string_view key, const ManagedSettingValue& value,
        const std::optional<GlassValues>& running
    ) {
      if (running && std::ranges::find(kGlassSliders, key) != kGlassSliders.end()) {
        if (toml::table* appearance = root["appearance"].as_table()) {
          fillReplaced(*appearance, takeOldGlass(*appearance), *running);
        }
      }
      if (const std::optional<int64_t> index = workspaceLayoutIndex(key)) {
        applyWorkspaceLayout(root, *index, value);
        return;
      }
      const std::vector<std::string_view> parts = splitKey(key);
      toml::table* table = &root;
      for (size_t i = 0; i + 1 < parts.size(); ++i) {
        table = &generatedTable(*table, {parts[i]});
      }
      const std::string_view leaf = parts.back();
      std::visit(
          [&]<typename T>(const T& stored) {
            if constexpr (std::is_same_v<T, std::monostate>) {
              table->erase(leaf);
            } else {
              table->insert_or_assign(leaf, stored);
            }
          },
          value
      );
    }

  } // namespace

  void convertOldGlass(toml::table& root) {
    toml::table* appearance = root["appearance"].as_table();
    if (appearance == nullptr) {
      return;
    }
    const OldGlass old = takeOldGlass(*appearance);
    const glass::Sliders sliders = glass::convert(old.settings);
    fillReplaced(*appearance, old, {sliders.tint, sliders.blur, sliders.lens, sliders.windowTint, sliders.windowBlur});
    if (toml::table* blur = (*appearance)["blur"].as_table(); blur != nullptr) {
      for (const std::string_view key : {"noise", "brightness", "contrast"}) {
        blur->erase(key);
      }
    }
  }

  std::span<const std::string_view> managedSettingKeys() { return kKeys; }

  std::optional<int64_t> workspaceLayoutIndex(std::string_view key) {
    constexpr std::string_view prefix = "workspace.";
    constexpr std::string_view suffix = ".layout.mode";
    if (key.size() <= prefix.size() + suffix.size() || !key.starts_with(prefix) || !key.ends_with(suffix)) {
      return std::nullopt;
    }
    const std::string_view digits = key.substr(prefix.size(), key.size() - prefix.size() - suffix.size());
    int64_t index = 0;
    const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), index);
    if (error != std::errc{} || end != digits.data() + digits.size() || index < 1
        || index > static_cast<int64_t>(kMaxWorkspaces)) {
      return std::nullopt;
    }
    return index;
  }

  std::string workspaceLayoutKey(int64_t index) { return std::format("workspace.{}.layout.mode", index); }

  std::vector<std::pair<int64_t, std::string>> documentWorkspaceLayouts(std::string_view document) {
    std::vector<std::pair<int64_t, std::string>> out;
    try {
      const toml::table table = toml::parse(document);
      if (const toml::array* rules = table["workspace"].as_array()) {
        for (const toml::node& node : *rules) {
          const toml::table* rule = node.as_table();
          const auto index = rule != nullptr ? (*rule)["index"].value<int64_t>() : std::nullopt;
          const auto mode = rule != nullptr ? (*rule)["layout"]["mode"].value<std::string>() : std::nullopt;
          if (index && mode) {
            out.emplace_back(*index, *mode);
          }
        }
      }
    } catch (const toml::parse_error&) {
      return {};
    }
    return out;
  }

  std::span<const std::string_view> volatileSettingKeys() { return kVolatileKeys; }

  bool isVolatileSetting(std::string_view key) {
    const Spec* spec = findSpec(key);
    return spec != nullptr && spec->isVolatile;
  }

  bool isShellMirrorSetting(std::string_view key) {
    const Spec* spec = findSpec(key);
    return spec != nullptr && spec->shellMirror;
  }

  void setVolatileSetting(std::string_view key, const ManagedSettingValue& value) {
    const auto it = volatileValues.find(key);
    if (const bool* flag = std::get_if<bool>(&value)) {
      volatileValues.insert_or_assign(std::string(key), *flag ? "true" : "false");
    } else if (it != volatileValues.end()) {
      volatileValues.erase(it);
    }
  }

  std::string managedSettingValue(const Config& config, std::string_view key) {
    const Spec* spec = findSpec(key);
    if (spec == nullptr) {
      return {};
    }
    if (spec->isVolatile) {
      const auto it = volatileValues.find(key);
      return it != volatileValues.end() ? it->second : spec->get(config);
    }
    return spec->get(config);
  }

  void setManagedRuntimeOverlay(std::span<const std::pair<std::string, ManagedSettingValue>> values) {
    toml::table root;
    for (const auto& [key, value] : values) {
      applySetting(root, key, value, std::nullopt);
    }
    std::ostringstream out;
    out << root;
    runtimeOverlay = values.empty() ? std::string() : out.str();
  }

  const std::string& managedRuntimeOverlay() { return runtimeOverlay; }

  ManagedSettingParse parseManagedSetting(std::string_view key, std::string_view text) {
    if (workspaceLayoutIndex(key)) {
      if (text.empty()) {
        return {.value = ManagedSettingValue{std::monostate{}}, .error = {}};
      }
      if (std::ranges::find(kWorkspaceLayoutModes, text) == kWorkspaceLayoutModes.end()) {
        return {.value = std::nullopt, .error = std::format("{} expects scrolling, dwindle, master or floating", key)};
      }
      return {.value = ManagedSettingValue{std::string(text)}, .error = {}};
    }
    const Spec* spec = findSpec(key);
    if (spec == nullptr) {
      return {.value = std::nullopt, .error = std::format("'{}' is not a setting a settings app can change", key)};
    }
    if (text.empty()) {
      return {.value = ManagedSettingValue{std::monostate{}}, .error = {}};
    }
    const auto invalid = [&](std::string_view expected) {
      return ManagedSettingParse{.value = std::nullopt, .error = std::format("{} expects {}", key, expected)};
    };
    switch (spec->kind) {
    case Kind::Bool:
      if (text == "true" || text == "false") {
        return {.value = ManagedSettingValue{text == "true"}, .error = {}};
      }
      return invalid("true or false");
    case Kind::Int: {
      int64_t value = 0;
      const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
      if (error != std::errc{} || end != text.data() + text.size() || value < spec->min || value > spec->max) {
        return invalid(std::format("an integer from {} to {}", spec->min, spec->max));
      }
      return {.value = ManagedSettingValue{value}, .error = {}};
    }
    case Kind::Real: {
      double value = 0.0;
      const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
      if (error != std::errc{} || end != text.data() + text.size() || value < spec->min || value > spec->max) {
        return invalid(std::format("a number from {:g} to {:g}", spec->min, spec->max));
      }
      return {.value = ManagedSettingValue{value}, .error = {}};
    }
    case Kind::Choice:
      if (std::ranges::find(spec->choices, text) != spec->choices.end()) {
        return {.value = ManagedSettingValue{std::string(text)}, .error = {}};
      }
      return invalid("one of the documented values");
    case Kind::Layout:
      if (isXkbList(text)) {
        return {.value = ManagedSettingValue{std::string(text)}, .error = {}};
      }
      return invalid("XKB names");
    case Kind::Action: {
      Keybind parsed;
      if (isPlainText(text) && parseAction(text, parsed)) {
        return {.value = ManagedSettingValue{std::string(text)}, .error = {}};
      }
      return invalid("an action a keybind accepts");
    }
    case Kind::Color:
      if (std::array<float, 4> parsed{}; parseColor(text, parsed)) {
        return {.value = ManagedSettingValue{std::string(text)}, .error = {}};
      }
      return invalid("a color such as #4a80ff");
    case Kind::Text:
      if (isPlainText(text)) {
        return {.value = ManagedSettingValue{std::string(text)}, .error = {}};
      }
      return invalid("printable text");
    }
    return invalid("a valid value");
  }

  std::string editManagedSetting(
      std::string_view existing, std::string_view key, const ManagedSettingValue& value, const Config& running
  ) {
    return editGeneratedToml(existing, kHeader, [&, glass = glassValues(running)](toml::table& root) {
      applySetting(root, key, value, glass);
    });
  }

  void saveManagedSetting(
      const std::filesystem::path& file, std::string_view key, const ManagedSettingValue& value, const Config& running,
      WriteDone done
  ) {
    rewriteGeneratedTomlAsync(
        file, kHeader,
        [&, glass = glassValues(running)](toml::table& root) { applySetting(root, key, value, glass); },
        std::move(done)
    );
  }

  void saveManagedSettings(
      const std::filesystem::path& file, const std::vector<std::pair<std::string, ManagedSettingValue>>& values,
      const Config& running, WriteDone done
  ) {
    rewriteGeneratedTomlAsync(
        file, kHeader,
        [&, running = glassValues(running)](toml::table& root) {
          for (const auto& [key, value] : values) {
            applySetting(root, key, value, running);
          }
        },
        std::move(done)
    );
  }

  bool shippedConfigFile(const std::filesystem::path& file) {
    const std::filesystem::path dir = file.parent_path();
    return dir == std::filesystem::path(kDataDir) / "andromeda"
        || std::ranges::any_of(xdg::configDirs(), [&dir](const std::string& configDir) {
             return dir == std::filesystem::path(configDir) / "andromeda";
           });
  }

  std::filesystem::path managedSettingsFile(const std::filesystem::path& configRoot) {
    if (std::filesystem::path trial = setup_layer::trialFile("config/settings.toml"); !trial.empty()) {
      return trial;
    }
    // A root from a system config dir means the user has no config.toml yet: the user's choices still belong in
    // the user's config dir, never next to a read-only system file.
    if (!shippedConfigFile(configRoot)) {
      return configRoot.parent_path() / "settings.toml";
    }
    // The user dir is fixed at the first load, like the config candidates; a later XDG_CONFIG_HOME does not move it.
    if (const std::filesystem::path user = configStore().implicitUserConfig(); !user.empty()) {
      return user.parent_path() / "settings.toml";
    }
    return std::filesystem::path(xdg::configHome()) / "andromeda/settings.toml";
  }

  void saveManagedKeybind(
      const std::filesystem::path& file, std::string_view chord, std::string_view action, WriteDone done
  ) {
    rewriteGeneratedTomlAsync(
        file, kHeader,
        [&](toml::table& root) {
          toml::table& keybinds = generatedTable(root, {"keybinds"});
          if (action.empty()) {
            keybinds.erase(chord);
          } else {
            keybinds.insert_or_assign(chord, std::string(action));
          }
          if (keybinds.empty()) {
            root.erase("keybinds");
          }
        },
        std::move(done)
    );
  }

  void saveManagedGlobalShortcut(
      const std::filesystem::path& file, std::string_view app, std::string_view id, std::string_view chord,
      WriteDone done
  ) {
    rewriteGeneratedTomlAsync(
        file, kHeader,
        [&](toml::table& root) {
          generatedTable(root, {"global_shortcuts", app}).insert_or_assign(id, std::string(chord));
        },
        std::move(done)
    );
  }

  namespace {
    // The app id of a rule saveManagedAppQos wrote; nullopt for any other rule, which it never touches.
    std::optional<std::string> appQosRuleId(const toml::table& rule) {
      const toml::table* match = rule["match"].as_table();
      const std::optional<std::string> pattern =
          match != nullptr ? (*match)["app_id"].value<std::string>() : std::nullopt;
      if (!pattern || rule.size() != 2 || !rule.contains("qos") || match->size() != 1) {
        return std::nullopt;
      }
      const std::optional<std::string> id = exactAppId(*pattern);
      return id && appIdPattern(*id) == *pattern ? id : std::nullopt;
    }
  } // namespace

  void saveManagedAppQos(
      const std::filesystem::path& file, std::string_view appId, std::string_view qos, WriteDone done
  ) {
    rewriteGeneratedTomlAsync(file, kHeader, [&](toml::table& root) {
      if (root["window_rule"].as_array() == nullptr) {
        root.insert_or_assign("window_rule", toml::array{});
      }
      toml::array& rules = *root["window_rule"].as_array();
      for (auto it = rules.begin(); it != rules.end();) {
        const toml::table* rule = it->as_table();
        it = rule != nullptr && appQosRuleId(*rule) == appId ? rules.erase(it) : it + 1;
      }
      // Normal over a built-in rule needs its own entry; otherwise removing the entry is Normal.
      if (qos != "normal" || builtInQos(appId)) {
        rules.push_back(
            toml::table{{"match", toml::table{{"app_id", appIdPattern(appId)}}}, {"qos", std::string(qos)}}
        );
      }
      if (rules.empty()) {
        root.erase("window_rule");
      }
    }, std::move(done));
  }

  void saveManagedWindowRule(
      const std::filesystem::path& file, std::string_view appId, const toml::table& settings, WriteDone done
  ) {
    rewriteGeneratedTomlAsync(
        file, kHeader,
        [&](toml::table& root) {
          if (root["window_rule"].as_array() == nullptr) {
            root.insert_or_assign("window_rule", toml::array{});
          }
          toml::array& rules = *root["window_rule"].as_array();
          for (auto it = rules.begin(); it != rules.end();) {
            const toml::table* rule = it->as_table();
            it = rule != nullptr && managedWindowRuleApp(*rule) == appId ? rules.erase(it) : it + 1;
          }
          if (!settings.empty()) {
            toml::table rule = settings;
            rule.insert_or_assign("match", toml::table{{"app_id", appIdPattern(appId)}});
            rules.push_back(std::move(rule));
          }
          if (rules.empty()) {
            root.erase("window_rule");
          }
        },
        std::move(done)
    );
  }

  std::vector<std::pair<std::string, std::string>> documentAppQos(std::string_view document) {
    std::vector<std::pair<std::string, std::string>> out;
    try {
      const toml::table table = toml::parse(document);
      if (const toml::array* rules = table["window_rule"].as_array()) {
        for (const toml::node& node : *rules) {
          const toml::table* rule = node.as_table();
          if (const auto id = rule != nullptr ? appQosRuleId(*rule) : std::nullopt) {
            out.emplace_back(*id, (*rule)["qos"].value_or(std::string()));
          }
        }
      }
    } catch (const toml::parse_error&) {
      return {};
    }
    return out;
  }

  std::vector<std::pair<std::string, std::string>> documentKeybinds(std::string_view document) {
    std::vector<std::pair<std::string, std::string>> keybinds;
    try {
      const toml::table table = toml::parse(document);
      const toml::table* section = table["keybinds"].as_table();
      if (section == nullptr) {
        return keybinds;
      }
      for (const auto& [chord, entry] : *section) {
        const toml::node* action = entry.is_table() ? entry.as_table()->get("action") : &entry;
        if (const auto text = action != nullptr ? action->value<std::string>() : std::nullopt) {
          keybinds.emplace_back(std::string(chord.str()), *text);
        }
      }
    } catch (const toml::parse_error&) {
      return {};
    }
    return keybinds;
  }

  bool documentSetsKey(std::string_view root, std::string_view key) {
    return documentSetsKeys(root, std::span<const std::string_view>(&key, 1)).front();
  }

  std::vector<bool> documentSetsKeys(std::string_view root, std::span<const std::string_view> keys) {
    std::vector<bool> set(keys.size(), false);
    try {
      toml::table table = toml::parse(root);
      convertOldGlass(table);
      for (std::size_t i = 0; i < keys.size(); ++i) {
        set[i] = table.at_path(keys[i]).node() != nullptr;
      }
    } catch (const toml::parse_error&) {
    }
    return set;
  }

} // namespace andromeda
