#pragma once

#include "shell/lockscreen/lock_notice_groups.h"
#include "shell/auth/auth_layout.h"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class Glyph;
class Image;
class Label;
class LinkPhoneState;
class MprisService;
class Node;
class RectNode;
class Renderer;

// Brings the media card's player to the front (busName, desktopEntry); the compositor holds it until unlock.
using LockOpenPlayer = std::function<void(const std::string& busName, const std::string& desktopEntry)>;

// Rulebook 9.15 cards and widgets on the lock screen: the media card, the chips row (Centered), the card column
// (Glance) and the small-widget row (Split), in the slots that placeAuth() returns. Draws and hit-tests only.
class LockCards {
public:
  struct Media {
    std::string busName;
    std::string desktopEntry;
    std::string title;
    // "artist · app"
    std::string subtitle;
    std::string artUrl;
    // artUrl resolved to a local file by the host; empty = music symbol.
    std::string artPath;
    bool playing = false;
    bool operator==(const Media&) const = default;
  };

  struct Phone {
    std::string name;
    std::string glyph;
    std::uint32_t battery = 0;
    // Notifications waiting on the phone (count only).
    std::uint32_t notices = 0;
    bool operator==(const Phone&) const = default;
  };

  // lockscreen.widgets kinds, in gallery order.
  static constexpr std::array<std::string_view, 4> kWidgetKinds{"weather", "battery", "phone", "notifications"};
  static constexpr std::size_t kMaxWidgets = 4;

  struct Data {
    std::optional<Media> media;
    std::vector<LockNoticeGroup> groups;
    std::optional<Phone> phone;
    // Charging chip text; empty while not charging.
    std::string charging;
    // Low-battery chip text; empty unless the battery is low.
    std::string lowBattery;
    // Battery percent ("82%"); empty without a battery.
    std::string battery;
    // Weather widget: temperature ("18°") and short description; empty without weather data.
    std::string weather;
    std::string weatherLabel;
    // lockscreen.widgets after widgetList(); empty = the layout's own row (Split: phone + notifications).
    std::vector<std::string> widgetIds;
    // lockscreen.bottom_slot: media | phone | notifications | none.
    std::string bottomSlot = "media";
    // Editor preview: a placed widget or bottom slot without data shows its name and a dash; the row takes at least
    // rowSlots places (the editor draws "+" in the free ones).
    bool preview = false;
    int rowSlots = 0;
    bool operator==(const Data&) const = default;
  };

  // Known kinds only, no duplicates, at most kMaxWidgets.
  [[nodiscard]] static std::vector<std::string> widgetList(const std::vector<std::string>& ids);
  // The widget row slot of `place` (Centered: widgets, Split: cards) and the rect of its widget i.
  [[nodiscard]] static AuthRect rowRect(const AuthPlacement& place);
  [[nodiscard]] static AuthRect widgetRect(const AuthPlacement& place, std::size_t i, float scale);

  enum class Control { None, Previous, PlayPause, Next, OpenPlayer };

  // `parent` = the layer that recedes with the Glance sheet (AuthColumn::glanceLayer()).
  void build(Node& parent);
  void setData(Data data);
  [[nodiscard]] const Data& data() const noexcept { return m_data; }
  // Placement input for this data in `layout`.
  void fillPlacementInput(AuthPlacementInput& in) const;
  void layout(Renderer& renderer, const AuthPlacement& place, float scale);
  [[nodiscard]] Control hitTest(float x, float y) const;
  // The widget row: value and label per widget (the editor's gallery shows one per kind as samples).
  [[nodiscard]] std::vector<std::pair<std::string, std::string>> widgets() const;

private:
  struct Card {
    RectNode* bg = nullptr;
    Image* image = nullptr;
    RectNode* tile = nullptr;
    Glyph* glyph = nullptr;
    Label* title = nullptr;
    Label* titleRest = nullptr;
    Label* body = nullptr;
    Label* trailing = nullptr;
    std::string imagePath;
  };

  struct Chip {
    RectNode* bg = nullptr;
    Glyph* glyph = nullptr;
    Label* label = nullptr;
  };
  struct ChipText {
    const char* glyph;
    std::string text;
    bool warning = false;
  };

  struct Widget {
    RectNode* bg = nullptr;
    Label* value = nullptr;
    Label* label = nullptr;
  };

  struct Button {
    RectNode* bg = nullptr;
    Glyph* glyph = nullptr;
    AuthRect rect;
  };

  [[nodiscard]] std::vector<ChipText> chipTexts() const;
  [[nodiscard]] int glanceCardCount() const;
  [[nodiscard]] bool bottomCard() const;
  void layoutMediaCard(Renderer& renderer, Card& card, const AuthRect& rect, float s);
  void layoutNoticeCard(Renderer& renderer, Card& card, const LockNoticeGroup& group, const AuthRect& rect, float s);
  void layoutPhoneCard(Renderer& renderer, Card& card, const AuthRect& rect, float s);
  void hideAll();

  Data m_data;
  Node* m_group = nullptr;
  std::vector<Card> m_cards;
  std::vector<Chip> m_chips;
  std::string m_loggedChips;
  std::vector<Widget> m_widgets;
  std::array<Button, 3> m_buttons{};
  bool m_buttonsShown = false;
  AuthRect m_mediaRect; // the media card laid out this frame, while m_buttonsShown
};

// Lock card data from the shell services; any service or the provider may be null. Notification content never enters it.
[[nodiscard]] LockCards::Data collectLockCards(
    const MprisService* mpris, const LinkPhoneState* link, const LockNoticeProvider& notices
);
