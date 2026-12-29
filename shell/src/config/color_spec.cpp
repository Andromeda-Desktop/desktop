#include "config/color_spec.h"

#include "render/core/color.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>

namespace {
  std::string colorSpecError(const std::string& raw, std::string_view context) {
    std::string message;
    if (!context.empty()) {
      message += context;
      message += ": ";
    }
    message += "invalid color value \"";
    message += raw;
    message += "\" (expected a color role token or hex color)";
    return message;
  }

  int colorByteForExport(float value) { return static_cast<int>(std::lround(std::clamp(value, 0.0F, 1.0F) * 255.0F)); }

  std::string colorToConfigString(const Color& color) {
    if (color.a >= 0.999F) {
      return formatRgbHex(color);
    }
    char buffer[16];
    std::snprintf(
        buffer, sizeof(buffer), "#%02X%02X%02X%02X", colorByteForExport(color.r), colorByteForExport(color.g),
        colorByteForExport(color.b), colorByteForExport(color.a)
    );
    return std::string(buffer);
  }
} // namespace

ColorSpec colorSpecFromConfigString(const std::string& raw, std::string_view context) {
  const std::string trimmed = StringUtils::trim(raw);
  Color fixed;
  if (tryParseHexColor(trimmed, fixed)) {
    return fixedColorSpec(fixed);
  }
  if (auto role = colorRoleFromToken(trimmed)) {
    return colorSpecFromRole(*role);
  }
  throw std::runtime_error(colorSpecError(raw, context));
}

std::string colorSpecToConfigString(const ColorSpec& spec) {
  if (spec.role.has_value()) {
    return std::string(colorRoleToken(*spec.role));
  }
  Color color = spec.fixed;
  color.a *= spec.alpha;
  return colorToConfigString(color);
}
