#include "shell/desktop/cards/system_card.h"

#include "i18n/i18n.h"
#include "shell/desktop/cards/card_color.h"
#include "shell/desktop/cards/card_samples.h"
#include "shell/panel/panel_manager.h"
#include "system/system_monitor_service.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/label.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <thread>
#include <utility>

namespace desktop_cards {

  namespace {

    using desktop_widgets::WidgetSize;

    constexpr float kTrackInk = 0.26F;
    // A meter of the small card.
    constexpr float kMeterLength = 128.0F;
    constexpr float kMeterLine = 4.0F;

    void openSystem() {
      if (PanelManager* panels = PanelManager::current(); panels != nullptr) {
        panels->openPanel("control-center", PanelOpenRequest{.context = "detail-system"});
      }
    }

    Box* addBox(Node& parent) {
      auto* box = static_cast<Box*>(parent.addChild(ui::box({})));
      box->setHitTestVisible(false);
      return box;
    }

  } // namespace

  SystemCard::SystemCard(WidgetSize size, SystemMonitorService& monitor) : WidgetCard(size), m_monitor(monitor) {
    // The disk with the user's own files: it is the one that fills up.
    const char* home = std::getenv("HOME");
    m_disk = home != nullptr && *home != '\0' ? home : "/";
  }

  SystemCard::~SystemCard() { hold(false); }

  void SystemCard::hold(bool on) {
    if (sampled() || m_held == on) {
      return;
    }
    m_held = on;
    if (on) {
      m_monitor.retainResting();
      m_monitor.retainDiskPath(m_disk);
    } else {
      m_monitor.releaseDiskPath(m_disk);
      m_monitor.releaseResting();
    }
  }

  void SystemCard::onShownChanged(bool shown) { hold(shown); }

  void SystemCard::build(Node& content) {
    hold(isShown());
    setGlassInks({{.ink = white(kInkSecondary)}});
    setCardAction(i18n::tr("desktop-widgets.cards.system.open"), openSystem);
    for (MeterNodes& nodes : m_meters) {
      nodes = {addText(content), addText(content), addText(content), addBox(content), addBox(content)};
    }
    m_graphName = addText(content);
    m_graphOther = addText(content);
    m_down = addText(content);
    m_up = addText(content);
  }

  SystemInput SystemCard::facts() const {
    if (sampled()) {
      return sample::system();
    }
    const SystemStats stats = m_monitor.latest();
    SystemInput input{
        .cpuPercent = stats.cpuUsageAvailable ? std::optional(stats.cpuUsagePercent) : std::nullopt,
        .cores = static_cast<int>(std::thread::hardware_concurrency()),
        .memoryPercent = stats.ramUsagePercent,
        .memoryUsedMb = stats.ramUsedMb,
        .memoryTotalMb = stats.ramTotalMb,
        .downBytesPerSec = stats.netRxBytesPerSec,
        .upBytesPerSec = stats.netTxBytesPerSec,
    };
    if (const auto disk = m_monitor.diskStats(m_disk); disk && disk->totalBytes > 0) {
      input.diskPercent = disk->usagePercent;
      input.diskFreeBytes = disk->availableBytes;
    }
    if (size() == WidgetSize::Large) {
      for (const SystemStats& past : m_monitor.history()) {
        if (past.cpuUsageAvailable) {
          input.history.push_back({
              .cpu = static_cast<float>(past.cpuUsagePercent / 100.0),
              .memory = static_cast<float>(past.ramUsagePercent / 100.0),
          });
        }
      }
    }
    return input;
  }

  bool SystemCard::sync() {
    SystemCardData card = systemCard(facts(), size());
    if (m_synced && card == m_card) {
      return false;
    }
    m_synced = true;
    m_card = std::move(card);
    if (size() != WidgetSize::Small) {
      setGround([card = m_card, size = size()](float pixelsPerUnit) { return paintSystem(card, size, pixelsPerUnit); });
    }
    return true;
  }

  std::optional<std::chrono::milliseconds> SystemCard::nextChange() const {
    return SystemMonitorService::restingInterval(false);
  }

  void SystemCard::present(Renderer& renderer) {
    const bool small = size() == WidgetSize::Small;
    for (std::size_t i = 0; i < m_meters.size(); ++i) {
      const MeterNodes& nodes = m_meters[i];
      const SystemMeter meter = i < m_card.meters.size() ? m_card.meters[i] : SystemMeter{};
      const bool used = i < m_card.meters.size();
      nodes.track->setVisible(small && used);
      nodes.fill->setVisible(small && used && meter.level > 0.0F);
      if (small) {
        const float y = 20.0F + static_cast<float>(i) * 44.0F;
        textRight(*nodes.value, renderer, CardText::Footnote, meter.value, 144.0F, y, 48.0F, kInkSecondary);
        text(*nodes.name, renderer, CardText::Footnote, meter.name, 16.0F, y, 84.0F);
        nodes.detail->setVisible(false);
        nodes.track->setPosition(std::round(px(16.0F)), std::round(px(y + 22.0F)));
        nodes.track->setSize(px(kMeterLength), px(kMeterLine));
        nodes.track->setRadius(px(kMeterLine * 0.5F));
        nodes.track->setFill(white(kTrackInk));
        nodes.fill->setPosition(std::round(px(16.0F)), std::round(px(y + 22.0F)));
        nodes.fill->setSize(px(std::max(kMeterLine, kMeterLength * meter.level)), px(kMeterLine));
        nodes.fill->setRadius(px(kMeterLine * 0.5F));
        nodes.fill->setFill(meter.high ? kAmber : white(1.0F));
      } else {
        const float centre = systemDialX(i, m_card.meters.size());
        textCentred(*nodes.value, renderer, CardText::Track, meter.value, centre, kSystemDialY - 9.0F, 56.0F);
        textCentred(*nodes.name, renderer, CardText::Body, meter.name, centre, 104.0F, 96.0F);
        textCentred(
            *nodes.detail, renderer, CardText::Footnote, meter.detail, centre, 124.0F, 100.0F, kInkSecondary
        );
      }
      if (meter.high) {
        nodes.value->setColor(kAmber);
      }
    }
    if (size() != WidgetSize::Large) {
      return;
    }
    text(
        *m_graphName, renderer, CardText::Footnote, i18n::tr("desktop-widgets.cards.system.cpu"), 34.0F, 164.0F, 120.0F
    );
    text(
        *m_graphOther, renderer, CardText::Footnote, i18n::tr("desktop-widgets.cards.system.memory"),
        62.0F + m_graphName->width() / px(1.0F), 164.0F, 120.0F, kInkSecondary
    );
    text(
        *m_down, renderer, CardText::Footnote, i18n::tr("desktop-widgets.cards.system.down", "rate", m_card.down), 20.0F,
        300.0F, 146.0F, kInkSecondary
    );
    textRight(
        *m_up, renderer, CardText::Footnote, i18n::tr("desktop-widgets.cards.system.up", "rate", m_card.up), 316.0F,
        300.0F, 146.0F, kInkSecondary
    );
  }

} // namespace desktop_cards
