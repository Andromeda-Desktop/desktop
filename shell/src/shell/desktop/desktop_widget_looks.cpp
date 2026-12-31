#include "shell/desktop/desktop_widget_looks.h"

#include <algorithm>
#include <array>
#include <span>

namespace desktop_widgets {

  namespace {

    constexpr std::array<std::string_view, 7> kShared = {"background",         "background_color",
                                                         "background_opacity", "background_radius",
                                                         "background_padding", "font_family",
                                                         "shadow"};
    constexpr std::array<std::string_view, 3> kVolume = {"glyph", "fill_color", "track_color"};
    constexpr std::array<std::string_view, 3> kButton = {"variant", "color", "hover_background"};
    constexpr std::array<std::string_view, 2> kLabel = {"color", "opacity"};

    std::span<const std::string_view> ownLook(std::string_view type) {
      if (type == "volume") {
        return kVolume;
      }
      if (type == "button") {
        return kButton;
      }
      if (type == "label") {
        return kLabel;
      }
      return {};
    }

    // A label is saved with the opacity it shows at even when nobody set one.
    bool isDefault(std::string_view key, const WidgetSettingValue& value) {
      const auto* number = std::get_if<double>(&value);
      return key == "opacity" && number != nullptr && *number == 1.0;
    }

  } // namespace

  bool isOlderLook(std::string_view type, std::string_view key) {
    const std::span<const std::string_view> own = ownLook(type);
    return !own.empty() && (std::ranges::contains(own, key) || std::ranges::contains(kShared, key));
  }

  bool drawsCard(std::string_view type, const std::unordered_map<std::string, WidgetSettingValue>& settings) {
    return std::ranges::none_of(settings, [type](const auto& setting) {
      return isOlderLook(type, setting.first) && !isDefault(setting.first, setting.second);
    });
  }

} // namespace desktop_widgets
