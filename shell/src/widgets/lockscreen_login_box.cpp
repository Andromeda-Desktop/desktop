#include "widgets/lockscreen_login_box.h"

#include "core/log.h"
#include "ui/style.h"
#include "widgets/desktop_widget_layout.h"
#include "widgets/widget_transform.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <unordered_set>

namespace lockscreen_login_box {

  namespace {

    constexpr Logger kLog("lockscreen-widgets");

    [[nodiscard]] float readFloat(
        const std::unordered_map<std::string, WidgetSettingValue>& settings, std::string_view key, float fallback
    ) {
      const auto it = settings.find(std::string(key));
      if (it == settings.end()) {
        return fallback;
      }
      if (const auto* value = std::get_if<double>(&it->second)) {
        return static_cast<float>(*value);
      }
      if (const auto* value = std::get_if<std::int64_t>(&it->second)) {
        return static_cast<float>(*value);
      }
      return fallback;
    }

    [[nodiscard]] bool
    readBool(const std::unordered_map<std::string, WidgetSettingValue>& settings, std::string_view key, bool fallback) {
      const auto it = settings.find(std::string(key));
      if (it == settings.end()) {
        return fallback;
      }
      if (const auto* value = std::get_if<bool>(&it->second)) {
        return *value;
      }
      return fallback;
    }

    [[nodiscard]] std::string readString(
        const std::unordered_map<std::string, WidgetSettingValue>& settings, std::string_view key,
        std::string_view fallback
    ) {
      const auto it = settings.find(std::string(key));
      if (it == settings.end()) {
        return std::string(fallback);
      }
      if (const auto* value = std::get_if<std::string>(&it->second)) {
        return *value;
      }
      return std::string(fallback);
    }

    void clampOpacitySetting(std::unordered_map<std::string, WidgetSettingValue>& settings, std::string_view key) {
      const std::string keyStr(key);
      const auto it = settings.find(keyStr);
      if (it == settings.end()) {
        return;
      }
      if (const auto* doubleValue = std::get_if<double>(&it->second)) {
        settings.insert_or_assign(keyStr, std::clamp(*doubleValue, 0.0, 1.0));
        return;
      }
      if (const auto* intValue = std::get_if<std::int64_t>(&it->second)) {
        settings.insert_or_assign(keyStr, std::clamp(static_cast<double>(*intValue), 0.0, 1.0));
      }
    }

    void clampRadiusSetting(std::unordered_map<std::string, WidgetSettingValue>& settings, std::string_view key) {
      const std::string keyStr(key);
      const auto it = settings.find(keyStr);
      if (it == settings.end()) {
        return;
      }
      if (const auto* doubleValue = std::get_if<double>(&it->second)) {
        settings.insert_or_assign(keyStr, std::clamp(*doubleValue, 0.0, 32.0));
        return;
      }
      if (const auto* intValue = std::get_if<std::int64_t>(&it->second)) {
        settings.insert_or_assign(keyStr, std::clamp(static_cast<double>(*intValue), 0.0, 32.0));
      }
    }

  } // namespace

  bool isLoginBoxWidget(const GridWidgetState& state) { return state.type == kWidgetType; }

  OldPlace placeOf(const GridWidgetState& box, float screenWidth, float screenHeight) {
    if (const auto* place = std::get_if<OldPlace>(&box.spot)) {
      return *place;
    }
    const auto* free = std::get_if<FreeSpot>(&box.spot);
    const FreeSpot spot = free != nullptr ? *free : FreeSpot{};
    return {spot.x * screenWidth, spot.y * screenHeight, screenWidth, screenHeight, spot.width, spot.height};
  }

  bool rebase(std::vector<GridWidgetState>& widgets, std::span<const WaylandOutput> outputs) {
    bool changed = false;
    for (GridWidgetState& widget : widgets) {
      const WaylandOutput* output =
          isLoginBoxWidget(widget) ? desktop_widgets::selectOutput(outputs, widget.outputName).output : nullptr;
      if (output == nullptr) {
        continue;
      }
      const float width = desktop_widgets::outputLogicalWidth(*output);
      const float height = desktop_widgets::outputLogicalHeight(*output);
      OldPlace place = placeOf(widget, width, height);
      if (place.screenWidth > 0.0F && place.screenHeight > 0.0F) {
        place.cx *= width / place.screenWidth;
        place.cy *= height / place.screenHeight;
      }
      place.screenWidth = width;
      place.screenHeight = height;
      if (widget.spot != DesktopSpot{place}) {
        widget.spot = place;
        changed = true;
      }
    }
    return changed;
  }

  bool isLoginBoxWidgetType(std::string_view type) { return type == kWidgetType; }

  bool isLoginBoxWidgetId(std::string_view id) { return id.starts_with(kWidgetIdPrefix); }

  std::string widgetIdForOutput(std::string_view outputKey) { return std::format("{}{}", kWidgetIdPrefix, outputKey); }

  LayoutMode resolveLayout(std::string_view layout) {
    if (layout == kLayoutCompact) {
      return LayoutMode::Compact;
    }
    return LayoutMode::Regular;
  }

  LayoutMode resolveLayout(const std::unordered_map<std::string, WidgetSettingValue>& settings) {
    return resolveLayout(readString(settings, kLayoutKey, kLayoutRegular));
  }

  InfoExtrasVisibility
  resolveInfoExtrasVisibility(bool regular, const LoginBoxStyle& style, bool mediaReady, bool weatherReady) {
    if (!regular) {
      return {};
    }
    const bool mediaConfigured = style.showMedia;
    const bool weatherConfigured = style.showWeather;
    // Hide an unavailable side when the other can fill the row. If both are configured
    // off, the info strip stays empty and is collapsed by the layout.
    const bool showWeather = weatherConfigured && (weatherReady || !mediaConfigured);
    const bool showMedia = mediaConfigured && (mediaReady || !showWeather);
    return InfoExtrasVisibility{.showMedia = showMedia, .showWeather = showWeather};
  }

  float infoExtraBudget(float contentWidth, bool showSelf, bool showOther) {
    if (!showSelf) {
      return 0.0F;
    }
    if (!showOther) {
      return contentWidth;
    }
    return std::max(0.0F, (contentWidth - Style::spaceMd) * 0.5F);
  }

  float minPanelWidth(LayoutMode layout) {
    return layout == LayoutMode::Regular ? kRegularMinPanelWidth : kCompactMinPanelWidth;
  }

  float regularInfoContentHeight() {
    // day + glyph + hi/lo — caption ink, not full controlHeightSm rows
    const float caption = Style::fontSizeCaption + Style::spaceXs;
    const float forecastColumn = caption + Style::spaceXs + kRegularForecastGlyphSize + Style::spaceXs + caption;
    return std::max(kRegularMediaArtSize, forecastColumn);
  }

  float regularStatusContentHeight() { return Style::spaceXs * 2.0F + Style::fontSizeCaption + Style::spaceXs; }

  float regularSessionContentHeight() { return Style::controlHeight; }

  RegularRowHeights regularRowHeights(float panelHeight, bool showSessionButtons, bool showInfoExtras) {
    const float infoFloor = showInfoExtras ? regularInfoContentHeight() : 0.0F;
    const float passwordFloor = Style::controlHeight;
    const float sessionFloor = showSessionButtons ? regularSessionContentHeight() : 0.0F;

    int rows = 1; // password
    if (showInfoExtras) {
      ++rows;
    }
    if (showSessionButtons) {
      ++rows;
    }
    const float pad = Style::spaceLg * 2.0F;
    const float gaps = Style::spaceSm * static_cast<float>(std::max(0, rows - 1));
    const float available = std::max(0.0F, panelHeight - pad - gaps);
    const float floors = infoFloor + passwordFloor + sessionFloor;
    const float scale = floors > 0.0F ? available / floors : 1.0F;

    return RegularRowHeights{
        .info = infoFloor * scale,
        .status = 0.0F,
        .password = passwordFloor * scale,
        .session = sessionFloor * scale,
        .scale = scale,
    };
  }

  bool styleShowsInfoExtras(const LoginBoxStyle& style) noexcept { return style.showMedia || style.showWeather; }

  float minPanelHeight(LayoutMode layout, bool showSessionButtons, bool showInfoExtras) {
    const float pad = Style::spaceLg * 2.0F;
    if (layout != LayoutMode::Regular) {
      return pad + Style::controlHeight;
    }

    int gapCount = 0;
    float height = pad + Style::controlHeight;
    if (showInfoExtras) {
      height += regularInfoContentHeight();
      ++gapCount;
    }
    if (showSessionButtons) {
      height += regularSessionContentHeight();
      ++gapCount;
    }
    height += Style::spaceSm * static_cast<float>(gapCount);
    return height;
  }

  float maxPanelHeight(LayoutMode layout) {
    return layout == LayoutMode::Regular ? kRegularMaxPanelHeight : kCompactMaxPanelHeight;
  }

  float defaultPanelWidth(float screenWidth, LayoutMode layout) {
    const float widthCap = layout == LayoutMode::Regular ? kRegularDefaultWidthCap : kCompactDefaultWidthCap;
    return std::min(screenWidth - Style::spaceLg * 2.0F, widthCap);
  }

  float defaultPanelHeight(LayoutMode layout, bool showSessionButtons, bool showInfoExtras) {
    if (layout != LayoutMode::Regular) {
      return minPanelHeight(layout, showSessionButtons, showInfoExtras);
    }
    return minPanelHeight(layout, showSessionButtons, showInfoExtras) + Style::spaceMd;
  }

  float resolvePanelWidth(float screenWidth, float boxWidth, LayoutMode layout) {
    const float minWidth = minPanelWidth(layout);
    if (boxWidth > 0.0F) {
      return std::clamp(boxWidth, minWidth, std::max(minWidth, screenWidth - Style::spaceLg * 2.0F));
    }
    return defaultPanelWidth(screenWidth, layout);
  }

  float resolvePanelHeight(float boxHeight, LayoutMode layout, bool showSessionButtons, bool showInfoExtras) {
    const float minHeight = minPanelHeight(layout, showSessionButtons, showInfoExtras);
    if (boxHeight > 0.0F) {
      return std::clamp(boxHeight, minHeight, maxPanelHeight(layout));
    }
    return defaultPanelHeight(layout, showSessionButtons, showInfoExtras);
  }

  void defaultPanelSize(
      float screenWidth, float& boxWidth, float& boxHeight, LayoutMode layout, bool showSessionButtons,
      bool showInfoExtras
  ) {
    boxWidth = defaultPanelWidth(screenWidth, layout);
    boxHeight = defaultPanelHeight(layout, showSessionButtons, showInfoExtras);
  }

  void clampPanelSize(
      float screenWidth, float& boxWidth, float& boxHeight, LayoutMode layout, bool showSessionButtons,
      bool showInfoExtras
  ) {
    boxWidth = resolvePanelWidth(screenWidth, boxWidth, layout);
    boxHeight = resolvePanelHeight(boxHeight, layout, showSessionButtons, showInfoExtras);
  }

  PanelContentLayout panelContentLayout(float panelWidth, float panelHeight, bool showLoginButton) {
    PanelContentLayout layout;
    layout.contentLeft = Style::spaceLg;
    // Center the input row vertically so the free space above and below the input is equal.
    layout.controlHeight = std::min(Style::controlHeight, panelHeight - Style::spaceLg * 2.0F);
    layout.contentTop = std::max(Style::spaceLg, (panelHeight - layout.controlHeight) * 0.5F);
    // Match the left inset so the padding left of the first control equals the padding right of the last.
    const float rightInset = Style::spaceLg;
    const float contentWidth = panelWidth - Style::spaceLg - rightInset;
    const float buttonWidth = layout.controlHeight;
    const float gap = Style::spaceSm;
    layout.inputWidth =
        showLoginButton ? std::max(120.0F, contentWidth - buttonWidth - gap) : std::max(120.0F, contentWidth);
    layout.buttonX = layout.contentLeft + layout.inputWidth + gap;
    return layout;
  }

  void defaultPanelCenter(
      float screenWidth, float screenHeight, float& cx, float& cy, LayoutMode layout, bool showSessionButtons,
      bool showInfoExtras
  ) {
    float width = defaultPanelWidth(screenWidth, layout);
    float height = defaultPanelHeight(layout, showSessionButtons, showInfoExtras);
    const float panelX = std::round((screenWidth - width) * 0.5F);
    const float panelY = std::max(Style::spaceLg, screenHeight - height - 84.0F);
    cx = panelX + width * 0.5F;
    cy = panelY + height * 0.5F;
  }

  void panelOriginFromCenter(
      float cx, float cy, float screenWidth, float boxWidth, float boxHeight, LayoutMode layout, float& panelX,
      float& panelY, float& panelWidthOut, float& panelHeightOut, bool showSessionButtons, bool showInfoExtras
  ) {
    panelWidthOut = resolvePanelWidth(screenWidth, boxWidth, layout);
    panelHeightOut = resolvePanelHeight(boxHeight, layout, showSessionButtons, showInfoExtras);
    panelX = cx - panelWidthOut * 0.5F;
    panelY = cy - panelHeightOut * 0.5F;
  }

  const GridWidgetState* findForOutput(
      const std::vector<GridWidgetState>& widgets, std::span<const WaylandOutput> outputs, std::string_view outputKey
  ) {
    for (const auto& widget : widgets) {
      if (!isLoginBoxWidget(widget) || widget.outputName.empty()) {
        continue;
      }
      const auto selection = desktop_widgets::selectOutput(outputs, widget.outputName);
      if (selection.output != nullptr && desktop_widgets::outputKey(*selection.output) == outputKey) {
        return &widget;
      }
    }
    return nullptr;
  }

  LoginBoxStyle resolveStyle(const std::unordered_map<std::string, WidgetSettingValue>& settings) {
    LoginBoxStyle style;
    style.layout = resolveLayout(settings);
    style.panelOpacity = std::clamp(readFloat(settings, "background_opacity", style.panelOpacity), 0.0F, 1.0F);
    ColorSpec panelFill =
        colorSpecFromConfigString(readString(settings, "background_color", "surface_container"), "background_color");
    panelFill.alpha *= style.panelOpacity;
    style.panelFill = panelFill;
    style.panelRadius = std::clamp(readFloat(settings, "background_radius", style.panelRadius), 0.0F, 32.0F);
    style.inputOpacity = std::clamp(readFloat(settings, kInputOpacityKey, style.inputOpacity), 0.0F, 1.0F);
    style.inputRadius = std::clamp(readFloat(settings, kInputRadiusKey, style.inputRadius), 0.0F, 32.0F);
    style.centerPasswordText = readBool(settings, kCenterPasswordTextKey, style.centerPasswordText);
    style.showLoginButton = readBool(settings, kShowLoginButtonKey, style.showLoginButton);
    style.showCapsLock = readBool(settings, kShowCapsLockKey, style.showCapsLock);
    style.showKeyboardLayout = readBool(settings, kShowKeyboardLayoutKey, style.showKeyboardLayout);
    style.showPasswordReveal = readBool(settings, kShowPasswordRevealKey, style.showPasswordReveal);
    style.showSessionButtons = readBool(settings, kShowSessionButtonsKey, style.showSessionButtons);
    style.showMedia = readBool(settings, kShowMediaKey, style.showMedia);
    style.showWeather = readBool(settings, kShowWeatherKey, style.showWeather);
    style.showUnlockHint = readBool(settings, kShowUnlockHintKey, style.showUnlockHint);
    return style;
  }

  void applyDefaultSettings(
      std::unordered_map<std::string, WidgetSettingValue>& settings, desktop_settings::DesktopWidgetSettingsScope scope
  ) {
    if (scope == desktop_settings::DesktopWidgetSettingsScope::Widget) {
      settings.insert_or_assign(std::string(kLayoutKey), std::string(kLayoutRegular));
      settings.insert_or_assign(std::string(kShowSessionButtonsKey), true);
      settings.insert_or_assign(std::string(kShowMediaKey), true);
      settings.insert_or_assign(std::string(kShowWeatherKey), true);
      settings.insert_or_assign(std::string(kShowLoginButtonKey), true);
      settings.insert_or_assign(std::string(kShowCapsLockKey), true);
      settings.insert_or_assign(std::string(kShowKeyboardLayoutKey), true);
      settings.insert_or_assign(std::string(kShowPasswordRevealKey), true);
      settings.insert_or_assign(std::string(kShowUnlockHintKey), true);
      settings.insert_or_assign(std::string(kInputOpacityKey), 1.0);
      settings.insert_or_assign(std::string(kInputRadiusKey), 6.0);
      settings.insert_or_assign(std::string(kCenterPasswordTextKey), false);
    }
    if (scope == desktop_settings::DesktopWidgetSettingsScope::Background) {
      settings.insert_or_assign("background_color", std::string("surface_container"));
      settings.insert_or_assign("background_opacity", 0.88);
      settings.insert_or_assign("background_radius", 12.0);
    }
  }

  void applyAllDefaultSettings(std::unordered_map<std::string, WidgetSettingValue>& settings) {
    applyDefaultSettings(settings, desktop_settings::DesktopWidgetSettingsScope::Widget);
    applyDefaultSettings(settings, desktop_settings::DesktopWidgetSettingsScope::Background);
  }

  void normalizeSettings(std::unordered_map<std::string, WidgetSettingValue>& settings) {
    if (!settings.contains(std::string(kLayoutKey))) {
      settings.insert_or_assign(std::string(kLayoutKey), std::string(kLayoutRegular));
    } else {
      const std::string layout = readString(settings, kLayoutKey, kLayoutRegular);
      if (layout != kLayoutCompact && layout != kLayoutRegular) {
        settings.insert_or_assign(std::string(kLayoutKey), std::string(kLayoutRegular));
      }
    }
    if (!settings.contains(std::string(kShowSessionButtonsKey))) {
      settings.insert_or_assign(std::string(kShowSessionButtonsKey), true);
    }
    if (!settings.contains(std::string(kShowMediaKey))) {
      settings.insert_or_assign(std::string(kShowMediaKey), true);
    }
    if (!settings.contains(std::string(kShowWeatherKey))) {
      settings.insert_or_assign(std::string(kShowWeatherKey), true);
    }
    if (!settings.contains(std::string(kShowLoginButtonKey))) {
      settings.insert_or_assign(std::string(kShowLoginButtonKey), true);
    }
    if (!settings.contains(std::string(kShowCapsLockKey))) {
      settings.insert_or_assign(std::string(kShowCapsLockKey), true);
    }
    if (!settings.contains(std::string(kShowKeyboardLayoutKey))) {
      settings.insert_or_assign(std::string(kShowKeyboardLayoutKey), true);
    }
    if (!settings.contains(std::string(kShowPasswordRevealKey))) {
      settings.insert_or_assign(std::string(kShowPasswordRevealKey), true);
    }
    if (!settings.contains(std::string(kShowUnlockHintKey))) {
      settings.insert_or_assign(std::string(kShowUnlockHintKey), true);
    }
    if (!settings.contains(std::string(kCenterPasswordTextKey))) {
      settings.insert_or_assign(std::string(kCenterPasswordTextKey), false);
    }
    clampOpacitySetting(settings, "background_opacity");
    clampRadiusSetting(settings, "background_radius");
    clampOpacitySetting(settings, kInputOpacityKey);
    clampRadiusSetting(settings, kInputRadiusKey);
  }

  namespace {

    GridWidgetState madeWidget(const std::string& outputKey, float screenWidth, float screenHeight) {
      GridWidgetState widget;
      widget.id = widgetIdForOutput(outputKey);
      widget.type = std::string(kWidgetType);
      widget.outputName = outputKey;
      applyAllDefaultSettings(widget.settings);
      const LoginBoxStyle style = resolveStyle(widget.settings);
      const bool showInfo = styleShowsInfoExtras(style);
      OldPlace place{.screenWidth = screenWidth, .screenHeight = screenHeight};
      defaultPanelCenter(
          screenWidth, screenHeight, place.cx, place.cy, style.layout, style.showSessionButtons, showInfo
      );
      defaultPanelSize(
          screenWidth, place.boxWidth, place.boxHeight, style.layout, style.showSessionButtons, showInfo
      );
      widget.spot = place;
      return widget;
    }

  } // namespace

  bool isAsMade(const GridWidgetState& widget) {
    const auto* place = std::get_if<OldPlace>(&widget.spot);
    if (!isLoginBoxWidget(widget) || place == nullptr || place->screenWidth <= 0.0F || place->screenHeight <= 0.0F) {
      return false;
    }
    GridWidgetState made = madeWidget(widget.outputName, place->screenWidth, place->screenHeight);
    // The panel's height follows the release, never the user, so only its bottom edge counts.
    auto& madePlace = std::get<OldPlace>(made.spot);
    madePlace.cy += (madePlace.boxHeight - place->boxHeight) * 0.5F;
    madePlace.boxHeight = place->boxHeight;
    return widget == made;
  }

  void ensureWidgets(std::vector<GridWidgetState>& widgets, std::span<const WaylandOutput> outputs) {
    std::unordered_set<std::string> loginBoxSelectors;
    std::erase_if(widgets, [&](const GridWidgetState& widget) {
      if (!isLoginBoxWidget(widget)) {
        return false;
      }
      if (widget.outputName.empty() || loginBoxSelectors.contains(widget.outputName)) {
        return true;
      }
      loginBoxSelectors.insert(widget.outputName);
      return false;
    });

    for (auto& widget : widgets) {
      if (!isLoginBoxWidget(widget)) {
        continue;
      }
      const auto selection = desktop_widgets::selectOutput(outputs, widget.outputName);
      if (selection.ambiguous) {
        kLog.warn(
            "login box {} output selector '{}' matches multiple monitors; use a unique description or serial",
            widget.id, widget.outputName
        );
      }
      if (selection.output == nullptr) {
        continue;
      }
      widget.type = std::string(kWidgetType);
      normalizeSettings(widget.settings);
      const LoginBoxStyle style = resolveStyle(widget.settings);
      const float screenWidth = desktop_widgets::outputLogicalWidth(*selection.output);
      const float screenHeight = desktop_widgets::outputLogicalHeight(*selection.output);
      const bool showInfo = styleShowsInfoExtras(style);
      OldPlace place = placeOf(widget, screenWidth, screenHeight);
      if (place.boxWidth <= 0.0F || place.boxHeight <= 0.0F) {
        defaultPanelSize(
            screenWidth, place.boxWidth, place.boxHeight, style.layout, style.showSessionButtons, showInfo
        );
      } else {
        // Keep width from the user; snap height to current chrome so stale tall boxes shrink.
        place.boxHeight = defaultPanelHeight(style.layout, style.showSessionButtons, showInfo);
        clampPanelSize(
            screenWidth, place.boxWidth, place.boxHeight, style.layout, style.showSessionButtons, showInfo
        );
      }
      const WidgetTransformClampResult middle = clampWidgetCenterToOutput(
          place.cx, place.cy, place.boxWidth, place.boxHeight, 1.0F, 0.0F, screenWidth, screenHeight,
          kDesktopWidgetMinVisibleFraction
      );
      place.cx = middle.cx;
      place.cy = middle.cy;
      widget.spot = place;
    }

    for (const auto& output : outputs) {
      if (!output.done || output.output == nullptr || !output.hasUsableGeometry()) {
        continue;
      }
      const std::string outputKey = desktop_widgets::outputKey(output);
      if (findForOutput(widgets, outputs, outputKey) != nullptr) {
        continue;
      }

      GridWidgetState widget = madeWidget(
          outputKey, desktop_widgets::outputLogicalWidth(output), desktop_widgets::outputLogicalHeight(output)
      );
      const std::string baseId = widget.id;
      for (std::size_t suffix = 2; std::ranges::find(widgets, widget.id, &GridWidgetState::id) != widgets.end();
           ++suffix) {
        widget.id = std::format("{}-{}", baseId, suffix);
      }
      widgets.push_back(std::move(widget));
    }

    const auto isAssigned = [&](const GridWidgetState& widget) {
      const auto selection = desktop_widgets::selectOutput(outputs, widget.outputName);
      return selection.output != nullptr
          && findForOutput(widgets, outputs, desktop_widgets::outputKey(*selection.output)) == &widget;
    };
    bool anyEnabled = false;
    for (const auto& widget : widgets) {
      if (isLoginBoxWidget(widget) && widget.enabled && isAssigned(widget)) {
        anyEnabled = true;
        break;
      }
    }
    if (!anyEnabled) {
      for (auto& widget : widgets) {
        if (isLoginBoxWidget(widget) && isAssigned(widget)) {
          widget.enabled = true;
          break;
        }
      }
    }
  }

} // namespace lockscreen_login_box
