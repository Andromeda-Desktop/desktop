#include "shell/desktop/cards/battery_card.h"

#include "alerts/battery_settings.h"
#include "config/config_service.h"
#include "config/locale_settings.h"
#include "dbus/link/link_phone_state.h"
#include "i18n/i18n.h"
#include "shell/desktop/cards/card_color.h"
#include "shell/desktop/cards/card_samples.h"
#include "shell/panel/panel_manager.h"
#include "alerts/battery_warning_monitor.h"
#include "time/time_format.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/glyph.h"
#include "ui/controls/label.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <format>

namespace desktop_cards {

  namespace {

    using desktop_widgets::WidgetSize;

    constexpr float kTrackInk = 0.26F;
    // The large card's device bars end here; they begin at the mockup's place, or after a long name.
    constexpr float kLargeBarEnd = 267.0F;
    constexpr float kLargeBarStart = 121.0F;
    constexpr float kLargeBarLatest = 184.0F;
    // A laptop with no devices lets its curve reach down to the card's lower padding.
    constexpr float kTallCurve = 204.0F;
    constexpr std::uint32_t kHistoryPoints = 150;

    void openBattery() {
      if (PanelManager* panels = PanelManager::current(); panels != nullptr) {
        panels->openPanel("control-center", PanelOpenRequest{.context = "power"});
      }
    }

    int deviceOrder(UPowerDeviceType type) {
      switch (type) {
      case UPowerDeviceType::Phone:
      case UPowerDeviceType::Pda:
      case UPowerDeviceType::Tablet:
        return 0;
      case UPowerDeviceType::Headset:
      case UPowerDeviceType::Headphones:
      case UPowerDeviceType::Speakers:
      case UPowerDeviceType::OtherAudio:
        return 1;
      case UPowerDeviceType::Mouse:
      case UPowerDeviceType::Keyboard:
      case UPowerDeviceType::Touchpad:
      case UPowerDeviceType::Pen:
        return 2;
      default:
        return 3;
      }
    }

    std::string deviceName(const UPowerDeviceInfo& device) {
      if (!device.model.empty()) {
        return device.model;
      }
      return !device.vendor.empty() ? device.vendor : i18n::tr("control-center.power.unknown-device");
    }

    Box* addBox(Node& parent) {
      auto* box = static_cast<Box*>(parent.addChild(ui::box({})));
      box->setHitTestVisible(false);
      return box;
    }

    Glyph* addGlyph(Node& parent) { return static_cast<Glyph*>(parent.addChild(std::make_unique<Glyph>())); }

  } // namespace

  BatteryCard::BatteryCard(WidgetSize size, Services services) : WidgetCard(size), m_services(services) {}

  void BatteryCard::build(Node& content) {
    setGlassInks({{.ink = white(kInkDimmed)}, {.ink = kAmber}});
    setCardAction(i18n::tr("desktop-widgets.cards.battery.open"), openBattery);
    m_content = content.addChild(ui::node({}));
    Node& parent = *m_content;
    m_caption = addText(parent);
    m_bolt = addGlyph(parent);
    m_percent = addText(parent);
    m_time = addText(parent);
    m_until = addText(parent);
    m_track = addBox(parent);
    m_fill = addBox(parent);
    m_rule = addBox(parent);
    for (Label*& hour : m_hours) {
      hour = addText(parent);
    }
    for (RowNodes& row : m_rows) {
      row = {addGlyph(parent), addText(parent), addGlyph(parent), addBox(parent), addBox(parent), addText(parent)};
    }
    m_more = addText(parent);
  }

  BatteryInput BatteryCard::facts() const {
    if (sampled()) {
      return sample::battery();
    }
    BatteryInput input;
    input.now = std::chrono::system_clock::now();
    input.history = m_history;
    input.curveAt = m_historyAt.value_or(input.now);
    static const BatteryConfig kNoConfig;
    const BatteryConfig* config = &kNoConfig;
    if (m_services.config != nullptr) {
      config = &batterySettings(m_services.config->config());
      const std::string& format = localeSettings(m_services.config->config()).timeFormat;
      input.hour24 = format.empty() || formatIs24Hour(format);
    }
    std::vector<std::string> phones;
    if (const UPowerService* upower = m_services.upower; upower != nullptr) {
      const UPowerDeviceInfo* system = upower->defaultSystemBattery();
      if (const UPowerState& state = upower->state(); system != nullptr && state.isPresent) {
        input.computer = BatteryComputer{
            .percent = state.percentage,
            .state = state.state,
            .pluggedIn = state.pluggedIn(),
            .timeToEmpty = state.timeToEmpty,
            .timeToFull = state.timeToFull,
            .lowThreshold = batteryWarningThresholdForDevice(*config, *system, system),
        };
      }
      for (const UPowerDeviceInfo& device : upower->batteryDevices()) {
        if (device.powerSupply) {
          continue;
        }
        const std::string name = deviceName(device);
        if (device.type == UPowerDeviceType::Phone) {
          phones.push_back(name);
        }
        input.devices.push_back({
            .id = device.path,
            .name = name,
            .glyph = batteryDeviceGlyphName(device.type, name),
            .percent = device.state.percentage,
            .charging = device.state.state == BatteryState::Charging,
            .lowThreshold = batteryWarningThresholdForDevice(*config, device, system),
            .order = deviceOrder(device.type),
        });
      }
    }
    if (m_services.link != nullptr) {
      for (const LinkDevice& device : m_services.link->devices()) {
        const LinkStatus* status = device.connected ? m_services.link->status(device.id) : nullptr;
        // The same phone may also reach UPower over Bluetooth.
        if (status == nullptr || std::ranges::contains(phones, device.name)) {
          continue;
        }
        input.devices.push_back({
            .id = device.id,
            .name = device.name,
            .glyph = batteryDeviceGlyphName(UPowerDeviceType::Phone),
            .percent = static_cast<double>(status->battery),
            .charging = status->charging,
            .lowThreshold = 0,
            .order = deviceOrder(UPowerDeviceType::Phone),
        });
      }
    }
    return input;
  }

  // Asks again when the level or the charging state changes, and each hour as the curve moves on.
  void BatteryCard::fetchHistory() {
    if (sampled() || size() != WidgetSize::Large || m_services.upower == nullptr) {
      return;
    }
    const UPowerDeviceInfo* system = m_services.upower->defaultSystemBattery();
    if (system == nullptr) {
      m_history.clear();
      m_historyAt.reset();
      m_historyKey.clear();
      return;
    }
    const auto now = std::chrono::system_clock::now();
    const std::time_t raw = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
    localtime_r(&raw, &tm);
    const UPowerState& state = m_services.upower->state();
    std::string key = std::format(
        "{}\n{}\n{}\n{} {}", system->path, std::round(state.percentage), static_cast<int>(state.state), tm.tm_yday,
        tm.tm_hour
    );
    if (key == m_historyKey) {
      return;
    }
    m_historyKey = std::move(key);
    const auto span = batteryCurvePast(now) + std::chrono::hours{1};
    m_services.upower->requestHistory(
        system->path, "charge", static_cast<std::uint32_t>(span.count()), kHistoryPoints,
        [this, now, alive = std::weak_ptr<void>(m_alive)](std::vector<UPowerHistoryPoint> points) {
          if (alive.expired()) {
            return;
          }
          m_history = std::move(points);
          m_historyAt = now;
          requestUpdate();
        }
    );
  }

  bool BatteryCard::sync() {
    fetchHistory();
    BatteryCardData card = batteryCard(facts(), size());
    if (m_synced && card == m_card) {
      return false;
    }
    m_synced = true;
    m_card = std::move(card);
    return true;
  }

  std::optional<std::chrono::milliseconds> BatteryCard::nextChange() const {
    // Only the curve's hours move by the clock.
    if (size() != WidgetSize::Large || !m_card.computer) {
      return std::nullopt;
    }
    const auto now = std::chrono::system_clock::now();
    const std::time_t raw = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
    localtime_r(&raw, &tm);
    return std::chrono::seconds{3600 - tm.tm_min * 60 - tm.tm_sec};
  }

  void BatteryCard::updateGround() {
    const float height = m_card.rows.empty() ? kTallCurve : kChargeHeight;
    if (!m_card.computer) {
      if (m_paintedHeight != 0.0F) {
        m_paintedHeight = 0.0F;
        setGround({});
      }
      return;
    }
    if (height == m_paintedHeight && m_card.curve == m_painted) {
      return;
    }
    m_painted = m_card.curve;
    m_paintedHeight = height;
    setGround([curve = m_painted, height](float pixelsPerUnit) {
      return paintBatteryCurve(curve, height, pixelsPerUnit);
    });
  }

  void BatteryCard::present(Renderer& renderer) {
    showNotice(renderer, m_card.notice, {});
    m_content->setVisible(m_card.notice.title.empty());
    if (size() == WidgetSize::Large) {
      updateGround();
    }
    if (!m_card.notice.title.empty()) {
      return;
    }
    presentComputer(renderer);
    presentRows(renderer);
  }

  void
  BatteryCard::presentBar(Box& track, Box& fill, float x, float y, float width, float height, float level, bool low) {
    track.setVisible(true);
    track.setPosition(std::round(px(x)), std::round(px(y)));
    track.setSize(px(width), px(height));
    track.setRadius(px(height * 0.5F));
    track.setFill(white(kTrackInk));
    fill.setVisible(level > 0.0F);
    fill.setPosition(std::round(px(x)), std::round(px(y)));
    fill.setSize(px(std::max(height, width * level)), px(height));
    fill.setRadius(px(height * 0.5F));
    fill.setFill(low ? kAmber : white(1.0F));
  }

  void BatteryCard::presentComputer(Renderer& renderer) {
    const bool small = size() == WidgetSize::Small || size() == WidgetSize::Mini;
    const bool large = size() == WidgetSize::Large;
    const bool devices = !m_card.rows.empty() || !m_card.more.empty();
    // A small card with devices lists the computer as its first row.
    const bool shown = m_card.computer && !(small && devices);
    const float left = small ? 16.0F : 20.0F;

    text(
        *m_caption, renderer, CardText::Footnote,
        shown ? i18n::tr("desktop-widgets.cards.battery.computer") : std::string{}, left, 16.0F, 96.0F, kInkDimmed
    );
    m_bolt->setVisible(shown && m_card.charging);
    if (m_bolt->visible()) {
      m_bolt->setGlyph("bolt-filled");
      m_bolt->setGlyphSize(px(12.0F));
      m_bolt->setColor(white(1.0F));
      m_bolt->measure(renderer);
      m_bolt->setPosition(std::round(px(left + 4.0F) + m_caption->width()), std::round(px(18.0F)));
    }
    text(*m_percent, renderer, CardText::Hero, shown ? m_card.percent : "", left - 2.0F, 32.0F, 140.0F);
    if (m_card.low) {
      m_percent->setColor(kAmber);
    }

    const std::string time = shown ? m_card.time : std::string{};
    // The medium card has room for the time of day only when no device takes its right half.
    const std::string until = shown && (large || (!small && !devices)) ? m_card.until : std::string{};
    if (large) {
      textRight(*m_time, renderer, CardText::Body, time, 316.0F, 16.0F, 180.0F);
      textRight(*m_until, renderer, CardText::Footnote, until, 316.0F, 32.0F, 180.0F, kInkSecondary);
    } else {
      text(*m_time, renderer, CardText::Footnote, time, left, 92.0F, small ? 128.0F : 144.0F, kInkSecondary);
      textRight(*m_until, renderer, CardText::Footnote, until, 316.0F, 16.0F, 180.0F, kInkSecondary);
    }
    if (shown && !large) {
      presentBar(*m_track, *m_fill, left, 126.0F, small ? 128.0F : 120.0F, 4.0F, m_card.level, m_card.low);
    } else {
      m_track->setVisible(false);
      m_fill->setVisible(false);
    }

    const bool curve = large && m_card.computer;
    const float labels = kChargeY + (devices ? kChargeHeight : kTallCurve) + 4.0F;
    for (std::size_t i = 0; i < m_hours.size(); ++i) {
      const std::string_view hour = curve && i < m_card.hours.size() ? std::string_view(m_card.hours[i]) : "";
      const float x = kChargeX + static_cast<float>(i) * kChargeWidth / 3.0F;
      if (i == 0) {
        text(*m_hours[i], renderer, CardText::Caption, hour, x, labels, 48.0F, kInkArtist);
      } else if (i + 1 == m_hours.size()) {
        textRight(*m_hours[i], renderer, CardText::Caption, hour, x, labels, 48.0F, kInkArtist);
      } else {
        textCentred(*m_hours[i], renderer, CardText::Caption, hour, x, labels, 48.0F, kInkArtist);
      }
    }
    m_rule->setVisible(curve && devices);
    m_rule->setPosition(std::round(px(Tokens::spaceP20)), std::round(px(196.0F)));
    m_rule->setSize(px(cardUnits(size()).width - Tokens::spaceP20 * 2.0F), std::max(1.0F, std::round(px(1.0F))));
    m_rule->setFill(white(0.2F));
  }

  void BatteryCard::presentRows(Renderer& renderer) {
    const bool small = size() == WidgetSize::Small || size() == WidgetSize::Mini;
    const bool large = size() == WidgetSize::Large;
    const bool devices = !m_card.rows.empty() || !m_card.more.empty();

    std::vector<BatteryRow> rows;
    if (small && m_card.computer && devices) {
      rows.push_back({
          .name = i18n::tr("desktop-widgets.cards.battery.computer"),
          .glyph = "device-laptop",
          .percent = m_card.percent,
          .level = m_card.level,
          .low = m_card.low,
          .charging = m_card.charging,
      });
    }
    rows.insert(rows.end(), m_card.rows.begin(), m_card.rows.end());

    RowPlace place;
    float top = 14.0F;
    float pitch = 34.0F;
    if (large) {
      top = m_card.computer ? 210.0F : 20.0F;
      pitch = m_card.computer ? 40.0F : 44.0F;
      place = {.symbol = 20.0F, .symbolX = 20.0F, .nameX = 52.0F, .right = 316.0F, .barX = kLargeBarStart, .bar = 3.0F};
      float widest = 0.0F;
      for (std::size_t i = 0; i < rows.size() && i < m_rows.size(); ++i) {
        text(*m_rows[i].name, renderer, CardText::Body, rows[i].name, place.nameX, top, kLargeBarLatest - place.nameX);
        widest = std::max(widest, m_rows[i].name->width() / px(1.0F) + (rows[i].charging ? 16.0F : 0.0F));
      }
      place.barX = std::clamp(place.nameX + widest + 12.0F, kLargeBarStart, kLargeBarLatest);
      place.barWidth = kLargeBarEnd - place.barX;
    } else if (!small) {
      top = 20.0F;
      pitch = 42.0F;
      const float left = m_card.computer ? 176.0F : 20.0F;
      place = {
          .symbolX = left, .nameX = left + 24.0F, .right = 316.0F, .barX = left, .barWidth = 316.0F - left
      };
    } else {
      place.nameX = 38.0F;
    }

    for (std::size_t i = 0; i < m_rows.size(); ++i) {
      RowNodes& nodes = m_rows[i];
      if (i >= rows.size()) {
        for (Node* node : std::initializer_list<Node*>{
                 nodes.symbol, nodes.name, nodes.bolt, nodes.track, nodes.fill, nodes.percent
             }) {
          node->setVisible(false);
        }
        continue;
      }
      place.y = top + static_cast<float>(i) * pitch;
      place.barY = large ? place.y + 9.0F : place.y + (small ? 20.0F : 22.0F);
      presentRow(renderer, nodes, rows[i], place);
    }

    text(
        *m_more, renderer, CardText::Footnote, m_card.more, place.nameX,
        top + static_cast<float>(rows.size()) * pitch + (large ? 2.0F : 0.0F), 120.0F, kInkDimmed
    );
  }

  void BatteryCard::presentRow(Renderer& renderer, RowNodes& nodes, const BatteryRow& row, const RowPlace& place) {
    const bool large = size() == WidgetSize::Large;
    const CardText style = large ? CardText::Body : CardText::Footnote;
    const float line = large ? place.y + 2.0F : place.y;

    nodes.symbol->setVisible(true);
    setOutlineGlyph(*nodes.symbol, row.glyph);
    nodes.symbol->setGlyphSize(px(place.symbol));
    nodes.symbol->setColor(white(1.0F));
    nodes.symbol->measure(renderer);
    nodes.symbol->setPosition(std::round(px(place.symbolX)), std::round(px(place.y)));

    textRight(*nodes.percent, renderer, style, row.percent, place.right, line, 48.0F, large ? kInk : kInkArtist);
    if (row.low) {
      nodes.percent->setColor(kAmber);
    }
    const float bolt = row.charging ? 16.0F : 0.0F;
    const float room = large ? place.barX - place.nameX - 8.0F - bolt
                             : place.right - place.nameX - nodes.percent->width() / px(1.0F) - 8.0F - bolt;
    text(*nodes.name, renderer, style, row.name, place.nameX, line, room);

    nodes.bolt->setVisible(row.charging);
    if (row.charging) {
      nodes.bolt->setGlyph("bolt-filled");
      nodes.bolt->setGlyphSize(px(12.0F));
      nodes.bolt->setColor(white(1.0F));
      nodes.bolt->measure(renderer);
      nodes.bolt->setPosition(
          std::round(px(place.nameX + 4.0F) + nodes.name->width()), std::round(px(line + 2.0F))
      );
    }
    presentBar(*nodes.track, *nodes.fill, place.barX, place.barY, place.barWidth, place.bar, row.level, row.low);
  }

} // namespace desktop_cards
