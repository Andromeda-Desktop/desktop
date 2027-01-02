#pragma once

#include "core/timer_manager.h"
#include "shell/list_reflow.h"
#include "shell/notification_center/notification_center_model.h"
#include "shell/panel/panel.h"
#include "system/icon_resolver.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

class Button;
class ClipboardService;
class CompositorPlatform;
class Flex;
class Glyph;
class HoverFade;
class Image;
class ProgressBar;
class Input;
class Label;
class NotificationManager;
class ScrollView;
struct NotificationImageData;

// Concept C notification center (proto overlays.js renderNC): a head capsule and app groups of cards, each its own
// glass piece, in a 360 column under the island.
class ConfigService;

class NotificationCenterPanel final : public Panel {
public:
  NotificationCenterPanel(
      NotificationManager* notifications, CompositorPlatform* platform, const ConfigService* config,
      ClipboardService* clipboard
  )
      : m_notifications(notifications), m_platform(platform), m_config(config), m_clipboard(clipboard) {}

  void create() override;
  void onOpen(std::string_view context) override;
  void onClose() override;

  [[nodiscard]] float preferredWidth() const override;
  // The manager clamps this to the room under the bar; the column itself stops center_reserve above the output bottom.
  [[nodiscard]] float preferredHeight() const override { return scaled(4096.0F); }
  [[nodiscard]] bool fitsContentHeight() const noexcept override { return true; }
  [[nodiscard]] bool padsContent() const noexcept override { return true; }
  [[nodiscard]] float measureContentHeight(Renderer& renderer, float contentWidth) override;
  [[nodiscard]] PanelPlacement panelPlacement() const noexcept override { return PanelPlacement::Floating; }
  // auto: it hangs under the bell like the tray drawer (user, 2026-11-19); a call without a click anchors top centre.
  [[nodiscard]] std::string panelScreenPosition() const override { return "auto"; }

  // Up and Down go through the cards, Enter opens one, Delete clears it, Right and Left open and close it or its
  // stack, Ctrl+Z takes the last clear back.
  [[nodiscard]] bool handleGlobalKey(std::uint32_t sym, std::uint32_t modifiers, bool pressed, bool preedit) override;

protected:
  void doLayout(Renderer& renderer, float width, float height) override;
  void doUpdate(Renderer& renderer) override;

private:
  // What a card shows under the pointer. Shared by its hover fade and the layout that finds out whether its text was cut.
  struct CardMarks {
    Button* clear = nullptr;
    Button* expand = nullptr; // the chevron mark beside the clear mark: shows the whole title and body, or two lines again
    Button* quiet = nullptr;  // the bell mark beside them: the menu that quiets this app
    Label* age = nullptr;     // the clear mark takes its place
    bool expandable = false;
    float shown = 0.0F;
    void apply() const;
  };
  struct Card {
    std::uint32_t id = 0;
    std::string group;
    bool stacked = false; // one of a group with a footer
    Flex* node = nullptr;
    Label* title = nullptr;
    Label* body = nullptr;
    std::string chat;     // a message's whole text: a folded card shows its newest lines
    bool older = false;   // lines were left out
    bool expanded = false;
    std::shared_ptr<CardMarks> marks;
    HoverFade* hover = nullptr;
  };
  // What the keys act on, from the top of the list down.
  struct Stop {
    enum class Kind : std::uint8_t { None, Card, QuietRow };
    Kind kind = Kind::None;
    std::uint32_t id = 0; // the card's
    bool operator==(const Stop&) const = default;
  };
  struct StopNode {
    Stop stop;
    Flex* node = nullptr;
  };
  // A back card of a collapsed stack: `node` clips `card` to the strip it shows under the card in front.
  struct Peek {
    Flex* node = nullptr;
    Flex* card = nullptr;
    const Flex* front = nullptr;
    int depth = 1;
  };
  struct IconSlot {
    Image* image = nullptr;
    Glyph* fallback = nullptr;
    std::string icon;
    std::string desktopEntry;
    std::shared_ptr<const NotificationImageData> raw;
    bool done = false;
  };
  // A picture under the text; it takes the card's text width and its own height at layout.
  struct Picture {
    Image* image = nullptr;
    std::shared_ptr<const NotificationImageData> raw;
    bool done = false;
  };
  struct Progress {
    std::uint32_t id = 0;
    ProgressBar* bar = nullptr;
    Label* value = nullptr;
  };

  [[nodiscard]] std::string contentKey() const;
  void rebuild();
  void toggleExpanded(std::uint32_t id);
  void requestRebuild();
  void addGroup(Flex& list, const notification_center::Group& group);
  void addHeading(Flex& list, std::string text);
  // The row that folds and unfolds the quiet section: its apps and how many notifications it holds.
  void addQuietRow(Flex& list, std::span<const notification_center::Group> groups, bool open);
  // What the running Focus kept from showing, with the way to end it; nothing while it held none.
  void addFocusCard(Flex& list);
  // Takes notifications off the list at once; they are removed for good after a time, on the next clear or on close.
  void clearItems(std::vector<std::uint32_t> ids);
  void commitClear();
  void undoClear();
  void select(Stop stop);
  void setQuietOpen(bool open);
  bool handleCardKey(std::uint32_t sym, std::uint32_t id);
  bool handleQuietRowKey(std::uint32_t sym);
  void styleSelected();
  [[nodiscard]] std::unique_ptr<Flex> makeCard(const Notification& n);
  void activate(std::uint32_t id, const std::string& action);
  // The click on a card: the app's own "default" action, else the app itself, else the whole text.
  void openCard(std::uint32_t id);
  // The Reply pill opens the card's reply field (rulebook §9.2 banner reply); Esc or a sent reply closes it.
  void openReply(std::uint32_t id);
  void closeReply();
  // `part`: the reply field or the action pills of the card; fades in when it took the other's place.
  void fadeInSwapped(std::uint32_t id, Node& part);
  void sendReply(std::uint32_t id, const std::string& text);
  // The card's Copy action: its one-time code to the clipboard, kept out of clipboard history.
  void copyCode(std::uint32_t id);
  void openLink(std::uint32_t id);
  void openQuietMenu(std::uint32_t id, const Node& anchor);
  void loadIcons(Renderer& renderer);
  // Moves the bars of running tasks in place: a rebuild for each step would drop the hover and the reply field.
  void syncProgress();

  NotificationManager* m_notifications = nullptr;
  CompositorPlatform* m_platform = nullptr;
  const ConfigService* m_config = nullptr;
  ClipboardService* m_clipboard = nullptr;
  IconResolver m_iconResolver{true};
  std::optional<int> m_eventToken;

  Button* m_clearAll = nullptr;
  Button* m_undo = nullptr;
  Flex* m_column = nullptr;
  ScrollView* m_scroll = nullptr;
  Flex* m_list = nullptr;
  std::vector<Card> m_cards;
  std::vector<Peek> m_peeks;
  // Every card, peek and footer; an expanded stack slides out from under its group's front card and folds back under it.
  ListReflow m_reflow;
  std::vector<IconSlot> m_icons;
  std::vector<Picture> m_pictures;
  std::vector<Progress> m_progress;
  std::set<std::string> m_openGroups;
  bool m_quietOpen = false;
  // Cards showing their whole title and body; the rest keep one title line and two body lines.
  std::set<std::uint32_t> m_expanded;
  // Cleared, but still there to take back.
  std::set<std::uint32_t> m_hidden;
  Timer m_undoTimer;
  std::vector<StopNode> m_stops;
  Stop m_selected;
  bool m_revealSelected = false;
  std::string m_key;
  std::uint32_t m_replyId = 0;
  std::uint32_t m_swappedId = 0; // its buttons and reply field just took each other's place
  std::uint32_t m_copiedId = 0; // its Copy pill reads "Copied" until the center closes
  Input* m_reply = nullptr;
  std::string m_replyDraft;
  bool m_focusReply = false;
  bool m_dirty = false;
  float m_slotHeight = 0.0F;
  float m_maxHeight = 0.0F;
};
