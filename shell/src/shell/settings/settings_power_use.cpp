#include "shell/settings/settings_power_use.h"

#include "core/shared_worker.h"
#include "dbus/upower/upower_service.h"
#include "i18n/i18n.h"
#include "protocols/app_energy_log.h"
#include "protocols/screen_activity_log.h"
#include "render/scene/accessible.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_picture.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "system/activity_monitor.h"
#include "system/battery_history.h"
#include "system/battery_impact.h"
#include "system/screen_on_time.h"
#include "system/screen_time_service.h"
#include "time/time_format.h"
#include "tokens/settings.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/graph.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <ctime>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <numbers>
#include <optional>
#include <ranges>
#include <sstream>
#include <utility>
#include <vector>

namespace settings::power_use {
  std::string hoursMinutes(std::int64_t seconds) {
    // formatDuration says "<1m" for 0, which reads as some time on a measured total.
    return seconds <= 0 ? i18n::trp("time.units.minute", 0) : formatDuration(std::chrono::seconds{seconds});
  }

  namespace {

    constexpr float kLevelHeight = 150.0F;
    constexpr float kBarsHeight = 104.0F;
    constexpr float kGutter = 45.0F;
    constexpr float kFillOpacity = 0.18F;
    constexpr float kChargingOpacity = 0.1F;
    constexpr float kIdleOpacity = 0.35F;
    constexpr std::size_t kAppsShown = 4;
    constexpr const float& kAppBarWidth = Tokens::componentSettingsAppBarWidth;
    constexpr const float& kAppBarHeight = Tokens::componentSettingsAppBarHeight;
    constexpr const float& kAppValueWidth = Tokens::componentSettingsAppValueWidth;

    std::string text(std::string_view key) { return i18n::tr("settings.power." + std::string(key)); }

    // History for the open range; UPower keeps it, so a fetch per range and 5 min is enough.
    struct HistoryCache {
      bool tenDays = false;
      bool pending = false;
      std::int64_t fetchedAt = 0;
      std::vector<UPowerHistoryPoint> charge;
      std::vector<UPowerHistoryPoint> rate;
    };
    HistoryCache& historyCache() {
      static HistoryCache cache;
      return cache;
    }

    std::int64_t unixNow() {
      return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
          .count();
    }

    constexpr std::uint32_t kDay = 24 * 3600;

    void fetchHistory(UPowerService& upower, const std::string& path, bool tenDays, std::function<void()> rebuild) {
      HistoryCache& cache = historyCache();
      if (cache.pending || (cache.tenDays == tenDays && unixNow() - cache.fetchedAt < 300)) {
        return;
      }
      cache.pending = true;
      const std::uint32_t span = tenDays ? 10 * kDay : kDay;
      auto remaining = std::make_shared<int>(2);
      const auto finish = [remaining, tenDays, rebuild] {
        if (--*remaining > 0) {
          return;
        }
        HistoryCache& c = historyCache();
        c.pending = false;
        c.tenDays = tenDays;
        c.fetchedAt = unixNow();
        if (rebuild) {
          rebuild();
        }
      };
      upower.requestHistory(path, "charge", span, 200, [finish](std::vector<UPowerHistoryPoint> points) {
        historyCache().charge = std::move(points);
        finish();
      });
      upower.requestHistory(path, "rate", span, 200, [finish](std::vector<UPowerHistoryPoint> points) {
        historyCache().rate = std::move(points);
        finish();
      });
    }

    // The compositor writes both logs (it owns outputs, input and the energy booking); the page reads them on the
    // SharedWorker at most once a minute and rebuilds when they arrive.
    struct LogCache {
      bool pending = false;
      std::int64_t readAt = 0;
      ScreenActivityLog screen;
      AppEnergyLog energy;
    };
    LogCache& logCache() {
      static LogCache cache;
      return cache;
    }

    std::string readText(const std::string& path) {
      std::ifstream in(path);
      std::stringstream text;
      text << in.rdbuf();
      return text.str();
    }

    void fetchLogs(std::function<void()> rebuild) {
      LogCache& cache = logCache();
      if (cache.pending || unixNow() - cache.readAt < 60) {
        return;
      }
      cache.pending = true;
      struct Logs {
        ScreenActivityLog screen;
        AppEnergyLog energy;
      };
      static const auto alive = std::make_shared<int>(0);
      SharedWorker::instance().post<Logs>(
          alive,
          [screenPath = screenActivityPath(), energyPath = appEnergyPath()] {
            Logs logs;
            logs.screen.parseLive(readText(screenPath));
            logs.energy.parse(readText(energyPath));
            return logs;
          },
          [rebuild = std::move(rebuild)](Logs logs) {
            LogCache& c = logCache();
            c.pending = false;
            c.readAt = unixNow();
            c.screen = std::move(logs.screen);
            c.energy = std::move(logs.energy);
            if (rebuild) {
              rebuild();
            }
          }
      );
    }

    // Apps card (mockup A): the Activity battery ranking, or screen time, or windowless apps; top 4 and "All apps".
    // Screen-on time needs history back to the last full charge, whatever the chart's range: its own 10-day fetch.
    const ScreenActivityLog& readScreenActivity() { return logCache().screen; }

    struct SotCache {
      bool pending = false;
      std::int64_t fetchedAt = 0;
      std::vector<UPowerHistoryPoint> charge;
    };
    SotCache& sotCache() {
      static SotCache cache;
      return cache;
    }

    void fetchSotHistory(UPowerService& upower, const std::string& path, std::function<void()> rebuild) {
      SotCache& cache = sotCache();
      if (cache.pending || unixNow() - cache.fetchedAt < 300) {
        return;
      }
      cache.pending = true;
      // 2-minute bins: the period starts at the first discharging bin, so coarser bins move the unplug time.
      upower.requestHistory(path, "charge", 10 * kDay, 7200, [rebuild](std::vector<UPowerHistoryPoint> points) {
        SotCache& c = sotCache();
        c.charge = std::move(points);
        c.pending = false;
        c.fetchedAt = unixNow();
        if (rebuild) {
          rebuild();
        }
      });
    }

    // -1 until the user picks a period: since unplugged on battery, since full charge on power.
    int& sotPeriodIndex() {
      static int index = -1;
      return index;
    }

    std::string clockTime(std::int64_t when) {
      const std::time_t t = static_cast<std::time_t>(when);
      std::tm local{};
      localtime_r(&t, &local);
      return std::format("{:02}:{:02}", local.tm_hour, local.tm_min);
    }

    // "Today 11:02", "Yesterday 11:02", or "Nov 3 11:02".
    std::string dayAndTime(std::time_t when) {
      const std::time_t now = std::time(nullptr);
      std::tm at{};
      std::tm today{};
      localtime_r(&when, &at);
      localtime_r(&now, &today);
      const std::string clock = std::format("{:02}:{:02}", at.tm_hour, at.tm_min);
      if (at.tm_year == today.tm_year && at.tm_yday == today.tm_yday) {
        return i18n::tr("settings.power.today", "time", clock);
      }
      if (at.tm_year == today.tm_year && at.tm_yday + 1 == today.tm_yday) {
        return i18n::tr("settings.power.yesterday", "time", clock);
      }
      char date[32] = {};
      std::strftime(date, sizeof(date), "%b %e", &at);
      return std::format("{} {}", date, clock);
    }

    // Clock hours 00/06/12/18 (or every other midnight over 10 days) inside the range, then "now" at the end.
    std::vector<std::pair<float, std::string>> timeLabels(std::int64_t now, std::int64_t span, bool tenDays) {
      std::vector<std::pair<float, std::string>> labels;
      const std::int64_t from = now - span;
      const std::int64_t step = tenDays ? 2 * kDay : 6 * 3600;
      std::time_t t = static_cast<std::time_t>(from);
      std::tm local{};
      localtime_r(&t, &local);
      local.tm_min = 0;
      local.tm_sec = 0;
      local.tm_hour = tenDays ? 0 : local.tm_hour - local.tm_hour % 6;
      for (std::int64_t at = std::mktime(&local); at < now; at += step) {
        const float fraction = static_cast<float>(at - from) / static_cast<float>(span);
        if (fraction < 0.0F || fraction > 0.92F) {
          continue;
        }
        std::time_t when = static_cast<std::time_t>(at);
        std::tm tm{};
        localtime_r(&when, &tm);
        char text[16] = {};
        std::strftime(text, sizeof(text), tenDays ? "%a" : "%H:%M", &tm);
        labels.emplace_back(fraction, text);
      }
      labels.emplace_back(1.0F, i18n::tr("settings.power.now"));
      return labels;
    }

    // A drawing that takes the width it is given, and is drawn again when that changes.
    class Chart final : public PictureBox {
    public:
      Chart(float height, std::function<void(Node& root, float width)> draw) : m_draw(std::move(draw)) {
        setFillWidth(true);
        setMinHeight(height);
      }

    protected:
      void doLayout(Renderer& renderer) override {
        fit(width());
        PictureBox::doLayout(renderer);
      }

      void doArrange(Renderer& renderer, const LayoutRect& rect) override {
        fit(rect.width);
        PictureBox::doArrange(renderer, rect);
      }

    private:
      void fit(float width) {
        width = std::floor(width);
        if (width <= 0.0F || width == m_width) {
          return;
        }
        m_width = width;
        while (!children().empty()) {
          removeChild(children().back().get());
        }
        m_draw(*this, width);
      }

      std::function<void(Node& root, float width)> m_draw;
      float m_width = 0.0F;
    };

    void put(Node& root, std::unique_ptr<Node> node, float x, float y) {
      node->setParticipatesInLayout(false);
      node->setPosition(x, y);
      root.addChild(std::move(node));
    }

    std::unique_ptr<Label> quiet(std::string text, float scale, ColorRole role = ColorRole::Label2) {
      return ui::label({
          .text = std::move(text),
          .fontSize = Style::fontSizeCaption * scale,
          .color = colorSpecFromRole(role),
          .maxLines = 1,
      });
    }

    // `labels` are fractions of the width between `left` and its end; the last one ends there.
    void putTimes(
        Node& root, const std::vector<std::pair<float, std::string>>& labels, float left, float width, float y,
        float scale
    ) {
      const float box = 48.0F * scale;
      for (const auto& [fraction, name] : labels) {
        const bool first = fraction <= 0.0F;
        const bool last = fraction >= 1.0F;
        // One that would run into the last word stays away.
        if (!last && (1.0F - fraction) * width < box) {
          continue;
        }
        auto label = ui::row({
            .align = FlexAlign::End,
            .justify = last ? FlexJustify::End
                : first     ? FlexJustify::Start
                            : FlexJustify::Center,
            .width = box,
            .height = Tokens::spaceP20 * scale,
        });
        label->addChild(quiet(name, scale, ColorRole::Label3));
        put(root, std::move(label), left + fraction * width - (last ? box : first ? 0.0F : box * 0.5F), y);
      }
    }

    // Names at the start and a line behind the plot for its foot, its middle and its top.
    void putGrid(Node& root, const std::array<std::string, 3>& names, float width, float height, float scale) {
      const float gutter = kGutter * scale;
      const float line = Tokens::spaceP16 * scale;
      for (std::size_t i = 0; i < names.size(); ++i) {
        const float y = height * (1.0F - static_cast<float>(i) / 2.0F);
        put(root,
            ui::box({
                .fill = colorSpecFromRole(ColorRole::Separator),
                .width = width - gutter,
                .height = scale,
            }),
            gutter, std::min(y, height - scale));
        auto label = ui::row({.align = FlexAlign::Center, .width = gutter, .height = line});
        label->addChild(quiet(names[i], scale, ColorRole::Label3));
        put(root, std::move(label), 0.0F, std::clamp(y - line * 0.5F, 0.0F, height - line * 0.5F));
      }
    }

    // A card that holds a drawing or a block, not rows.
    Flex& addBlock(Flex& content, std::string title, float scale, std::unique_ptr<Node> trailing = nullptr) {
      Flex& card = group::add(content, std::move(title), scale, std::move(trailing));
      card.setPadding(Tokens::spaceP16 * scale);
      return card;
    }

    Flex& addLevel(Flex& content, bool tenDays, float scale, std::unique_ptr<Node> range) {
      const std::int64_t now = unixNow();
      const std::uint32_t span = tenDays ? 10 * kDay : kDay;
      BatteryLevelSeries level =
          batteryLevelSeries(historyCache().charge, static_cast<std::uint32_t>(now), span, tenDays ? 120 : 96);
      Flex& card = addBlock(content, text("battery-level"), scale, std::move(range));
      if (level.level.empty()) {
        card.addChild(pieces::note(text("no-history"), scale));
        return card;
      }
      const auto draw = [level = std::move(level), times = timeLabels(now, span, tenDays),
                         scale](Node& root, float width) {
        const float height = kLevelHeight * scale;
        const float left = kGutter * scale;
        const float plot = width - left;
        putGrid(root, {"0%", "50%", "100%"}, width, height, scale);
        for (const auto& [from, to] : level.charging) {
          put(root,
              ui::box({
                  .fill = colorSpecFromRole(ColorRole::Success),
                  .width = (to - from) * plot,
                  .height = height,
                  .opacity = kChargingOpacity,
              }),
              left + from * plot, 0.0F);
        }
        auto graph = std::make_unique<Graph>();
        graph->setColor(colorSpecFromRole(ColorRole::Success));
        graph->setFillOpacity(kFillOpacity);
        graph->setValues(level.level);
        graph->setSize(plot * (1.0F - level.startFraction), height);
        put(root, std::move(graph), left + plot * level.startFraction, 0.0F);
        putTimes(root, times, left, plot, height, scale);
      };
      card.addChild(std::make_unique<Chart>((kLevelHeight + Tokens::spaceP20) * scale, draw));
      return card;
    }

    // A colour, what it stands for, and how long.
    std::unique_ptr<Flex> key(ColorRole role, float opacity, std::string name, std::int64_t seconds, float scale) {
      auto item = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * scale});
      item->addChild(
          ui::box({
              .fill = colorSpecFromRole(role),
              .radius = Tokens::spaceP2 * scale,
              .width = Tokens::spaceP8 * scale,
              .height = Tokens::spaceP8 * scale,
              .opacity = opacity,
          })
      );
      item->addChild(quiet(std::move(name), scale));
      item->addChild(quiet(hoursMinutes(seconds), scale, ColorRole::Label1));
      return item;
    }

    struct Bar {
      std::int64_t on = 0;
      std::int64_t idle = 0;
      std::string tip;
    };

    // Screen on and idle in each hour, or each of ten days.
    std::vector<Bar> screenBars(bool tenDays) {
      const std::int64_t now = unixNow();
      const std::int64_t span = tenDays ? 10 * kDay : kDay;
      const std::vector<ScreenActivityLog::Hour> hours = readScreenActivity().hours(now - span, now, now);
      const std::size_t bucketHours = tenDays ? 24 : 1;
      const std::size_t buckets = tenDays ? 10 : 24;
      // hours() starts at the hour that holds now - span, so it has one more hour than the buckets: skip the oldest.
      const std::size_t first = hours.size() > buckets * bucketHours ? hours.size() - buckets * bucketHours : 0;
      std::vector<Bar> bars(buckets);
      for (std::size_t b = 0; b < buckets; ++b) {
        Bar& bar = bars[b];
        std::int64_t start = 0;
        for (std::size_t h = first + b * bucketHours; h < first + (b + 1) * bucketHours && h < hours.size(); ++h) {
          start = start == 0 ? hours[h].start : start;
          bar.on += hours[h].onSeconds;
          bar.idle += hours[h].idleSeconds;
        }
        if (start == 0) {
          continue;
        }
        const std::int64_t end = start + static_cast<std::int64_t>(bucketHours) * 3600;
        double rateSum = 0.0;
        int rateCount = 0;
        for (const auto& point : historyCache().rate) {
          const auto at = static_cast<std::int64_t>(point.time);
          if (at >= start && at < end && point.state == BatteryState::Discharging && point.value > 0.0) {
            rateSum += point.value;
            ++rateCount;
          }
        }
        std::string when;
        if (tenDays) {
          when = dayAndTime(static_cast<std::time_t>(start));
          when = when.substr(0, when.rfind(' '));
        } else {
          when = clockTime(start) + "–" + clockTime(end);
        }
        bar.tip = i18n::tr("settings.power.bar-on", "range", when, "time", hoursMinutes(bar.on));
        if (rateCount > 0) {
          bar.tip += std::format(" · {:.1f} W", rateSum / rateCount);
        }
      }
      return bars;
    }

    void putBar(Node& root, const Bar& bar, float x, float width, float height, float full, float scale) {
      constexpr float kRest = 0.7F;
      const float on = height * std::min(1.0F, static_cast<float>(bar.on) / full);
      const float idle = std::min(height - on, height * static_cast<float>(bar.idle) / full);
      auto column = ui::inputArea({.tooltip = bar.tip, .width = width, .height = height});
      const auto part = [&](float top, float tall, float opacity) {
        Box* box = nullptr;
        put(*column,
            ui::box({
                .out = &box,
                .fill = colorSpecFromRole(ColorRole::Accent),
                .radius = std::min(Tokens::spaceP2 * scale, tall * 0.5F),
                .width = width,
                .height = tall,
                .opacity = opacity,
            }),
            0.0F, top);
        return box;
      };
      if (idle >= 1.0F) {
        part(height - on - idle, idle, kIdleOpacity);
      }
      if (on >= 1.0F) {
        Box* lit = part(height - on, on, kRest);
        column->setOnEnter([lit](const InputArea::PointerData&) { lit->setOpacity(1.0F); });
        column->setOnLeave([lit] { lit->setOpacity(kRest); });
      }
      put(root, std::move(column), x, 0.0F);
    }

    void addScreen(Flex& body, bool tenDays, float scale) {
      std::vector<Bar> bars = screenBars(tenDays);
      std::int64_t on = 0;
      std::int64_t idle = 0;
      for (const Bar& bar : bars) {
        on += bar.on;
        idle += bar.idle;
      }
      const std::int64_t now = unixNow();
      const auto draw = [bars = std::move(bars), times = timeLabels(now, tenDays ? 10 * kDay : kDay, tenDays), tenDays,
                         scale](Node& root, float width) {
        const float height = kBarsHeight * scale;
        const float left = kGutter * scale;
        const float gap = (tenDays ? Tokens::spaceP8 : Tokens::spaceP4) * scale;
        const auto count = static_cast<float>(bars.size());
        const float each = (width - left - gap * (count - 1.0F)) / count;
        using Names = std::array<std::string, 3>;
        putGrid(root, tenDays ? Names{"0h", "12h", "24h"} : Names{"0m", "30m", "60m"}, width, height, scale);
        for (std::size_t i = 0; i < bars.size(); ++i) {
          putBar(
              root, bars[i], left + static_cast<float>(i) * (each + gap), each, height,
              static_cast<float>(tenDays ? kDay : 3600), scale
          );
        }
        putTimes(root, times, left, width - left, height, scale);
      };
      body.setGap(Tokens::spaceP12 * scale);
      body.addChild(
          ui::label({
              .text = text("screen-on"),
              .fontSize = Style::fontSizeCaption * scale,
              .fontWeight = FontWeight::SemiBold,
              .color = colorSpecFromRole(ColorRole::Label1),
              .maxLines = 1,
          })
      );
      body.addChild(std::make_unique<Chart>((kBarsHeight + Tokens::spaceP20) * scale, draw));
      auto keys =
          ui::row({.align = FlexAlign::Center, .wrap = true, .gap = Tokens::spaceP16 * scale, .fillWidth = true});
      keys->addChild(key(ColorRole::Accent, 1.0F, text("sot-screen-on"), on, scale));
      keys->addChild(key(ColorRole::Accent, kIdleOpacity, text("sot-screen-idle"), idle, scale));
      body.addChild(std::move(keys));
    }

    std::unique_ptr<Node>
    picker(std::vector<std::string> names, std::size_t chosen, float scale, std::function<void(std::size_t)> choose) {
      std::vector<ui::SegmentedOption> options;
      for (std::string& name : names) {
        options.push_back({.label = std::move(name)});
      }
      return ui::segmented({
          .options = std::move(options),
          .selectedIndex = chosen,
          .scale = scale,
          .compact = true,
          .onChange = std::move(choose),
      });
    }

    // The history the periods are found in, with the moment the charger was pulled while it has not reported it yet.
    std::vector<UPowerHistoryPoint> periodPoints(const SettingsPowerContext& ctx, const UPowerState& state) {
      std::vector<UPowerHistoryPoint> points = sotCache().charge;
      const std::int64_t unpluggedAt = ctx.upower->unpluggedAt();
      if (state.state == BatteryState::Discharging && unpluggedAt > 0) {
        points.push_back({
            .time = static_cast<std::uint32_t>(unpluggedAt),
            .value = state.percentage,
            .state = BatteryState::Discharging,
        });
      }
      return points;
    }

    // Screen-on time since unplugged / since the last full charge: the compositor's measured state spans, the measured
    // drain, then two estimates from the measured screen-on drain.
    void addSince(Flex& content, const SettingsPowerContext& ctx, const UPowerState& state) {
      const float scale = ctx.scale;
      const std::int64_t now = unixNow();
      const bool discharging = state.state == BatteryState::Discharging;
      const int periodIndex = sotPeriodIndex() >= 0 ? sotPeriodIndex() : (discharging ? 0 : 1);
      const SotPeriod period = periodIndex == 0 ? SotPeriod::SinceUnplugged : SotPeriod::SinceFullCharge;
      const std::vector<UPowerHistoryPoint> points = periodPoints(ctx, state);
      const auto add = [&](std::unique_ptr<Node> body) {
        addBlock(
            content, i18n::tr("settings.power-page.since"), scale,
            picker(
                {text("sot-since-unplugged"), text("sot-since-full")}, static_cast<std::size_t>(periodIndex), scale,
                [rebuild = ctx.rebuild](std::size_t index) {
                  sotPeriodIndex() = static_cast<int>(index);
                  rebuild();
                }
            )
        )
            .addChild(std::move(body));
      };
      const std::optional<std::int64_t> start = sotPeriodStart(points, period);
      if (!start.has_value() || *start >= now) {
        const bool plugged = period == SotPeriod::SinceUnplugged && !discharging;
        add(pieces::note(text(plugged ? "sot-plugged" : "sot-no-data"), scale));
        return;
      }
      const std::vector<ScreenActivityLog::Span> spans = readScreenActivity().spans(*start, now);
      const ScreenOnTime sot = screenOnTime(spans, points, *start, now);

      auto body = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * scale});
      auto top = ui::row({.align = FlexAlign::End, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
      top->addChild(
          ui::label({
              .text = hoursMinutes(sot.onSeconds + sot.idleSeconds),
              .fontSize = Tokens::typeTitle3.size * scale,
              .fontWeight = FontWeight::SemiBold,
              .color = colorSpecFromRole(ColorRole::Label1),
          })
      );
      top->addChild(quiet(
          i18n::tr(
              "settings.power.sot-since", "time", dayAndTime(static_cast<std::time_t>(*start)), "used",
              std::format("{:.0f}", sot.usedPercent)
          ),
          scale
      ));
      body->addChild(std::move(top));

      using State = ScreenActivityLog::State;
      struct Kind {
        State state;
        const char* name;
        ColorRole role;
        float opacity;
        std::int64_t seconds;
      };
      const std::array<Kind, 4> kinds{{
          {State::On, "sot-screen-on", ColorRole::Accent, 1.0F, sot.onSeconds},
          {State::Idle, "sot-screen-idle", ColorRole::Accent, kIdleOpacity, sot.idleSeconds},
          {State::Off, "sot-screen-off", ColorRole::Label3, 0.5F, sot.offSeconds},
          {State::Sleep, "sot-sleep", ColorRole::Label3, 0.2F, sot.sleepSeconds},
      }};
      body->addChild(
          std::make_unique<Chart>(
              (Tokens::spaceP12 + Tokens::spaceP20) * scale,
              [spans, kinds, from = *start, now, scale](Node& root, float width) {
                const auto place = [&](std::int64_t at) {
                  return width * static_cast<float>(std::clamp(at, from, now) - from) / static_cast<float>(now - from);
                };
                auto strip = ui::node({});
                strip->setSize(width, Tokens::spaceP12 * scale);
                for (const auto& s : spans) {
                  const float x = place(s.start);
                  const float end = place(s.end);
                  const auto kind = std::ranges::find(kinds, s.state, &Kind::state);
                  if (end <= x || kind == kinds.end()) {
                    continue;
                  }
                  put(*strip,
                      ui::box({
                          .fill = colorSpecFromRole(kind->role),
                          .width = std::max(end - x, scale),
                          .height = Tokens::spaceP12 * scale,
                          .opacity = kind->opacity,
                      }),
                      x, 0.0F);
                }
                put(root, std::move(strip), 0.0F, 0.0F);
                putTimes(
                    root, {{0.0F, clockTime(from)}, {1.0F, text("now")}}, 0.0F, width, Tokens::spaceP12 * scale, scale
                );
              }
          )
      );
      auto keys =
          ui::row({.align = FlexAlign::Center, .wrap = true, .gap = Tokens::spaceP16 * scale, .fillWidth = true});
      for (const Kind& kind : kinds) {
        keys->addChild(key(kind.role, kind.opacity, text(kind.name), kind.seconds, scale));
      }
      body->addChild(std::move(keys));

      const auto perHour = [](double rate) { return rate > 0.0 ? std::format("{:.1f} %/h", rate) : std::string("–"); };
      const auto lasting = [rate = sot.screenOnDrainPerHour](double percent) {
        return rate > 0.0 ? hoursMinutes(static_cast<std::int64_t>(percent / rate * 3600.0)) : std::string("–");
      };
      auto figures = pieces::quarters(scale);
      figures->addChild(pieces::figure(perHour(sot.screenOnDrainPerHour), text("sot-drain-on"), scale));
      figures->addChild(pieces::figure(perHour(sot.screenOffDrainPerHour), text("sot-drain-off"), scale));
      figures->addChild(pieces::figure(lasting(state.percentage), text("sot-est-left"), scale));
      figures->addChild(pieces::figure(lasting(100.0), text("sot-est-full"), scale));
      body->addChild(std::move(figures));
      add(std::move(body));
    }

    int& appsTab() {
      static int tab = 0;
      return tab;
    }

    // An app, its share and how much; pressing it opens it in Activity.
    std::unique_ptr<Node> appRow(
        std::unique_ptr<Node> icon, std::string name, std::string value, std::string tip, double share, float scale,
        std::function<void()> open
    ) {
      constexpr double kLeast = 0.02; // a near-0 % app still shows a sliver
      const float height = kAppBarHeight * scale;
      const float width = kAppBarWidth * scale;
      auto bar = ui::node({});
      bar->setSize(width, height);
      put(*bar,
          ui::box({
              .fill = colorSpecFromRole(ColorRole::Fill2),
              .radius = height * 0.5F,
              .width = width,
              .height = height,
          }),
          0.0F, 0.0F);
      put(*bar,
          ui::box({
              .fill = colorSpecFromRole(ColorRole::Label1),
              .radius = height * 0.5F,
              .width = width * static_cast<float>(std::clamp(share / 100.0, kLeast, 1.0)),
              .height = height,
          }),
          0.0F, 0.0F);
      auto amount = ui::row({.justify = FlexJustify::End, .minWidth = kAppValueWidth * scale});
      amount->addChild(quiet(std::move(value), scale));
      return ui::button({
          .contentAlign = ButtonContentAlign::Start,
          .variant = ButtonVariant::Ghost,
          .customPalette = rovingRowPalette(),
          .tooltip = std::move(tip),
          .minHeight = metrics::kGroupRowHeight * scale,
          .paddingV = 0.0F,
          .paddingH = 0.0F,
          .gap = Tokens::spaceP12 * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick = std::move(open),
          .configure = [&](Button& button) {
            button.setAccessible({.role = AccessibleRole::Button, .name = name, .actionName = "press"});
            if (icon != nullptr) {
              button.addChild(std::move(icon));
            }
            button.addChild(
                ui::label({
                    .text = std::move(name),
                    .fontSize = Style::fontSizeBody * scale,
                    .color = colorSpecFromRole(ColorRole::Label1),
                    .maxLines = 1,
                    .ellipsize = TextEllipsize::End,
                    .flexGrow = 1.0F,
                })
            );
            button.addChild(std::move(bar));
            button.addChild(std::move(amount));
            button.addChild(
                ui::glyph({
                    .glyph = Style::rtl() ? "chevron-left" : "chevron-right",
                    .glyphSize = Tokens::sizeSymbolInline * scale,
                    .color = colorSpecFromRole(ColorRole::Label3),
                })
            );
          },
      });
    }

    void addApps(Flex& content, const SettingsPowerContext& ctx, bool tenDays) {
      if (ctx.activity == nullptr) {
        return;
      }
      const float scale = ctx.scale;
      const auto& rows = ctx.activity->activity().rows();
      // One unit list and cgroup read gives the cumulative CPU time the ranking needs; at most once a minute.
      static std::int64_t sampledAt = 0;
      if (rows.empty() && unixNow() - sampledAt > 60) {
        sampledAt = unixNow();
        ctx.activity->sampleOnce(ctx.rebuild);
      }
      std::map<std::string, std::int64_t> screenSeconds;
      if (ctx.screenTime != nullptr && ctx.screenTime->enabled()) {
        for (const auto& app : ctx.screenTime->snapshot(tenDays ? 10 : 1).apps) {
          screenSeconds[app.appKey] = app.total.count();
        }
      }
      const auto onScreen = [&screenSeconds](const ActivityRow& row) -> std::int64_t {
        const auto it = screenSeconds.find(row.appId.empty() ? row.key : row.appId);
        return it == screenSeconds.end() ? 0 : it->second;
      };
      const int tab = appsTab();
      std::vector<BatteryImpact> ranked = rankBatteryImpact(rows, ctx.activityDetails, [tab](const ActivityRow& r) {
        return tab != 2 || !r.hasWindow;
      });
      // The battery tab ranks what the compositor booked per hour, closed apps included: Wh (package energy split by
      // CPU share) where andromeda-system reports RAPL, else CPU time over 10 days.
      std::vector<ActivityRow> pastRows;
      if (tab == 0) {
        const AppEnergyLog& log = logCache().energy;
        const std::int64_t seconds = static_cast<std::int64_t>(tenDays ? 10 * kDay : kDay);
        auto booked = log.wattHours(unixNow(), seconds);
        const bool energy = !booked.empty();
        if (!energy && tenDays) {
          booked = log.cpuSeconds(unixNow(), seconds);
        }
        if (!booked.empty()) {
          ranked = rankAppEnergy(booked, rows, pastRows, energy);
        }
      }
      if (tab == 1) {
        std::ranges::stable_sort(ranked, std::greater{}, [&](const BatteryImpact& b) { return onScreen(*b.row); });
      }
      auto head = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
      head->addChild(
          picker(
              {text("apps-battery"), text("apps-screen"), text("apps-background")}, static_cast<std::size_t>(tab), scale,
              [rebuild = ctx.rebuild](std::size_t index) {
                appsTab() = static_cast<int>(index);
                rebuild();
              }
          )
      );
      const auto open = [&ctx](std::string key) -> std::function<void()> {
        if (!ctx.openActivity) {
          return {};
        }
        return [call = ctx.openActivity, key = std::move(key)] { call(key); };
      };
      if (ctx.openActivity) {
        head->addChild(group::more(text("all-apps"), text("all-apps"), scale, open("")));
      }
      Flex& card = group::add(content, text("apps"), scale, std::move(head));
      const std::int64_t longest = ranked.empty() ? 0 : onScreen(*ranked.front().row);
      for (const BatteryImpact& impact : ranked | std::views::take(kAppsShown)) {
        const std::int64_t screen = onScreen(*impact.row);
        std::string value = tab == 1 && screen > 0 ? hoursMinutes(screen)
            : impact.wattHours >= 0.0              ? std::format("{:.1f} Wh", impact.wattHours)
                                                   : std::format("{:.0f} %", impact.sharePercent);
        const RowIdentity identity = identityFor(*impact.row);
        card.addChild(appRow(
            ctx.appIcon ? ctx.appIcon(identity.icon, Tokens::sizeSymbol * scale) : nullptr, identity.name,
            std::move(value),
            screen > 0 ? i18n::tr("settings.power.on-screen", "time", hoursMinutes(screen)) : text("in-background"),
            tab == 1 && longest > 0 ? 100.0 * static_cast<double>(screen) / static_cast<double>(longest)
                                    : impact.sharePercent,
            scale, open(impact.row->key)
        ));
      }
      if (ranked.empty()) {
        card.setPadding(Tokens::spaceP16 * scale);
        card.addChild(pieces::note(text("no-history"), scale));
      }
      group::rule(card, scale);
    }

  } // namespace

  void fetch(const SettingsPowerContext& ctx, const UPowerDeviceInfo& battery) {
    fetchLogs(ctx.rebuild);
    fetchHistory(*ctx.upower, battery.path, historyCache().tenDays, ctx.rebuild);
    fetchSotHistory(*ctx.upower, battery.path, ctx.rebuild);
  }

  std::string lastFullCharge() {
    std::uint32_t at = 0;
    for (const auto& point : historyCache().charge) {
      if (point.state == BatteryState::FullyCharged || point.value >= 99.5) {
        at = std::max(at, point.time);
      }
    }
    return at == 0 ? std::string{} : dayAndTime(static_cast<std::time_t>(at));
  }

  std::string averageDraw() {
    double sum = 0.0;
    int count = 0;
    for (const auto& point : historyCache().rate) {
      if (point.state == BatteryState::Discharging && point.value > 0.0) {
        sum += point.value;
        ++count;
      }
    }
    return count == 0 ? std::string{} : std::format("{:.1f} W", sum / count);
  }

  std::string momentText(std::int64_t when) {
    const std::time_t at = static_cast<std::time_t>(when);
    const std::time_t now = std::time(nullptr);
    std::tm then{};
    std::tm today{};
    localtime_r(&at, &then);
    localtime_r(&now, &today);
    return then.tm_year == today.tm_year && then.tm_yday == today.tm_yday ? clockTime(when) : dayAndTime(at);
  }

  std::optional<std::int64_t> unpluggedSince(const SettingsPowerContext& ctx, const UPowerDeviceInfo& battery) {
    if (battery.state.state != BatteryState::Discharging) {
      return std::nullopt;
    }
    return sotPeriodStart(periodPoints(ctx, battery.state), SotPeriod::SinceUnplugged);
  }

  std::optional<ScreenHours> screenSinceUnplugged(const SettingsPowerContext& ctx, const UPowerDeviceInfo& battery) {
    if (battery.state.state != BatteryState::Discharging) {
      return std::nullopt;
    }
    const std::int64_t now = unixNow();
    const std::vector<UPowerHistoryPoint> points = periodPoints(ctx, battery.state);
    const std::optional<std::int64_t> start = sotPeriodStart(points, SotPeriod::SinceUnplugged);
    if (!start.has_value() || *start >= now) {
      return std::nullopt;
    }
    const ScreenOnTime sot = screenOnTime(readScreenActivity().spans(*start, now), points, *start, now);
    // Without a single recorded span the time is unknown, not zero.
    if (sot.onSeconds + sot.idleSeconds + sot.offSeconds + sot.sleepSeconds == 0) {
      return std::nullopt;
    }
    return ScreenHours{.on = sot.onSeconds, .idle = sot.idleSeconds};
  }

  void addHistory(Flex& content, const SettingsPowerContext& ctx, const UPowerDeviceInfo& battery) {
    const bool tenDays = historyCache().tenDays;
    Flex& card = addLevel(
        content, tenDays, ctx.scale,
        picker(
            {text("range-day"), text("range-days")}, tenDays ? 1 : 0, ctx.scale,
            [upower = ctx.upower, path = battery.path, rebuild = ctx.rebuild](std::size_t index) {
              historyCache().fetchedAt = 0;
              fetchHistory(*upower, path, index == 1, rebuild);
            }
        )
    );
    addScreen(card, tenDays, ctx.scale);
    addSince(content, ctx, battery.state);
  }

  void addUse(Flex& content, const SettingsPowerContext& ctx) { addApps(content, ctx, historyCache().tenDays); }

} // namespace settings::power_use
