#include "shell/desktop/cards/system_card_model.h"

#include "i18n/i18n.h"
#include "system/format_units.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <utility>

namespace desktop_cards {

  namespace {

    constexpr double kHigh = 90.0;
    // How many readings the large card's graph holds.
    constexpr std::size_t kReadings = 60;

    float level(double percent) { return static_cast<float>(std::round(std::clamp(percent, 0.0, 100.0)) / 100.0); }

    std::string percentText(double percent) {
      return std::format("{}%", static_cast<int>(std::round(std::clamp(percent, 0.0, 100.0))));
    }

    SystemMeter meter(const char* nameKey, double percent, std::string detail) {
      return {
          .name = i18n::tr(nameKey),
          .value = percentText(percent),
          .detail = std::move(detail),
          .level = level(percent),
          .high = percent >= kHigh,
      };
    }

    std::string gib(std::uint64_t mib) { return std::format("{:.{}f}", static_cast<double>(mib) / 1024.0, mib < 10240 ? 1 : 0); }

  } // namespace

  SystemCardData systemCard(const SystemInput& input, desktop_widgets::WidgetSize size) {
    SystemCardData card;
    SystemMeter cpu = meter(
        "desktop-widgets.cards.system.cpu", input.cpuPercent.value_or(0.0),
        input.cores > 0 ? i18n::trp("desktop-widgets.cards.system.cores", static_cast<long>(input.cores))
                        : std::string{}
    );
    if (!input.cpuPercent) {
      cpu.value = "–";
    }
    card.meters.push_back(std::move(cpu));
    card.meters.push_back(meter(
        "desktop-widgets.cards.system.memory", input.memoryPercent,
        input.memoryTotalMb > 0 ? i18n::tr(
                                      "desktop-widgets.cards.system.used", "used", gib(input.memoryUsedMb), "total",
                                      gib(input.memoryTotalMb)
                                  )
                                : std::string{}
    ));
    if (input.diskPercent) {
      card.meters.push_back(meter(
          "desktop-widgets.cards.system.disk", *input.diskPercent,
          i18n::tr(
              "desktop-widgets.cards.system.free", "size",
              FormatUnits::formatDecimalBytesAsGb(static_cast<double>(input.diskFreeBytes))
          )
      ));
    }
    if (size != desktop_widgets::WidgetSize::Large) {
      return card;
    }
    const auto rate = [](double bytes) {
      return FormatUnits::formatDecimalBytesPerSecond(
          bytes, FormatUnits::DecimalByteRateUnit::Auto, FormatUnits::ByteRateLabelStyle::Full
      );
    };
    card.down = rate(input.downBytesPerSec);
    card.up = rate(input.upBytesPerSec);
    const std::size_t from = input.history.size() > kReadings ? input.history.size() - kReadings : 0;
    card.history.assign(input.history.begin() + static_cast<std::ptrdiff_t>(from), input.history.end());
    return card;
  }

} // namespace desktop_cards
