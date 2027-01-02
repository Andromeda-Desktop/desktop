#pragma once

#include "config/widget_setting_value.h"
#include "ui/palette.h"
#include "widgets/desktop_widget_settings_scope.h"
#include "widgets/login_box_type.h"
#include "widgets/placed_widgets.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

struct WaylandOutput;

namespace lockscreen_login_box {

  constexpr std::string_view kWidgetIdPrefix = "lockscreen-login-box@";

  constexpr std::string_view kLayoutKey = "layout";
  constexpr std::string_view kLayoutCompact = "compact";
  constexpr std::string_view kLayoutRegular = "regular";
  constexpr std::string_view kShowSessionButtonsKey = "show_session_buttons";
  constexpr std::string_view kShowMediaKey = "show_media";
  constexpr std::string_view kShowWeatherKey = "show_weather";
  constexpr std::string_view kInputOpacityKey = "input_opacity";
  constexpr std::string_view kInputRadiusKey = "input_radius";
  constexpr std::string_view kCenterPasswordTextKey = "center_password_text";
  constexpr std::string_view kShowLoginButtonKey = "show_login_button";
  constexpr std::string_view kShowCapsLockKey = "show_caps_lock";
  constexpr std::string_view kShowKeyboardLayoutKey = "show_keyboard_layout";
  constexpr std::string_view kShowUnlockHintKey = "show_unlock_hint";
  constexpr std::string_view kShowPasswordRevealKey = "show_password_reveal";

  enum class LayoutMode : std::uint8_t {
    Compact,
    Regular,
  };

  struct LoginBoxStyle {
    LayoutMode layout = LayoutMode::Regular;
    ColorSpec panelFill = colorSpecFromRole(ColorRole::Fill2, 0.88F);
    float panelOpacity = 0.88F;
    float panelRadius = 12.0F;
    float inputOpacity = 1.0F;
    float inputRadius = 6.0F;
    bool centerPasswordText = false;
    bool showLoginButton = true;
    bool showCapsLock = true;
    bool showPasswordReveal = true;
    bool showKeyboardLayout = true;
    bool showSessionButtons = true;
    bool showMedia = true;
    bool showWeather = true;
    bool showUnlockHint = true;
  };

  // Regular info row media/weather visibility (both may be off).
  struct InfoExtrasVisibility {
    bool showMedia = false;
    bool showWeather = false;
  };

  [[nodiscard]] InfoExtrasVisibility
  resolveInfoExtrasVisibility(bool regular, const LoginBoxStyle& style, bool mediaReady, bool weatherReady);
  [[nodiscard]] float infoExtraBudget(float contentWidth, bool showSelf, bool showOther);

  [[nodiscard]] bool isLoginBoxWidget(const GridWidgetState& state);
  // Where the box lies, in px of a screen of this size; one saved against another size keeps its own px until rebase().
  [[nodiscard]] OldPlace placeOf(const GridWidgetState& box, float screenWidth, float screenHeight);
  [[nodiscard]] bool isLoginBoxWidgetType(std::string_view type);
  [[nodiscard]] bool isLoginBoxWidgetId(std::string_view id);
  [[nodiscard]] std::string widgetIdForOutput(std::string_view outputKey);

  [[nodiscard]] LayoutMode resolveLayout(const std::unordered_map<std::string, WidgetSettingValue>& settings);
  [[nodiscard]] LayoutMode resolveLayout(std::string_view layout);

  constexpr float kCompactDefaultWidthCap = 400.0F;
  constexpr float kRegularDefaultWidthCap = 810.0F;
  constexpr float kCompactMinPanelWidth = 240.0F;
  // Min width for media + weather; forecast needs more.
  constexpr float kRegularMinPanelWidth = 720.0F;
  constexpr float kCompactMaxPanelHeight = 140.0F;
  constexpr float kRegularMaxPanelHeight = 320.0F;

  // Matches lock-surface media art / forecast glyph sizes used in Regular layout.
  constexpr float kRegularMediaArtSize = 40.0F;
  constexpr float kRegularForecastGlyphSize = 18.0F;

  // Content floors shared by min-size clamping and the editor ghost.
  [[nodiscard]] float regularInfoContentHeight();
  [[nodiscard]] float regularStatusContentHeight();
  [[nodiscard]] float regularSessionContentHeight();

  // Proportional row heights for Regular: each floor scales by the same factor.
  struct RegularRowHeights {
    float info = 0.0F;
    float status = 0.0F;
    float password = 0.0F;
    float session = 0.0F;
    float scale = 1.0F;
  };

  [[nodiscard]] RegularRowHeights
  regularRowHeights(float panelHeight, bool showSessionButtons, bool showInfoExtras = true);

  struct PanelContentLayout {
    float contentLeft = 0.0F;
    float contentTop = 0.0F;
    float inputWidth = 0.0F;
    float buttonX = 0.0F;
    float controlHeight = 0.0F;
  };

  [[nodiscard]] float defaultPanelWidth(float screenWidth, LayoutMode layout);
  [[nodiscard]] float defaultPanelHeight(LayoutMode layout, bool showSessionButtons = true, bool showInfoExtras = true);
  [[nodiscard]] float minPanelWidth(LayoutMode layout);
  [[nodiscard]] float minPanelHeight(LayoutMode layout, bool showSessionButtons = true, bool showInfoExtras = true);
  [[nodiscard]] float maxPanelHeight(LayoutMode layout);
  [[nodiscard]] float resolvePanelWidth(float screenWidth, float boxWidth, LayoutMode layout);
  [[nodiscard]] float
  resolvePanelHeight(float boxHeight, LayoutMode layout, bool showSessionButtons = true, bool showInfoExtras = true);
  void defaultPanelSize(
      float screenWidth, float& boxWidth, float& boxHeight, LayoutMode layout, bool showSessionButtons = true,
      bool showInfoExtras = true
  );
  void clampPanelSize(
      float screenWidth, float& boxWidth, float& boxHeight, LayoutMode layout, bool showSessionButtons = true,
      bool showInfoExtras = true
  );
  [[nodiscard]] PanelContentLayout panelContentLayout(float panelWidth, float panelHeight, bool showLoginButton);
  void defaultPanelCenter(
      float screenWidth, float screenHeight, float& cx, float& cy, LayoutMode layout, bool showSessionButtons = true,
      bool showInfoExtras = true
  );
  void panelOriginFromCenter(
      float cx, float cy, float screenWidth, float boxWidth, float boxHeight, LayoutMode layout, float& panelX,
      float& panelY, float& panelWidthOut, float& panelHeightOut, bool showSessionButtons = true,
      bool showInfoExtras = true
  );

  // Height flags from settings.
  [[nodiscard]] bool styleShowsInfoExtras(const LoginBoxStyle& style) noexcept;

  [[nodiscard]] const GridWidgetState* findForOutput(
      const std::vector<GridWidgetState>& widgets,std::span<const WaylandOutput> outputs, std::string_view outputKey
  );

  [[nodiscard]] LoginBoxStyle resolveStyle(const std::unordered_map<std::string, WidgetSettingValue>& settings);
  void applyDefaultSettings(
      std::unordered_map<std::string, WidgetSettingValue>& settings, desktop_settings::DesktopWidgetSettingsScope scope
  );
  void applyAllDefaultSettings(std::unordered_map<std::string, WidgetSettingValue>& settings);
  void normalizeSettings(std::unordered_map<std::string, WidgetSettingValue>& settings);

  void ensureWidgets(std::vector<GridWidgetState>& widgets, std::span<const WaylandOutput> outputs);
  // Moves each box with its screen's size; true when one changed. Other widgets are left alone.
  [[nodiscard]] bool rebase(std::vector<GridWidgetState>& widgets, std::span<const WaylandOutput> outputs);
  // Still the box `ensureWidgets` makes: the shell's own, which is not stored.
  [[nodiscard]] bool isAsMade(const GridWidgetState& widget);

} // namespace lockscreen_login_box
