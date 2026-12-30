#include "shell/bar/widgets/battery_widget.h"

#include "dbus/power/power_profiles_service.h"

#include "dbus/upower/upower_service.h"
#include "i18n/i18n.h"
#include "render/scene/input_area.h"
#include "shell/battery_duration.h"
#include "time/time_format.h"
#include "tokens/bar.h"
#include "tokens/island.h"
#include "ui/builders.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <optional>
#include <sstream>
#include <string>
#include <utility>

namespace {

  // An empty node that runs `onChange` when its effective palette tone changes.
  class PaletteToneWatch final : public Node {
  public:
    explicit PaletteToneWatch(std::function<void()> onChange) : m_onChange(std::move(onChange)) {
      setParticipatesInLayout(false);
      setHitTestVisible(false);
    }

  protected:
    void onPaletteToneChanged() override { m_onChange(); }

  private:
    std::function<void()> m_onChange;
  };

  // The bar updates once a minute unless a widget renders seconds, so a shorter
  // interval would never be honoured. The second of slack keeps an update that
  // lands just short of a full minute from pushing the refresh out to two.
  constexpr auto kTooltipForceRefreshInterval = std::chrono::seconds(59);

  // The battery drawings of andromeda-ui/data/symbols.toml; a state mark's body adds the mark's name.
  constexpr const char* kBatteryBody = "andromeda-battery-body";
  // The graphic body has room for about four narrow characters, so durations of an hour or more use a clock-style
  // "2:54" instead of "2h 54m"; shorter ones keep the compact "53m" form.
  std::string formatGraphicDuration(std::int64_t seconds) {
    if (seconds < 3600) {
      return shell::compactBatteryDuration(seconds);
    }
    return std::format("{}:{:02}", seconds / 3600, (seconds % 3600) / 60);
  }

} // namespace

BatteryWidget::BatteryWidget(UPowerService* upower, PowerProfilesService* powerProfiles, Options options)
    : m_upower(upower), m_powerProfiles(powerProfiles), m_deviceSelector(std::move(options.deviceSelector)),
      m_warningThreshold(options.warningThreshold), m_warningColor(options.warningColor),
      m_displayMode(options.displayMode), m_labelContent(options.labelContent), m_showLabel(options.showLabel),
      m_hideWhenPlugged(options.hideWhenPlugged), m_hideWhenFull(options.hideWhenFull) {}

// Vertical bars are too narrow for time or rate text, so they always show the bare percentage; the
// tooltip carries the full detail. Time and rate are only known while the battery is actively charging
// or discharging, and the percentage stands in whenever the selected content has no value to show.
ColorSpec BatteryWidget::toneColor(const ColorSpec& normal) const {
  switch (m_lastTone) {
  case BatteryTone::Charging:
    return colorSpecFromRole(ColorRole::Success);
  case BatteryTone::Low:
  case BatteryTone::Critical:
    return m_warningColor;
  case BatteryTone::Saver:
    return colorSpecFromRole(ColorRole::Warning);
  default:
    return normal;
  }
}

std::string BatteryWidget::buildLabelText(int pct, const UPowerState& state) const {
  if (state.state == BatteryState::Unknown) {
    return "\u2014";
  }
  if (m_isVertical) {
    return std::to_string(pct);
  }

  switch (m_labelContent) {
  case BatteryLabelContent::Time: {
    const bool graphic = m_displayMode == BatteryDisplayMode::Graphic;
    if (state.state == BatteryState::Discharging && state.timeToEmpty > 0) {
      return graphic ? formatGraphicDuration(state.timeToEmpty) : shell::compactBatteryDuration(state.timeToEmpty);
    }
    if (state.state == BatteryState::Charging && state.timeToFull > 0) {
      return graphic ? formatGraphicDuration(state.timeToFull) : shell::compactBatteryDuration(state.timeToFull);
    }
    break;
  }
  case BatteryLabelContent::Rate:
    if (state.energyRate > 0.0) {
      if (m_displayMode == BatteryDisplayMode::Graphic) {
        return state.energyRate < 1.0 ? "<1W" : std::format("{:.0F}W", state.energyRate);
      }
      return std::format("{:.1F} W", state.energyRate);
    }
    break;
  case BatteryLabelContent::Percent:
    break;
  }
  return std::format("{}%", pct);
}

void BatteryWidget::create() {
  auto container = ui::inputArea({});
  setRoot(std::move(container));

  if (m_displayMode == BatteryDisplayMode::Graphic) {
    createGraphicMode();
  } else if (m_displayMode == BatteryDisplayMode::Glyph) {
    createGlyphMode();
  } else {
    createLabelOnlyMode();
  }
}

void BatteryWidget::createGraphicMode() {
  auto* container = static_cast<InputArea*>(root());

  container->addChild(ui::glyph({.out = &m_body, .glyph = kBatteryBody}));
  auto levelClip = std::make_unique<Node>();
  levelClip->setClipChildren(true);
  levelClip->setHitTestVisible(false);
  levelClip->addChild(ui::glyph({.out = &m_level, .glyph = kBatteryBody}));
  m_levelClip = container->addChild(std::move(levelClip));
  container->addChild(ui::glyph({.out = &m_nub, .glyph = "andromeda-battery-nub"}));

  if (m_showLabel) {
    container->addChild(
        ui::label({
            .out = &m_overlayLabel,
            .fontWeight = labelFontWeight(),
            .fontFamily = labelFontFamily(),
            .color = widgetForegroundOr(colorSpecFromRole(ColorRole::Label1)),
            .textAlign = TextAlign::Center,
        })
    );
    m_overlayLabel->setFontFeatures("tnum");
  }

  container->addChild(
      ui::glyph({
          .out = &m_stateMark,
          .color = widgetForegroundOr(colorSpecFromRole(ColorRole::Label1)),
          .visible = false,
      })
  );

  // syncPalette() bakes resolved colours, so a tone change (attach under the bar, glass slider) re-runs it.
  auto toneWatch = std::make_unique<PaletteToneWatch>([this] {
    syncPalette();
    requestRedraw();
  });
  root()->addChild(std::move(toneWatch));
  syncPalette();
  m_paletteConn = paletteChanged().connect([this] {
    syncPalette();
    requestRedraw();
  });
}

void BatteryWidget::createGlyphMode() {
  auto* container = static_cast<InputArea*>(root());

  container->addChild(
      ui::glyph({
          .out = &m_glyph,
          .glyph = "battery-4",
          .glyphSize = Tokens::componentBarIcon * m_contentScale,
          .color = widgetIconColorOr(colorSpecFromRole(ColorRole::Label1)),
      })
  );

  container->addChild(
      ui::label({
          .out = &m_label,
          .fontSize = Style::fontSizeBody * fontScale(),
          .fontWeight = labelFontWeight(),
          .fontFamily = labelFontFamily(),
          .visible = m_showLabel,
      })
  );
}

void BatteryWidget::createLabelOnlyMode() {
  auto* container = static_cast<InputArea*>(root());

  container->addChild(
      ui::label({
          .out = &m_label,
          .fontSize = Style::fontSizeBody * fontScale(),
          .fontWeight = labelFontWeight(),
          .fontFamily = labelFontFamily(),
          .visible = m_showLabel,
      })
  );
}

void BatteryWidget::doLayout(Renderer& renderer, float containerWidth, float containerHeight) {
  auto* rootNode = root();
  if (rootNode == nullptr) {
    return;
  }
  m_isVertical = containerHeight > containerWidth;
  syncState(renderer);

  if (m_displayMode == BatteryDisplayMode::Graphic) {
    layoutGraphicMode(renderer);
  } else if (m_displayMode == BatteryDisplayMode::Glyph) {
    layoutGlyphMode(renderer, containerWidth, containerHeight);
  } else {
    layoutLabelOnlyMode(renderer, containerWidth, containerHeight);
  }
}

void BatteryWidget::layoutGraphicMode(Renderer& renderer) {
  auto* rootNode = root();
  if (m_body == nullptr || m_levelClip == nullptr || m_nub == nullptr || rootNode == nullptr) {
    return;
  }

  // A 20 x 11 body and its nub, 22 wide, in a 16 unit icon row; s scales those units to the bar's icon. Vertical bars
  // centre it in a 22 unit box (R9) with the percent under it; horizontal bars give it 1 at each side.
  const float s = Tokens::componentBarIcon / 16.0F * m_contentScale;
  const float boxW = (m_isVertical ? 22.0F : 24.0F) * s;
  const float boxH = 16.0F * s;
  float labelW = 0.0F;
  float labelH = 0.0F;
  if (m_overlayLabel != nullptr && m_overlayLabel->visible()) {
    m_overlayLabel->setFontSize(Style::fontSizeCaption * fontScale());
    m_overlayLabel->measure(renderer);
    labelW = m_overlayLabel->width();
    labelH = m_overlayLabel->height();
  }
  const float gap = labelW > 0.0F ? Tokens::componentIslandGap * m_contentScale : 0.0F;
  const float rootW = m_isVertical ? std::max(boxW, labelW) : boxW + gap + labelW;
  const float boxX = m_isVertical ? std::round((rootW - boxW) * 0.5F) : 0.0F;
  if (labelW > 0.0F) {
    m_overlayLabel->setPosition(
        m_isVertical ? std::round((rootW - labelW) * 0.5F) : boxW + gap,
        m_isVertical ? boxH : std::round((boxH - labelH) * 0.5F)
    );
  }
  const float bodyX = std::round(boxX + (boxW - 22.0F * s) * 0.5F);
  for (Glyph* glyph : {m_body, m_level, m_nub, m_stateMark}) {
    glyph->setGlyphSize(20.0F * s);
    glyph->measure(renderer);
  }
  const float bodyY = std::round((boxH - m_body->height()) * 0.5F);
  m_body->setPosition(bodyX, bodyY);
  m_levelClip->setPosition(bodyX, bodyY);
  m_stateMark->setPosition(bodyX, bodyY);
  m_nub->setPosition(bodyX + 20.5F * s, bodyY);
  updateLevelClip();
  rootNode->setSize(rootW, m_isVertical && labelW > 0.0F ? boxH + labelH : boxH);
}

void BatteryWidget::layoutGlyphMode(Renderer& renderer, float /*containerWidth*/, float /*containerHeight*/) {
  auto* rootNode = root();
  if (m_glyph == nullptr || rootNode == nullptr) {
    return;
  }

  m_glyph->measure(renderer);

  if (m_label != nullptr && m_showLabel) {
    m_label->measure(renderer);

    if (m_isVertical) {
      const float w = std::max(m_glyph->width(), m_label->width());
      m_glyph->setPosition(std::round((w - m_glyph->width()) * 0.5F), 0.0F);
      m_label->setPosition(std::round((w - m_label->width()) * 0.5F), m_glyph->height());
      rootNode->setSize(w, m_glyph->height() + m_label->height());
    } else {
      const float h = std::max(m_glyph->height(), m_label->height());
      m_glyph->setPosition(0.0F, std::round((h - m_glyph->height()) * 0.5F));
      m_label->setPosition(m_glyph->width() + Style::spaceXs, std::round((h - m_label->height()) * 0.5F));
      rootNode->setSize(m_label->x() + m_label->width(), h);
    }
  } else {
    rootNode->setSize(m_glyph->width(), m_glyph->height());
  }
}

void BatteryWidget::layoutLabelOnlyMode(Renderer& renderer, float /*containerWidth*/, float /*containerHeight*/) {
  auto* rootNode = root();
  if (m_label == nullptr || rootNode == nullptr) {
    return;
  }

  m_label->setFontSize((m_isVertical ? Style::fontSizeCaption : Style::fontSizeBody) * fontScale());
  m_label->measure(renderer);
  rootNode->setSize(m_label->width(), m_label->height());
}

void BatteryWidget::updateLevelClip() {
  if (m_levelClip == nullptr || m_body == nullptr) {
    return;
  }
  // A nearly empty battery keeps a sliver that still reads as a level.
  const float fraction = std::clamp(m_animatedPct / 100.0F, 0.15F, 1.0F);
  m_levelClip->setFrameSize(m_body->width() * fraction, m_body->height());
}

void BatteryWidget::syncPalette() {
  const ColorSpec normalFg = widgetForegroundOr(colorSpecFromRole(ColorRole::Label1));
  const auto faded = [&normalFg](float alpha) {
    ColorSpec color = normalFg;
    color.alpha *= alpha;
    return color;
  };
  // Rulebook 10: an unlit part at 32 %, a secondary part at 40 %.
  m_body->setColor(faded(0.32F));
  m_level->setColor(toneColor(normalFg));
  m_nub->setColor(faded(0.4F));
  // The percent beside the symbol keeps the bar's ink: a tone colour (charging green) can match a bare bar's backdrop
  // and vanish. The level carries the tone.
  if (m_overlayLabel != nullptr) {
    m_overlayLabel->setColor(normalFg);
  }
  m_stateMark->setColor(m_lastTone == BatteryTone::Critical ? toneColor(normalFg) : normalFg);
}

void BatteryWidget::doUpdate(Renderer& renderer) { syncState(renderer); }

void BatteryWidget::onFrameTick(float /*deltaMs*/) { requestRedraw(); }

bool BatteryWidget::needsFrameTick() const { return m_displayMode == BatteryDisplayMode::Graphic && m_fillAnim != 0; }

void BatteryWidget::syncState(Renderer& renderer) {
  if (m_upower == nullptr) {
    return;
  }

  const auto s = m_upower->stateForDevice(m_deviceSelector);
  const bool saver = m_powerProfiles != nullptr && m_powerProfiles->powerSaverActive();
  const BatteryTone tone = batteryTone(
      s.state, static_cast<int>(std::round(s.percentage)), s.pluggedIn(), m_warningThreshold, saver
  );

  const auto now = std::chrono::steady_clock::now();
  const bool forceTimeRefresh = (m_lastTooltipRefreshTime == std::chrono::steady_clock::time_point{})
      || (now - m_lastTooltipRefreshTime >= kTooltipForceRefreshInterval);

  if (s.percentage == m_lastPct
      && s.state == m_lastState
      && s.pluggedIn() == m_lastPluggedIn
      && s.isPresent == m_lastPresent
      && s.energyRate == m_lastEnergyRate
      && s.timeToEmpty == m_lastTimeToEmpty
      && tone == m_lastTone
      && m_isVertical == m_lastVertical
      && !forceTimeRefresh) {
    return;
  }

  const bool firstLevel = m_lastPct < 0.0 || !m_lastPresent;
  m_lastPct = s.percentage;
  m_lastState = s.state;
  m_lastPluggedIn = s.pluggedIn();
  m_lastPresent = s.isPresent;
  m_lastTone = tone;
  m_lastEnergyRate = s.energyRate;
  m_lastTimeToEmpty = s.timeToEmpty;
  m_lastVertical = m_isVertical;
  m_lastTooltipRefreshTime = now;

  const bool isPluggedIn = s.pluggedIn();

  const bool hasVisibleContent = m_displayMode != BatteryDisplayMode::None || m_showLabel;

  const bool showWidget = s.isPresent
      && hasVisibleContent
      && !(m_hideWhenPlugged && isPluggedIn)
      && (!m_hideWhenFull || (s.state != BatteryState::FullyCharged && s.state != BatteryState::PendingCharge));

  auto* rootNode = root();
  if (rootNode != nullptr) {
    rootNode->setVisible(showWidget);
    rootNode->setParticipatesInLayout(showWidget);
  }

  if (!showWidget) {
    return;
  }

  const int pct = static_cast<int>(std::round(s.percentage));

  if (m_displayMode == BatteryDisplayMode::Graphic) {
    syncPalette();

    // Whole percent: UPower's fractional percentage changes on every poll and would redraw a sub-pixel change.
    const auto newPct = static_cast<float>(pct);
    // The first level has nothing to move from, and a 1 % step moves the fill by a fraction of a pixel: both snap.
    if (m_animations != nullptr && !firstLevel && std::abs(m_animatedPct - newPct) > 1.5F) {
      m_fillAnim = m_animations->drive(
          m_fillAnim, m_animatedPct, newPct, Style::spring(Tokens::springMove),
          [this](float v) {
            m_animatedPct = v;
            updateLevelClip();
            requestRedraw();
          },
          [this] { m_fillAnim = 0; }, this
      , 0.0F, Unit::Px);
      requestFrameTick();
    } else {
      m_animatedPct = newPct;
      updateLevelClip();
    }

    // Graphic mode label
    if (m_overlayLabel != nullptr && m_showLabel) {
      m_overlayLabel->setText(buildLabelText(pct, s));
      m_overlayLabel->measure(renderer);
    }

    const char* mark = batteryToneGlyph(tone, s.state);
    const std::string body = mark != nullptr ? std::format("{}-{}", kBatteryBody, mark) : std::string(kBatteryBody);
    m_body->setGlyph(body);
    m_level->setGlyph(body);
    if (mark != nullptr) {
      m_stateMark->setGlyph(std::format("andromeda-battery-{}", mark));
    }
    m_stateMark->setVisible(mark != nullptr);
    m_levelClip->setVisible(tone != BatteryTone::Unknown);

    if (m_overlayLabel != nullptr) {
      m_overlayLabel->setVisible(m_showLabel);
    }
  } else if (m_displayMode == BatteryDisplayMode::Glyph) {
    const ColorSpec iconColor = toneColor(widgetIconColorOr(colorSpecFromRole(ColorRole::Label1)));
    // The icon carries the tone; the percent keeps the ink (see syncPalette).
    const ColorSpec labelColor = widgetForegroundOr(colorSpecFromRole(ColorRole::Label1));

    if (m_glyph != nullptr) {
      m_glyph->setGlyph(batteryGlyphName(s.percentage, s.state, s.powerSupply));
      m_glyph->setGlyphSize(Tokens::componentBarIcon * m_contentScale);
      m_glyph->setColor(iconColor);
      m_glyph->measure(renderer);
    }

    if (m_label != nullptr && m_showLabel) {
      m_label->setFontSize((m_isVertical ? Style::fontSizeCaption : Style::fontSizeBody) * fontScale());
      m_label->setText(buildLabelText(pct, s));
      m_label->setColor(labelColor);
      m_label->measure(renderer);
    }
  } else if (m_displayMode == BatteryDisplayMode::None) {
    // Alone the percent says only what needs an eye: a low battery. Charging green vanishes on a coloured wallpaper.
    const ColorSpec ink = widgetForegroundOr(colorSpecFromRole(ColorRole::Label1));
    const ColorSpec fgColor = m_lastTone == BatteryTone::Charging ? ink : toneColor(ink);

    if (m_label != nullptr && m_showLabel) {
      m_label->setFontSize((m_isVertical ? Style::fontSizeCaption : Style::fontSizeBody) * fontScale());
      m_label->setText(buildLabelText(pct, s));
      m_label->setColor(fgColor);
      m_label->measure(renderer);
    }
  }

  // Tooltip (both modes)
  if (rootNode != nullptr) {
    auto devices = m_upower->batteryDevices();
    auto laptopEnd =
        std::ranges::stable_partition(devices, [](const UPowerDeviceInfo& d) { return d.isLaptopBattery(); }).begin();
    int laptopBatteryCount = static_cast<int>(laptopEnd - devices.begin());

    std::vector<TooltipRow> rows;
    int laptopBatteryIndex = 0;
    for (const auto& dev : devices) {
      std::string name;
      if (dev.isLaptopBattery()) {
        name = (laptopBatteryCount > 1)
            ? i18n::tr("power.battery.tooltip.device-numbered", "index", ++laptopBatteryIndex)
            : i18n::tr("power.battery.tooltip.device");
      } else {
        name = !dev.model.empty()
            ? dev.model
            : (!dev.nativePath.empty() ? dev.nativePath : i18n::tr("power.battery.tooltip.unknown-device"));
      }
      int dp = static_cast<int>(std::round(dev.state.percentage));
      rows.push_back({std::move(name), std::to_string(dp) + "%"});

      if (dev.isLaptopBattery()) {
        rows.push_back({i18n::tr("power.battery.tooltip.status"), batteryStateLabel(dev.state.state)});

        if (dev.state.state == BatteryState::Discharging && dev.state.timeToEmpty > 0) {
          auto dur = formatDuration(std::chrono::seconds(dev.state.timeToEmpty));
          rows.push_back({i18n::tr("power.battery.tooltip.time-left"), std::move(dur)});
        } else if (dev.state.timeToFull > 0) {
          auto dur = formatDuration(std::chrono::seconds(dev.state.timeToFull));
          rows.push_back({i18n::tr("power.battery.tooltip.time-to-full"), std::move(dur)});
        }

        if (dev.state.energyRate > 0.0) {
          std::ostringstream oss;
          oss << std::fixed;
          oss.precision(1);
          oss << dev.state.energyRate << " W";
          rows.push_back({i18n::tr("power.battery.tooltip.rate"), oss.str()});
        }

        if (const std::optional<double> health = dev.healthPercent()) {
          rows.push_back({i18n::tr("power.battery.tooltip.health"), std::format("{:.0F}%", *health)});
        }
      }
    }
    if (!rows.empty()) {
      static_cast<InputArea*>(rootNode)->setTooltip(std::move(rows));
    } else {
      static_cast<InputArea*>(rootNode)->clearTooltip();
    }
  }

  requestRedraw();
}
