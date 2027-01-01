#pragma once

#include "core/signal.h"
#include "shell/desktop/cards/widget_card.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class Box;
class Glyph;
class LinkPhoneState;
class LinkService;
class NotificationManager;

namespace desktop_cards {

  struct PhoneAlert {
    std::uint32_t id = 0;
    std::string app;
    std::string title;

    bool operator==(const PhoneAlert&) const = default;
  };

  // What Link knows of the phone the shell shows; empty names no phone.
  struct PhoneInput {
    std::string name;
    std::string symbol;
    // Wi-Fi or Bluetooth, or when it was last seen.
    std::string connection;
    bool connected = false;
    std::optional<int> battery;
    bool charging = false;
    int notifications = 0;
    // The latest first. None while the screen is shared.
    std::vector<PhoneAlert> alerts;
    bool shared = false;
  };

  struct PhoneCardData {
    CardNotice notice;
    std::string name;
    std::string symbol;
    // Its battery, or that it is away.
    std::string state;
    bool away = false;
    std::string line;
    float level = 0.0F;
    bool low = false;
    bool charging = false;
    std::vector<PhoneAlert> alerts;
    // In place of the alerts.
    std::string quiet;

    bool operator==(const PhoneCardData&) const = default;
  };

  [[nodiscard]] PhoneCardData phoneCard(const PhoneInput& input, desktop_widgets::WidgetSize size);

  // The phone's battery and how it is connected, and on the medium card its latest notifications. A press opens the
  // phone's panel, one on a notification opens that. Without `app` and `notifications`, as in the lock process, it says
  // how many notifications there are and nothing of them.
  class PhoneCard final : public WidgetCard {
  public:
    PhoneCard(
        desktop_widgets::WidgetSize size, const LinkPhoneState& link, LinkService* app, NotificationManager* notifications
    );
    ~PhoneCard() override;

  protected:
    void build(Node& content) override;
    bool sync() override;
    void present(Renderer& renderer) override;
    [[nodiscard]] std::optional<std::chrono::milliseconds> nextChange() const override;

  private:
    struct AlertNodes {
      std::unique_ptr<Button> button;
      Label* app = nullptr;
      Label* title = nullptr;
    };

    [[nodiscard]] PhoneInput input() const;
    void openAlert(std::size_t index);

    const LinkPhoneState& m_link;
    LinkService* m_app;
    NotificationManager* m_notifications;
    PhoneCardData m_card;
    bool m_synced = false;
    std::optional<int> m_events;
    std::optional<int> m_unread;
    // The titles go as soon as the screen is shared.
    Signal<>::ScopedConnection m_sharing;

    Glyph* m_symbol = nullptr;
    Label* m_name = nullptr;
    Label* m_state = nullptr;
    Label* m_line = nullptr;
    Label* m_quiet = nullptr;
    Box* m_track = nullptr;
    Box* m_fill = nullptr;
    std::array<AlertNodes, 3> m_alerts;
  };

} // namespace desktop_cards
