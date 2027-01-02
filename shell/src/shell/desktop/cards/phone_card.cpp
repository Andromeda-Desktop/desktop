#include "shell/desktop/cards/phone_card.h"

#include "dbus/link/link_service.h"
#include "i18n/i18n.h"
#include "notification/notification_display_name.h"
#include "notification/notification_manager.h"
#include "phone/phone_state.h"
#include "shell/desktop/cards/card_color.h"
#include "shell/desktop/cards/card_samples.h"
#include "shell/panel/panel_manager.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/glyph.h"
#include "ui/controls/label.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <ranges>
#include <utility>

namespace desktop_cards {

  namespace {

    using desktop_widgets::WidgetSize;

    constexpr float kTrackInk = 0.22F;
    // As the battery card and the bar warn.
    constexpr int kLow = 20;
    constexpr float kMediumTrack = 108.0F;
    // Where the notifications of the medium card start.
    constexpr float kAlertsLeft = 158.0F;

    void openPanel(const char* panel) {
      if (PanelManager* panels = PanelManager::current(); panels != nullptr) {
        panels->openPanel(panel, PanelOpenRequest{});
      }
    }

  } // namespace

  PhoneCardData phoneCard(const PhoneInput& input, WidgetSize size) {
    if (input.name.empty()) {
      return {
          .notice = {
              .symbol = "device-mobile",
              .title = i18n::tr("desktop-widgets.cards.phone.none-title"),
              .line = i18n::tr("desktop-widgets.cards.phone.none-line"),
              .button = i18n::tr("desktop-widgets.cards.phone.pair"),
          },
      };
    }
    PhoneCardData card{.name = input.name, .symbol = input.symbol, .away = !input.connected, .line = input.connection};
    if (card.away) {
      card.state = i18n::tr("desktop-widgets.cards.phone.away");
    } else if (input.battery.has_value()) {
      const int percent = std::clamp(*input.battery, 0, 100);
      card.state = std::format("{}%", percent);
      card.level = static_cast<float>(percent) / 100.0F;
      card.charging = input.charging;
      card.low = percent <= kLow && !input.charging;
    } else {
      card.state = "–";
    }
    if (size == WidgetSize::Small) {
      if (!card.away && input.notifications > 0) {
        card.line = i18n::trp("desktop-widgets.cards.phone.notifications", input.notifications);
      }
      return card;
    }
    card.alerts = input.alerts;
    if (card.alerts.empty()) {
      card.quiet = input.notifications > 0 && !card.away
          ? i18n::trp("desktop-widgets.cards.phone.notifications", input.notifications)
          : i18n::tr(card.away ? "desktop-widgets.cards.phone.away-line" : "desktop-widgets.cards.phone.quiet");
    }
    return card;
  }

  PhoneCard::PhoneCard(
      WidgetSize size, const LinkPhoneState& link, LinkService* app, NotificationManager* notifications
  )
      : WidgetCard(size), m_link(link), m_app(app), m_notifications(notifications) {}

  PhoneCard::~PhoneCard() {
    if (m_events.has_value()) {
      m_notifications->removeEventCallback(*m_events);
      m_notifications->removeUnreadCountCallback(*m_unread);
    }
  }

  void PhoneCard::build(Node& content) {
    if (!sampled() && m_notifications != nullptr) {
      m_events = m_notifications->addEventCallback([this](const Notification&, NotificationEvent) { requestUpdate(); });
      m_unread = m_notifications->addUnreadCountCallback([this] { requestUpdate(); });
      m_sharing = m_notifications->screenSharedChanged().connect([this] { requestUpdate(); });
    }
    setGlassInks({{.ink = white(kInkDimmed)}, {.ink = kAmber}});
    m_symbol = static_cast<Glyph*>(content.addChild(std::make_unique<Glyph>()));
    m_symbol->setHitTestVisible(false);
    m_name = addText(content);
    m_state = addText(content);
    m_line = addText(content);
    m_track = static_cast<Box*>(content.addChild(ui::box({})));
    m_fill = static_cast<Box*>(content.addChild(ui::box({})));
    m_track->setHitTestVisible(false);
    m_fill->setHitTestVisible(false);
    if (size() == WidgetSize::Small) {
      return;
    }
    m_quiet = addText(content);
    for (std::size_t i = 0; i < m_alerts.size(); ++i) {
      m_alerts[i].button = makeButton(content, [this, i] { openAlert(i); });
      m_alerts[i].app = addText(content);
      m_alerts[i].title = addText(content);
    }
  }

  PhoneInput PhoneCard::input() const {
    if (sampled()) {
      PhoneInput made = sample::phone();
      if (onLock()) {
        made.alerts.clear();
      }
      return made;
    }
    const LinkDevice* device = phone::primary(m_link);
    if (device == nullptr) {
      return {};
    }
    const LinkStatus* status = m_link.status(device->id);
    PhoneInput out{
        .name = device->name,
        .symbol = device->connected ? "device-mobile" : "device-mobile-off",
        .connection = m_app != nullptr ? phone::connectionText(*m_app, *device)
            : device->connected        ? i18n::tr("bar.widgets.phone.connected")
                                       : i18n::tr("bar.widgets.phone.not-connected"),
        .connected = device->connected,
        .battery = status != nullptr ? std::optional{static_cast<int>(status->battery)} : std::nullopt,
        .charging = status != nullptr && status->charging,
        .notifications = static_cast<int>(m_link.notificationCount(device->id)),
        .shared = m_notifications != nullptr && m_notifications->screenShared(),
    };
    if (m_notifications == nullptr || out.shared) {
      return out;
    }
    for (const NotificationHistoryEntry& entry : std::views::reverse(m_notifications->history())) {
      const Notification& each = entry.notification;
      if (OneAlert::side(each.desktopEntry.value_or(std::string())) != OneAlert::Side::Phone || each.hideContent) {
        continue;
      }
      out.alerts.push_back(
          {.id = each.id, .app = notificationDisplayAppName(each), .title = each.summary.empty() ? each.body : each.summary}
      );
      if (out.alerts.size() == m_alerts.size()) {
        break;
      }
    }
    return out;
  }

  bool PhoneCard::sync() {
    PhoneCardData card = phoneCard(input(), size());
    if (m_synced && card == m_card) {
      return false;
    }
    m_synced = true;
    m_card = std::move(card);
    return true;
  }

  std::optional<std::chrono::milliseconds> PhoneCard::nextChange() const {
    // "Last seen 5 min ago" ages.
    return m_card.away && !sampled() ? std::optional<std::chrono::milliseconds>{std::chrono::minutes{1}} : std::nullopt;
  }

  void PhoneCard::openAlert(std::size_t index) {
    if (sampled() || m_notifications == nullptr || index >= m_card.alerts.size()) {
      return;
    }
    const std::uint32_t id = m_card.alerts[index].id;
    if (!m_notifications->canInvoke(id, "default") || !m_notifications->invokeAction(id, "default")) {
      openPanel("notification-center");
    }
  }

  void PhoneCard::present(Renderer& renderer) {
    showNotice(renderer, m_card.notice, [this] {
      if (m_app != nullptr) {
        m_app->openApp();
      }
    });
    const bool here = m_card.notice.title.empty();
    setCardAction(
        here ? m_card.name + ", " + m_card.state + ", " + m_card.line : m_card.notice.title,
        here ? std::function<void()>([] { openPanel("phone"); }) : std::function<void()>()
    );
    const bool small = size() == WidgetSize::Small;
    const float left = small ? 16.0F : 20.0F;
    const float width = 128.0F;
    const auto shown = [here](std::string_view value) { return here ? value : std::string_view{}; };

    m_symbol->setVisible(here);
    m_symbol->setGlyph(m_card.symbol);
    m_symbol->setGlyphSize(px(16.0F));
    m_symbol->setColor(white(kInk));
    m_symbol->measure(renderer);
    m_symbol->setPosition(std::round(px(left)), std::round(px(16.0F)));
    text(
        *m_name, renderer, CardText::Footnote, shown(m_card.name), left + 24.0F, 16.0F, width - 24.0F, kInkSecondary
    );
    if (m_card.away) {
      text(*m_state, renderer, CardText::Lead, shown(m_card.state), left, 60.0F, width);
    } else {
      text(*m_state, renderer, CardText::Hero, shown(m_card.state), left - 2.0F, 40.0F, width + 6.0F);
    }
    text(*m_line, renderer, CardText::Footnote, shown(m_card.line), left, 96.0F, width, kInkSecondary);

    const float height = 6.0F;
    const float top = 126.0F;
    // On the medium card it ends short of the notifications.
    const float track = small ? width : kMediumTrack;
    m_track->setVisible(here && !m_card.away);
    m_track->setPosition(std::round(px(left)), std::round(px(top)));
    m_track->setSize(px(track), px(height));
    m_track->setRadius(px(height * 0.5F));
    m_track->setFill(white(kTrackInk));
    m_fill->setVisible(here && !m_card.away && m_card.level > 0.0F);
    m_fill->setPosition(std::round(px(left)), std::round(px(top)));
    m_fill->setSize(px(std::max(height, track * m_card.level)), px(height));
    m_fill->setRadius(px(height * 0.5F));
    m_fill->setFill(m_card.low ? kAmber : white(kInk));
    if (small) {
      return;
    }

    const float right = cardUnits(size()).width - 20.0F;
    text(
        *m_quiet, renderer, CardText::Body, shown(m_card.quiet), kAlertsLeft, 70.0F, right - kAlertsLeft, kInkSecondary
    );
    for (std::size_t i = 0; i < m_alerts.size(); ++i) {
      const bool filled = here && i < m_card.alerts.size();
      const PhoneAlert alert = filled ? m_card.alerts[i] : PhoneAlert{};
      const float y = 14.0F + static_cast<float>(i) * 45.0F;
      AlertNodes& row = m_alerts[i];
      row.button->setVisible(filled);
      row.button->place(px(1.0F), kAlertsLeft - 8.0F, y - 3.0F, right - kAlertsLeft + 16.0F, 42.0F, 10.0F);
      row.button->setName(alert.app + ", " + alert.title);
      text(*row.app, renderer, CardText::Caption, alert.app, kAlertsLeft, y, right - kAlertsLeft, kInkDimmed);
      text(*row.title, renderer, CardText::Body, alert.title, kAlertsLeft, y + 16.0F, right - kAlertsLeft);
    }
  }

} // namespace desktop_cards
