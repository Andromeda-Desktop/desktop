#pragma once

#include "render/core/color.h"
#include "shell/settings/settings_registry.h"
#include "ui/controls/label.h"

#include <array>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

class ConfigService;
class SettingsControl;
class Button;
class Flex;
class Node;

namespace settings {

  struct SettingsStatusBannerProps {
    std::string message;
    bool error = false;
    bool scrollable = false;
    float scale = 1.0F;
    std::function<void()> onDismiss;
    Flex** out = nullptr;
    Label** messageOut = nullptr;
  };

  [[nodiscard]] std::unique_ptr<Label>
  makeLabel(std::string_view text, float fontSize, const ColorSpec& color, FontWeight fontWeight = FontWeight::Normal);
  [[nodiscard]] std::unique_ptr<Flex> makeSettingsStatusBanner(SettingsStatusBannerProps props);
  // A chord control: one keycap per "+"-separated key in `shown`, in `keyRole`; while recording it is outlined in
  // accent and shows "Press keys" unless `shown` holds the refused keys. Empty and idle: "Set Keys".
  [[nodiscard]] std::unique_ptr<Button> makeChordButton(
      std::string_view shown, bool recording, ColorRole keyRole, float scale, std::function<void()> onClick
  );
  void updateSettingsStatusBanner(Flex& banner, Label& message, std::string_view text, bool error);

  // Non-dismissible callout for settings pages/sheets that need HTTP while offline_mode is on.
  // showDisableHint is false on the Security page (toggle lives there already).
  [[nodiscard]] std::unique_ptr<Flex>
  makeOfflineModeNotice(float scale, std::string message, bool showDisableHint = true);
  [[nodiscard]] bool settingsSectionNeedsOfflineModeNotice(SettingsSection section);
  [[nodiscard]] std::string offlineModeNoticeMessage(SettingsSection section);

  // A group card; an empty title leaves the heading to the page tab that selects it.
  [[nodiscard]] Flex* addSettingsCard(Flex& parent, std::string_view title, float scale);
  // A caption above a card (direction A); the returned body takes the rows. Empty caption: card only.
  [[nodiscard]] Flex* addSettingsGroupCard(Flex& parent, std::string_view caption, float scale);
  // Wallpaper stand-in for previews (Displays, Dock): the mockup gradient of the resolved light or dark scheme.
  void applyWallpaperIllustration(Flex& flex);
  // Its three colours, at 0, 0.6 and 1 across.
  [[nodiscard]] std::array<Color, 3> wallpaperIllustrationColors(bool light);
  // A live miniature of the dock on a wallpaper-like plane: edge, icon size and magnification follow `dock`.
  [[nodiscard]] std::unique_ptr<Flex> makeDockPreview(const DockConfig& dock, float scale);
  // Hairline between the rows of a card body.
  void addSettingsRowSeparators(Flex& body, float scale);
  // A full-width chevron row that opens another view or a fold; `trailing` is a muted value or count.
  [[nodiscard]] std::unique_ptr<Button> makeSettingsLinkRow(std::string_view label, std::string_view trailing, float scale,
                                                          std::function<void()> onClick,
                                                          std::string_view glyph = "chevron-right");

  [[nodiscard]] std::optional<std::size_t>
  optionIndex(const std::vector<SelectOption>& options, std::string_view value);
  [[nodiscard]] std::string optionLabel(const std::vector<SelectOption>& options, std::string_view value);
  [[nodiscard]] std::vector<std::string> optionLabels(const std::vector<SelectOption>& options);
  [[nodiscard]] std::vector<ColorSwatchPreview> optionSwatchPreviews(const std::vector<SelectOption>& options);

  [[nodiscard]] bool isMonitorOverrideSettingPath(const std::vector<std::string>& path);
  [[nodiscard]] bool monitorOverrideHasExplicitValue(const Config& cfg, const std::vector<std::string>& path);
  [[nodiscard]] bool settingEntryHasEffectiveOverride(
      const SettingEntry& entry, const ConfigService& configService, const SettingsControl* compositor = nullptr
  );

  [[nodiscard]] bool isBlankInput(std::string_view text);
  [[nodiscard]] std::string formatSliderValue(double value, bool integerValue);
  [[nodiscard]] std::optional<double> parseDoubleInput(std::string_view text);

  [[nodiscard]] std::vector<SelectOption> sessionActionKindOptions();
  [[nodiscard]] std::string
  sessionActionRowSummary(const std::vector<SelectOption>& kindOptions, const SessionPanelActionConfig& row);
  [[nodiscard]] std::string sessionActionDisplayTitle(const SessionPanelActionConfig& row);

  [[nodiscard]] std::string sanitizedIdleBehaviorName(std::string_view text);
  [[nodiscard]] std::string uniqueIdleBehaviorName(
      std::string base, const std::vector<IdleBehaviorConfig>& rows,
      std::optional<std::size_t> ignoreIndex = std::nullopt
  );
  void normalizeIdleBehaviorNames(std::vector<IdleBehaviorConfig>& rows);
  [[nodiscard]] std::string idleBehaviorRowSummary(const IdleBehaviorConfig& row);
  [[nodiscard]] std::string notificationFilterRowSummary(const NotificationFilterConfig& filter);

} // namespace settings
