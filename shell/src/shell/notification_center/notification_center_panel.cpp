#include "shell/notification_center/notification_center_panel.h"

#include "shell/notifications/quiet_menu.h"

#include "clipboard/clipboard_service.h"
#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "core/input/cursor_shape.h"
#include "i18n/i18n.h"
#include "notification/notification_display_name.h"
#include "notification/notification_image.h"
#include "notification/notification_manager.h"
#include "notification/notification_settings.h"
#include "net/url_open.h"
#include "notification/notification_link.h"
#include "notification/verification_code.h"
#include "render/scene/hover_tracker.h"
#include "render/scene/input_area.h"
#include "shell/notifications/newest_lines.h"
#include "shell/notifications/notification_icon.h"
#include "shell/notifications/notification_reply_field.h"
#include "shell/notifications/open_sender.h"
#include "ui/controls/input.h"
#include "shell/panel/panel_manager.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/controls/progress_bar.h"
#include "ui/controls/scroll_view.h"
#include "ui/hover_fade.h"
#include "ui/style.h"
#include "tokens/menu.h"
#include "tokens/notification.h"

#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <algorithm>
#include <cmath>
#include <format>
#include <map>

namespace nc = notification_center;

namespace {

  std::unique_ptr<Button> pill(std::string text, float scale, std::function<void()> onClick) {
    return ui::button({
        .text = std::move(text),
        .fontSize = Tokens::typeBody.size * scale,
        .controlHeight = Tokens::sizeControlM * scale,
        .variant = ButtonVariant::Default,
        .radius = Tokens::sizeControlM * 0.5F * scale,
        .onClick = std::move(onClick),
        .configure = [](Button& b) { b.label()->setFontWeight(static_cast<FontWeight>(Tokens::typeHeadline.weight)); },
    });
  }

  // Cards and the back cards of a stack: glass_card with its hairline, so stacked cards read as separate cards on glass.
  void styleCard(Flex& card, float scale) {
    card.setFill(colorSpecFromRole(ColorRole::GlassCard));
    card.setRadius(Style::scaledRadius(Tokens::radiusR16, scale));
    card.setBorder(colorSpecFromRole(ColorRole::GlassCardEdge), 0.5F * scale);
  }

  std::unique_ptr<Button> plainPill(std::string text, float scale, std::function<void()> onClick,
                                    std::optional<std::string> glyph = std::nullopt) {
    return ui::button({
        .text = std::move(text),
        .glyph = std::move(glyph),
        .fontSize = Tokens::typeFootnote.size * scale,
        .glyphSize = Tokens::sizeSymbolInline * scale,
        .controlHeight = Tokens::sizeControlS * scale,
        .variant = ButtonVariant::Ghost,
        .radius = Tokens::sizeControlS * 0.5F * scale,
        .onClick = std::move(onClick),
    });
  }

  // How long a clear can be taken back.
  constexpr std::chrono::seconds kUndoTime{8};

  // What a mute of this notification's app would hold.
  AppMute muteOf(const Notification& n) {
    return {.app = AppMutes::identity(n.desktopEntry.value_or(""), n.appName), .name = notificationDisplayAppName(n), .untilEpochSec = {}};
  }

  // A round mark over a card's corner; the card places it and shows it while the pointer is on the card.
  std::unique_ptr<Button> markButton(std::string_view glyph, std::string name, float scale, std::function<void()> onClick) {
    const auto state = [](ColorRole fill) {
      return Button::ButtonStateColors{colorSpecFromRole(fill), clearColorSpec(), colorSpecFromRole(ColorRole::Label1)};
    };
    return ui::button({
        .glyph = std::string(glyph),
        .name = std::move(name),
        .glyphSize = Tokens::sizeSymbol * scale,
        .controlHeight = Tokens::sizeControlS * scale,
        .customPalette = Button::ButtonPalette{.normal = state(ColorRole::Fill1), .hover = state(ColorRole::Fill2), .pressed = state(ColorRole::Fill3), .disabled = state(ColorRole::Fill1)},
        .minWidth = Tokens::sizeControlS * scale,
        .padding = 0.0F,
        .radius = Tokens::sizeControlS * 0.5F * scale,
        .visible = false,
        .participatesInLayout = false,
        .onClick = std::move(onClick),
    });
  }

  // The click target under everything on a card: a button on it, being nearer the pointer, takes its own clicks.
  class CardArea final : public InputArea {
  protected:
    LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override {
      return children().front()->measure(renderer, constraints);
    }

    void doArrange(Renderer& renderer, const LayoutRect& rect) override {
      setPosition(rect.x, rect.y);
      setSize(rect.width, rect.height);
      children().front()->arrange(renderer, {.x = 0.0F, .y = 0.0F, .width = rect.width, .height = rect.height});
    }
  };

  // Hovered while the pointer is on the card or on any of its buttons.
  class HoverCard final : public Flex, public HoverTracker {
  public:
    HoverFade* setOnHoverFade(std::function<void(float)> onFade) {
      m_fade = std::make_unique<HoverFade>(*this, std::move(onFade));
      return m_fade.get();
    }
    void hoverMoved(InputArea* area) override { m_fade->set(area != nullptr); }

  private:
    std::unique_ptr<HoverFade> m_fade;
  };

} // namespace

void NotificationCenterPanel::CardMarks::apply() const {
  clear->setVisible(shown > 0.0F);
  clear->setOpacity(shown);
  expand->setVisible(shown > 0.0F && expandable);
  expand->setOpacity(shown);
  quiet->setVisible(shown > 0.0F);
  quiet->setOpacity(shown);
  age->setOpacity(1.0F - shown);
}

float NotificationCenterPanel::preferredWidth() const { return scaled(Tokens::componentNotificationCenterWidth); }

void NotificationCenterPanel::onOpen(std::string_view /*context*/) {
  if (m_notifications == nullptr) {
    return;
  }
  m_notifications->markNotificationHistorySeen();
  // PanelManager calls onOpen again on the open panel for a new context: subscribe once per open.
  if (m_eventToken.has_value()) {
    return;
  }
  m_eventToken = m_notifications->addEventCallback([this](const Notification& n, NotificationEvent event) {
    if (event != NotificationEvent::Closed && !n.progress.has_value()) {
      m_hidden.erase(n.id); // new words under a cleared id are a new notification; the next step of a task is not
    }
    if (event == NotificationEvent::Added || event == NotificationEvent::Listed) {
      m_notifications->markNotificationHistorySeen();
    }
    PanelManager::instance().refresh();
  });
}

void NotificationCenterPanel::onClose() {
  if (m_notifications != nullptr && m_eventToken.has_value()) {
    m_notifications->removeEventCallback(*m_eventToken);
  }
  m_eventToken.reset();
  commitClear();
  m_selected = {};
  m_revealSelected = false;
  m_undo = nullptr;
  m_openGroups.clear();
  m_quietOpen = false;
  m_expanded.clear();
  m_clearAll = nullptr;
  m_column = nullptr;
  m_scroll = nullptr;
  m_list = nullptr;
  m_reply = nullptr;
  m_replyId = 0;
  m_replyDraft.clear();
  m_focusReply = false;
  m_copiedId = 0;
  m_cards.clear();
  m_stops.clear();
  m_peeks.clear();
  m_reflow.clear();
  m_icons.clear();
  m_pictures.clear();
  m_progress.clear();
  m_key.clear();
  m_slotHeight = 0.0F;
}

void NotificationCenterPanel::create() {
  const float scale = contentScale();
  auto column = ui::column({.out = &m_column, .align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * scale});

  auto head = ui::row(
      {.align = FlexAlign::Center,
       .justify = FlexJustify::SpaceBetween,
       .minHeight = Tokens::sizeControlXl * scale,
       .fillWidth = true},
      ui::label({
          .text = i18n::tr("control-center.detail.notifications.title"),
          .fontSize = Tokens::typeHeadline.size * scale,
          .fontWeight = static_cast<FontWeight>(Tokens::typeHeadline.weight),
          .color = colorSpecFromRole(ColorRole::Label1),
      })
  );
  auto undo = pill(i18n::tr("control-center.detail.notifications.undo"), scale, [this] { undoClear(); });
  m_undo = undo.get();
  auto clearAll = pill(i18n::tr("control-center.detail.notifications.clear-all"), scale, [this] {
    std::vector<std::uint32_t> ids;
    for (const NotificationHistoryEntry& entry : m_notifications->history()) {
      ids.push_back(entry.notification.id);
    }
    clearItems(std::move(ids));
  });
  m_clearAll = clearAll.get();
  head->addChild(ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale}, std::move(undo), std::move(clearAll)));
  head->setPadding(0.0F, 0.0F, 0.0F, Tokens::spaceP4 * scale);
  column->addChild(std::move(head));

  auto scroll = std::make_unique<ScrollView>();
  scroll->setOrientation(ScrollOrientation::Vertical);
  scroll->setContentScale(scale);
  scroll->setViewportPaddingH(0.0F);
  scroll->setViewportPaddingV(0.0F);
  scroll->setScrollbarVisible(false);
  scroll->clearFill();
  scroll->clearBorder();
  scroll->setFlexGrow(1.0F);
  m_scroll = scroll.get();
  m_list = scroll->content();
  m_list->setDirection(FlexDirection::Vertical);
  m_list->setAlign(FlexAlign::Stretch);
  m_list->setGap(Tokens::spaceP8 * scale);
  column->addChild(std::move(scroll));

  setRoot(std::move(column));
  if (m_animations != nullptr) {
    root()->setAnimationManager(m_animations);
  }
  rebuild();
}

std::string NotificationCenterPanel::contentKey() const {
  if (m_notifications == nullptr) {
    return {};
  }
  std::string key;
  for (const NotificationHistoryEntry& entry : m_notifications->history()) {
    key += std::format(
        "{}:{}:{}:{}:{:x};", entry.notification.id, nc::ageText(entry.notification), entry.notification.imageData.hash(),
        entry.notification.progress.has_value(), std::hash<std::string>{}(entry.notification.summary + "\n" + entry.notification.body)
    );
  }
  for (const std::string& group : m_openGroups) {
    key += "+" + group;
  }
  for (const AppMute& mute : m_notifications->mutedApps()) {
    key += std::format("!{}{}", mute.app, mute.untilEpochSec.value_or(0));
  }
  key += m_quietOpen ? "q" : "";
  for (const std::uint32_t id : m_expanded) {
    key += std::format("~{}", id);
  }
  for (const std::uint32_t id : m_hidden) {
    key += std::format("-{}", id);
  }
  if (const auto& active = m_notifications->focus().active(); active.has_value()) {
    key += "f" + active->focusId;
    for (const auto& [app, count] : m_notifications->heldByApp()) {
      key += std::format("{}{}", app, count);
    }
  }
  return key;
}

void NotificationCenterPanel::requestRebuild() {
  m_dirty = true;
  PanelManager::instance().refresh();
}

void NotificationCenterPanel::toggleExpanded(std::uint32_t id) {
  if (!m_expanded.erase(id)) {
    m_expanded.insert(id);
  }
  requestRebuild();
}

void NotificationCenterPanel::rebuild() {
  if (m_list == nullptr) {
    return;
  }
  m_dirty = false;
  if (m_notifications != nullptr) {
    std::erase_if(m_expanded, [this](std::uint32_t id) {
      return std::ranges::none_of(m_notifications->history(), [id](const NotificationHistoryEntry& e) { return e.notification.id == id; });
    });
  }
  // The reply field comes back with its draft and focus; it closes when its notification left the list.
  auto& input = PanelManager::instance().inputDispatcher();
  const bool replyFocused = m_reply != nullptr && input.focusedArea() == m_reply->inputArea();
  m_focusReply = m_focusReply || replyFocused;
  m_reply = nullptr;
  std::map<std::uint32_t, float> marksShown;
  for (const Card& card : m_cards) {
    marksShown[card.id] = card.marks->shown;
  }
  m_cards.clear();
  m_stops.clear();
  m_peeks.clear();
  m_icons.clear();
  m_pictures.clear();
  m_progress.clear();
  m_reflow.take(*m_scroll, *m_list);
  const float scale = contentScale();
  std::vector<nc::Group> groups =
      m_notifications != nullptr ? nc::buildGroups(m_notifications->history(), m_openGroups, m_replyId, m_hidden) : std::vector<nc::Group>{};
  m_key = contentKey();
  m_clearAll->setVisible(!groups.empty());
  m_clearAll->setParticipatesInLayout(!groups.empty());
  m_undo->setVisible(!m_hidden.empty());
  m_undo->setParticipatesInLayout(!m_hidden.empty());
  addFocusCard(*m_list);
  if (groups.empty()) {
    auto empty = ui::row(
        {.align = FlexAlign::Center,
         .justify = FlexJustify::Center,
         .padding = Tokens::spaceP12 * scale,
         .minHeight = Tokens::sizeControlXl * scale,
         .fillWidth = true},
        ui::label({
            .text = i18n::tr("control-center.detail.notifications.empty"),
            .fontSize = Tokens::typeBody.size * scale,
            .color = colorSpecFromRole(ColorRole::Label2),
        })
    );
    m_reflow.add("empty", empty.get());
    m_list->addChild(std::move(empty));
  } else {
    for (auto from = groups.begin(); from != groups.end();) {
      const NotificationKind kind = from->kind;
      const auto end = std::find_if(from, groups.end(), [kind](const nc::Group& g) { return g.kind != kind; });
      bool open = true;
      switch (kind) {
      case NotificationKind::Message:
        addHeading(*m_list, i18n::tr("control-center.detail.notifications.messages"));
        break;
      case NotificationKind::Alert:
        addHeading(*m_list, i18n::tr("control-center.detail.notifications.alerts"));
        break;
      case NotificationKind::Quiet:
        open = m_quietOpen || std::any_of(from, end, [this](const nc::Group& g) {
          return m_replyId != 0 && std::ranges::contains(g.items, m_replyId, &Notification::id);
        });
        addQuietRow(*m_list, {from, end}, open);
        break;
      }
      for (; from != end; ++from) {
        if (open) {
          addGroup(*m_list, *from);
        }
      }
    }
  }
  if (!std::ranges::contains(m_stops, m_selected, &StopNode::stop)) {
    m_selected = {};
  }
  styleSelected();
  // The pointer reaches the new cards after their layout; until then the marks stay as they were.
  for (const Card& card : m_cards) {
    if (const auto it = marksShown.find(card.id); it != marksShown.end() && it->second > 0.0F) {
      card.hover->takeOver(it->second);
    }
  }
  if (m_reply == nullptr) {
    if (replyFocused) {
      input.setFocus(nullptr);
    }
    m_replyId = 0;
    m_replyDraft.clear();
    m_focusReply = false;
  }
  m_reflow.built();
}

void NotificationCenterPanel::addGroup(Flex& list, const nc::Group& group) {
  const float scale = contentScale();
  const nc::GroupView view = nc::viewOf(group, static_cast<std::size_t>(Tokens::componentNotificationStackVisible));
  auto column = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
  auto stack = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
  const std::string front = "c:" + std::to_string(group.items.front()->id);
  m_reflow.add("g:" + group.key, column.get());
  m_reflow.add("stack", stack.get(), column.get());
  if (!group.open) {
    m_reflow.fold(stack.get());
  }
  // Back cards come first: they draw under the front card.
  for (std::size_t k = view.peeks; k >= 1; --k) {
    auto peek = ui::row({.participatesInLayout = false});
    peek->setClipChildren(true);
    auto* back = static_cast<Flex*>(peek->addChild(ui::row({.participatesInLayout = false})));
    styleCard(*back, scale);
    m_peeks.push_back({.node = peek.get(), .card = back, .depth = static_cast<int>(k)});
    m_reflow.add("p:" + std::to_string(k), peek.get(), stack.get(), front);
    stack->addChild(std::move(peek));
  }
  const std::size_t firstPeek = m_peeks.size() - view.peeks;
  for (std::size_t i = 0; i < view.cards; ++i) {
    auto card = makeCard(*group.items[i]);
    m_cards.back().group = group.key;
    m_cards.back().stacked = view.footer;
    m_reflow.add("c:" + std::to_string(group.items[i]->id), card.get(), stack.get(), front);
    // Each card draws under the one above it, so an expanding stack slides out from under its front card.
    card->setZIndex(-static_cast<std::int32_t>(i));
    if (i == 0) {
      for (std::size_t p = firstPeek; p < m_peeks.size(); ++p) {
        m_peeks[p].front = card.get();
      }
    }
    stack->addChild(std::move(card));
  }
  if (view.peeks > 0) {
    stack->setPadding(0.0F, 0.0F, Tokens::componentNotificationStackOffset * static_cast<float>(view.peeks) * scale, 0.0F);
  }
  column->addChild(std::move(stack));

  if (view.footer) {
    const std::string key = group.key;
    const bool open = group.open;
    std::vector<std::uint32_t> ids;
    for (const Notification* n : group.items) {
      ids.push_back(n->id);
    }
    auto footer = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
    const std::string toggle = open ? i18n::tr("control-center.notifications.collapse-group")
                                    : i18n::tr("control-center.notifications.group-more", "count", static_cast<int>(group.items.size() - 1));
    footer->addChild(plainPill(toggle, scale, [this, key, open] {
      if (open) {
        m_openGroups.erase(key);
      } else {
        m_openGroups.insert(key);
      }
      requestRebuild();
    }, open ? "chevron-up" : "chevron-down"));
    footer->addChild(plainPill(i18n::tr("control-center.detail.notifications.clear"), scale, [this, ids] { clearItems(ids); }));
    m_reflow.add("footer", footer.get(), column.get());
    column->addChild(std::move(footer));
  }
  list.addChild(std::move(column));
}

void NotificationCenterPanel::openQuietMenu(std::uint32_t id, const Node& anchor) {
  const NotificationHistoryEntry* entry = m_notifications != nullptr ? m_notifications->findHistoryEntry(id) : nullptr;
  if (entry == nullptr) {
    return;
  }
  const AppMute app = muteOf(entry->notification);
  PanelManager::instance().openPanelMenu(
      quiet_menu::entries(*m_notifications, app), anchor, Tokens::componentMenuFixedWidth * contentScale(),
      [this, app](std::int32_t choice) {
        if (quiet_menu::apply(*m_notifications, app, choice)) {
          requestRebuild();
        } else {
          PanelManager::instance().openSettingsWindow("notifications", true);
        }
      }
  );
}

std::unique_ptr<Flex> NotificationCenterPanel::makeCard(const Notification& n) {
  const float scale = contentScale();
  const float tile = Tokens::sizeControlM * scale;
  auto card = std::make_unique<HoverCard>();
  card->setDirection(FlexDirection::Vertical);
  card->setAlign(FlexAlign::Stretch);
  card->setFillWidth(true);
  styleCard(*card, scale);
  auto content = ui::row({.align = FlexAlign::Start, .gap = Tokens::spaceP12 * scale, .padding = Tokens::spaceP12 * scale,
                          .fillWidth = true});

  IconSlot slot;
  auto frame = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .fill = colorSpecFromRole(ColorRole::Fill1),
                        .radius = Style::scaledRadius(Tokens::radiusR8, scale), .minWidth = tile, .minHeight = tile});
  frame->setMaxWidth(tile);
  auto image = std::make_unique<Image>();
  image->setFit(ImageFit::Cover);
  image->setSize(tile, tile);
  image->setRadius(Style::scaledRadius(Tokens::radiusR8, scale));
  image->setParticipatesInLayout(false);
  image->setVisible(false);
  slot.image = image.get();
  frame->addChild(ui::glyph({.out = &slot.fallback, .glyph = "bell", .glyphSize = Tokens::sizeSymbol * scale, .color = colorSpecFromRole(ColorRole::Label1)}));
  frame->addChild(std::move(image));
  const bool picture = n.imageData.has_value() && isNotificationPicture(*n.imageData);
  std::shared_ptr<const NotificationImageData> raw = n.imageData.shared();
  slot.icon = n.icon.value_or("");
  if (!picture) {
    slot.raw = raw;
  } else if (slot.icon.starts_with('/') || slot.icon.starts_with("file:")) {
    slot.icon.clear(); // the picture's own file: the tile shows the app
  }
  slot.desktopEntry = n.desktopEntry.value_or("");
  if (slot.raw != nullptr || !slot.icon.empty() || !slot.desktopEntry.empty()) {
    m_icons.push_back(std::move(slot));
  }
  content->addChild(std::move(frame));

  Card entry;
  entry.id = n.id;
  entry.expanded = m_expanded.contains(n.id);
  entry.marks = std::make_shared<CardMarks>();
  const float small = Tokens::typeFootnote.size * scale;
  const bool showAppName = m_config == nullptr || notificationSettings(m_config->config()).showAppName;
  // A quiet app says so on its cards, so its missing banners are no riddle.
  std::string source = showAppName ? notificationDisplayAppName(n) : std::string{};
  if (const AppMute* mute = m_notifications != nullptr ? m_notifications->appMute(muteOf(n).app) : nullptr; mute != nullptr) {
    source += (source.empty() ? "" : " · ") + quiet_menu::untilText(*mute);
  }
  auto top = ui::row(
      {.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale, .fillWidth = true},
      ui::label({.text = std::move(source), .fontSize = small, .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1,
                 .flexGrow = 1.0F}),
      // As wide as the three marks that take its place, so they never lie on the app's name.
      ui::label({.out = &entry.marks->age, .text = nc::ageText(n), .fontSize = small, .color = colorSpecFromRole(ColorRole::Label2),
                 .minWidth = (3.0F * Tokens::sizeControlS + Tokens::spaceP4) * scale, .textAlign = TextAlign::End})
  );
  auto text = ui::column({.align = FlexAlign::Stretch, .fillWidth = true}, std::move(top));
  text->setFlexGrow(1.0F);
  // An expanded card shows every line (maxLines 0); otherwise one title line and two body lines, as a banner.
  text->addChild(ui::label({
      .out = &entry.title,
      .text = n.summary.empty() ? notificationDisplayAppName(n) : n.summary,
      .fontSize = Tokens::typeHeadline.size * scale,
      .fontWeight = static_cast<FontWeight>(Tokens::typeHeadline.weight),
      .color = colorSpecFromRole(ColorRole::Label1),
      .maxLines = entry.expanded ? 0 : 1,
      .configure = [scale](Label& l) { l.setLineHeight(Tokens::typeHeadline.line * scale); },
  }));
  if (!n.body.empty()) {
    text->addChild(ui::label({
        .out = &entry.body,
        .text = n.body,
        .fontSize = small,
        .color = colorSpecFromRole(ColorRole::Label2),
        .maxLines = entry.expanded ? 0 : 2,
        .configure = [scale](Label& l) { l.setLineHeight(Tokens::typeFootnote.line * scale); },
    }));
    if (!entry.expanded && notificationKind(n) == NotificationKind::Message) {
      entry.chat = n.body;
    }
  }
  if (picture) {
    auto view = std::make_unique<Image>();
    view->setFit(ImageFit::Cover);
    view->setRadius(Style::scaledRadius(Tokens::radiusR8, scale));
    m_pictures.push_back({.image = view.get(), .raw = std::move(raw)});
    auto holder = ui::column({.align = FlexAlign::Stretch, .fillWidth = true}, std::move(view));
    holder->setPadding(Tokens::spaceP8 * scale, 0.0F, 0.0F, 0.0F);
    text->addChild(std::move(holder));
  }
  if (n.progress.has_value()) {
    Progress progress{.id = n.id};
    auto row = ui::row(
        {.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale, .fillWidth = true},
        ui::progressBar({.out = &progress.bar, .fill = colorSpecFromRole(ColorRole::Accent), .track = colorSpecFromRole(ColorRole::Fill2),
                         .radius = Tokens::spaceP4 * 0.5F * scale, .height = Tokens::spaceP4 * scale, .flexGrow = 1.0F}),
        ui::label({.out = &progress.value, .fontSize = small, .fontFeatures = "tnum", .color = colorSpecFromRole(ColorRole::Label2),
                   .minWidth = Tokens::spaceP32 * scale, .maxLines = 1, .textAlign = TextAlign::End})
    );
    row->setPadding(Tokens::spaceP4 * scale, 0.0F, 0.0F, 0.0F);
    text->addChild(std::move(row));
    m_progress.push_back(progress);
  }
  // Up to three named actions as pills under the text; "default" is the card click. A one-time code in the text adds
  // a Copy pill in front, and a web link an Open pill at the end; both work after the app has gone too. An open reply
  // field replaces the pills.
  const std::optional<VerificationCode> code = m_clipboard != nullptr ? notificationVerificationCode(n) : std::nullopt;
  const std::optional<NotificationLink> link = notificationLink(n);
  // The buttons that still do something: those of a sender that can be reached, and those with a saved target.
  std::vector<std::pair<std::string, std::string>> named;
  if (m_notifications != nullptr) {
    named = namedActions(n, n.actions.size());
    std::erase_if(named, [&](const auto& action) { return !m_notifications->canInvoke(n.id, action.first); });
  }
  if (!named.empty() || code.has_value() || link.has_value()) {
    const std::size_t own = (code.has_value() ? 1U : 0U) + (link.has_value() ? 1U : 0U);
    named.resize(std::min(named.size(), 3U - own));
    if (code.has_value()) {
      named.insert(named.begin(), {std::string(kCopyCodeAction),
                                   m_copiedId == n.id ? i18n::tr("notifications.copy-code.copied")
                                                      : i18n::tr("notifications.copy-code.button", "code", code->code)});
    }
    if (link.has_value()) {
      named.emplace_back(std::string(kOpenLinkAction), i18n::tr("notifications.open-link", "site", link->site));
    }
    if (m_replyId == n.id && std::ranges::any_of(named, [](const auto& a) { return a.first == "inline-reply"; })) {
      text->addChild(ui::column(
          {.align = FlexAlign::Stretch, .paddingV = Tokens::spaceP4 * scale},
          notificationReplyField({
              .input = &m_reply,
              .text = m_replyDraft,
              .scale = scale,
              .onChange = [this](const std::string& draft) { m_replyDraft = draft; },
              .onSend = [this, id = n.id](const std::string& reply) { sendReply(id, reply); },
              .onCancel = [this] { closeReply(); },
          })
      ));
      fadeInSwapped(n.id, *text->children().back());
    } else if (!named.empty()) {
      auto row = ui::row({.wrap = true, .gap = Tokens::spaceP8 * scale, .paddingV = Tokens::spaceP4 * scale,
                          .fillWidth = true});
      for (const auto& [key, label] : named) {
        auto button = pill(label, scale, [this, id = n.id, key] {
          if (key == "inline-reply") {
            openReply(id);
          } else if (key == kCopyCodeAction) {
            copyCode(id);
          } else if (key == kOpenLinkAction) {
            openLink(id);
          } else {
            activate(id, key);
          }
        });
        if (row->children().empty()) {
          button->setVariant(ButtonVariant::Primary);
        }
        row->addChild(std::move(button));
      }
      text->addChild(std::move(row));
      fadeInSwapped(n.id, *text->children().back());
    }
  }
  content->addChild(std::move(text));
  auto area = std::make_unique<CardArea>();
  area->setCursorShape(CursorShape::Pointer);
  area->setAcceptedButtons(InputArea::buttonMask(BTN_LEFT) | InputArea::buttonMask(BTN_RIGHT));
  area->setOnClick([this, id = n.id, marks = entry.marks](const InputArea::PointerData& p) {
    if (p.button == BTN_RIGHT) {
      openQuietMenu(id, *marks->quiet);
    } else {
      openCard(id);
    }
  });
  area->addChild(std::move(content));
  card->addChild(std::move(area));

  // The clear mark replaces the age while the pointer is on the card (proto .o-x).
  auto clear = markButton("x", i18n::tr("control-center.notifications.clear"), scale, [this, id = n.id] { clearItems({id}); });
  entry.marks->clear = clear.get();
  card->addChild(std::move(clear));
  // The chevron mark beside it shows while the text is cut or the card is expanded (doLayout knows which).
  auto expand = markButton(
      entry.expanded ? "chevron-up" : "chevron-down",
      i18n::tr(entry.expanded ? "control-center.notifications.collapse-group" : "control-center.notifications.expand"), scale,
      [this, id = n.id] { toggleExpanded(id); }
  );
  entry.marks->expand = expand.get();
  card->addChild(std::move(expand));
  const std::string quietName = i18n::tr("notifications.quiet.title", "app", muteOf(n).name);
  auto quiet = markButton("bell-off", quietName, scale, [this, id = n.id, marks = std::weak_ptr(entry.marks)] {
    if (const auto held = marks.lock()) {
      openQuietMenu(id, *held->quiet);
    }
  });
  quiet->setTooltip(quietName);
  entry.marks->quiet = quiet.get();
  card->addChild(std::move(quiet));
  entry.hover = card->setOnHoverFade([marks = entry.marks](float shown) {
    marks->shown = shown;
    marks->apply();
    PanelManager::instance().requestRedraw();
  });
  entry.node = card.get();
  m_cards.push_back(entry);
  m_stops.push_back({.stop = {.kind = Stop::Kind::Card, .id = n.id}, .node = entry.node});
  return card;
}

void NotificationCenterPanel::addHeading(Flex& list, std::string text) {
  const float scale = contentScale();
  auto label = ui::label({.text = std::move(text), .fontSize = Tokens::typeFootnote.size * scale,
                          .fontWeight = static_cast<FontWeight>(Tokens::typeHeadline.weight),
                          .color = colorSpecFromRole(ColorRole::Label2)});
  const std::string key = "h:" + std::string(label->text());
  auto row = ui::row({.align = FlexAlign::Center, .fillWidth = true}, std::move(label));
  m_reflow.add(key, row.get());
  row->setPadding(Tokens::spaceP4 * scale, Tokens::spaceP4 * scale, 0.0F, Tokens::spaceP4 * scale);
  list.addChild(std::move(row));
}

void NotificationCenterPanel::addQuietRow(Flex& list, std::span<const nc::Group> groups, bool open) {
  const float scale = contentScale();
  std::vector<std::uint32_t> ids;
  std::string apps;
  for (const nc::Group& group : groups) {
    for (const Notification* n : group.items) {
      ids.push_back(n->id);
    }
    apps += (apps.empty() ? "" : ", ") + group.label;
  }
  const auto toggle = [this, open] { setQuietOpen(!open); };
  auto row = ui::row(
      {.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale, .minHeight = Tokens::sizeControlL * scale, .fillWidth = true},
      ui::label({.text = i18n::tr("control-center.detail.notifications.quiet"), .fontSize = Tokens::typeHeadline.size * scale,
                 .fontWeight = static_cast<FontWeight>(Tokens::typeHeadline.weight), .color = colorSpecFromRole(ColorRole::Label1)}),
      ui::label({.text = open ? std::string{} : std::move(apps), .fontSize = Tokens::typeFootnote.size * scale,
                 .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1, .flexGrow = 1.0F})
  );
  row->setPadding(0.0F, Tokens::spaceP4 * scale, 0.0F, Tokens::spaceP12 * scale);
  const std::string count = std::to_string(ids.size());
  if (open) {
    row->addChild(plainPill(i18n::tr("control-center.detail.notifications.clear"), scale, [this, ids = std::move(ids)] { clearItems(ids); }));
  }
  row->addChild(plainPill(count, scale, toggle, open ? "chevron-up" : "chevron-down"));
  auto area = std::make_unique<CardArea>();
  area->setCursorShape(CursorShape::Pointer);
  area->setOnClick([toggle](const InputArea::PointerData&) { toggle(); });
  area->addChild(std::move(row));
  auto card = ui::column({.align = FlexAlign::Stretch, .fillWidth = true}, std::move(area));
  styleCard(*card, scale);
  m_reflow.add("quiet", card.get());
  m_stops.push_back({.stop = {.kind = Stop::Kind::QuietRow}, .node = card.get()});
  list.addChild(std::move(card));
}

void NotificationCenterPanel::setQuietOpen(bool open) {
  m_quietOpen = open;
  requestRebuild();
}

void NotificationCenterPanel::addFocusCard(Flex& list) {
  const auto active = m_notifications != nullptr ? m_notifications->focus().active() : std::nullopt;
  const auto held = active.has_value() ? m_notifications->heldByApp() : std::vector<std::pair<std::string, int>>{};
  if (held.empty()) {
    return;
  }
  const float scale = contentScale();
  const focus::Focus* mode = m_notifications->focus().find(active->focusId);
  int total = 0;
  std::string apps;
  for (std::size_t i = 0; i < held.size(); ++i) {
    total += held[i].second;
    if (i < 3) {
      apps += (i == 0 ? "" : ", ") + held[i].first;
    }
  }
  if (held.size() > 3) {
    apps = i18n::tr("notifications.internal.focus-summary-more", "apps", apps, "count", held.size() - 3);
  }
  const float tile = Tokens::sizeControlM * scale;
  auto card = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale, .padding = Tokens::spaceP12 * scale, .fillWidth = true});
  styleCard(*card, scale);
  auto frame = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .fill = colorSpecFromRole(ColorRole::Fill1),
                        .radius = tile * 0.5F, .minWidth = tile, .minHeight = tile},
                       ui::glyph({.glyph = mode != nullptr && !mode->glyph.empty() ? mode->glyph : "moon",
                                  .glyphSize = Tokens::sizeSymbol * scale, .color = colorSpecFromRole(ColorRole::Label1)}));
  card->addChild(std::move(frame));
  const std::string name = mode == nullptr || mode->id == "dnd" ? i18n::tr("control-center.detail.focus.dnd") : mode->name;
  auto text = ui::column(
      {.align = FlexAlign::Stretch, .fillWidth = true},
      ui::label({.text = i18n::tr("control-center.detail.notifications.focus-on", "focus", name),
                 .fontSize = Tokens::typeHeadline.size * scale, .fontWeight = static_cast<FontWeight>(Tokens::typeHeadline.weight),
                 .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1}),
      ui::label({.text = i18n::trp("control-center.detail.notifications.held", total, "apps", apps), .fontSize = Tokens::typeFootnote.size * scale,
                 .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1})
  );
  text->setFlexGrow(1.0F);
  card->addChild(std::move(text));
  card->addChild(pill(i18n::tr("control-center.detail.notifications.end-focus"), scale, [this] {
    m_notifications->endFocus();
    requestRebuild();
  }));
  m_reflow.add("focus", card.get());
  list.addChild(std::move(card));
}

void NotificationCenterPanel::clearItems(std::vector<std::uint32_t> ids) {
  commitClear();
  // The keys go on from the card that takes the cleared one's place.
  const auto at = std::ranges::find(m_stops, m_selected, &StopNode::stop);
  if (at != m_stops.end() && m_selected.kind == Stop::Kind::Card && std::ranges::contains(ids, m_selected.id)) {
    const auto cardLeft = [&ids](const StopNode& s) { return s.stop.kind == Stop::Kind::Card && !std::ranges::contains(ids, s.stop.id); };
    // The open Quiet row goes with the last card under it.
    const auto left = [&](const StopNode& s) {
      return s.stop.kind == Stop::Kind::QuietRow ? !m_quietOpen || std::any_of(at, m_stops.end(), cardLeft) : cardLeft(s);
    };
    if (const auto next = std::find_if(at, m_stops.end(), left); next != m_stops.end()) {
      m_selected = next->stop;
    } else {
      const auto before = std::find_if(std::make_reverse_iterator(at), m_stops.rend(), left);
      m_selected = before != m_stops.rend() ? before->stop : Stop{};
    }
  }
  m_hidden.insert(ids.begin(), ids.end());
  m_undoTimer.start(kUndoTime, [this] {
    commitClear();
    requestRebuild();
  });
  requestRebuild();
}

void NotificationCenterPanel::commitClear() {
  m_undoTimer.stop();
  const std::set<std::uint32_t> gone = std::exchange(m_hidden, {});
  if (gone.empty() || m_notifications == nullptr) {
    return;
  }
  if (std::ranges::all_of(m_notifications->history(), [&gone](const NotificationHistoryEntry& e) { return gone.contains(e.notification.id); })) {
    m_notifications->clearHistory();
    return;
  }
  for (const std::uint32_t id : gone) {
    m_notifications->removeHistoryEntry(id);
  }
}

void NotificationCenterPanel::undoClear() {
  m_undoTimer.stop();
  m_hidden.clear();
  requestRebuild();
}

void NotificationCenterPanel::select(Stop stop) {
  m_selected = stop;
  m_revealSelected = true;
  styleSelected();
  PanelManager::instance().requestLayout();
}

void NotificationCenterPanel::styleSelected() {
  for (const StopNode& row : m_stops) {
    const bool on = row.stop == m_selected;
    row.node->setBorder(on ? focusRingColorSpec() : colorSpecFromRole(ColorRole::GlassCardEdge),
                         (on ? Style::focusRingWidth : 0.5F) * contentScale());
  }
}

bool NotificationCenterPanel::handleGlobalKey(std::uint32_t sym, std::uint32_t modifiers, bool pressed, bool preedit) {
  if (!pressed || preedit || m_notifications == nullptr || m_reply != nullptr) {
    return false; // an open reply field has the keys
  }
  if (sym == XKB_KEY_z && (modifiers & KeyMod::Ctrl) != 0 && !m_hidden.empty()) {
    undoClear();
    return true;
  }
  if (m_stops.empty() || modifiers != 0) {
    return false;
  }
  if (sym == XKB_KEY_Down || sym == XKB_KEY_Up) {
    const auto stop = std::ranges::find(m_stops, m_selected, &StopNode::stop);
    if (stop == m_stops.end()) {
      select(sym == XKB_KEY_Down ? m_stops.front().stop : m_stops.back().stop);
    } else if (sym == XKB_KEY_Down && std::next(stop) != m_stops.end()) {
      select(std::next(stop)->stop);
    } else if (sym == XKB_KEY_Up && stop != m_stops.begin()) {
      select(std::prev(stop)->stop);
    }
    return true;
  }
  switch (m_selected.kind) {
  case Stop::Kind::None:
    return false;
  case Stop::Kind::Card:
    return handleCardKey(sym, m_selected.id);
  case Stop::Kind::QuietRow:
    return handleQuietRowKey(sym);
  }
  return false;
}

bool NotificationCenterPanel::handleQuietRowKey(std::uint32_t sym) {
  switch (sym) {
  case XKB_KEY_Return:
  case XKB_KEY_KP_Enter:
    setQuietOpen(!m_quietOpen);
    return true;
  case XKB_KEY_Right:
    setQuietOpen(true);
    return true;
  case XKB_KEY_Left:
    setQuietOpen(false);
    return true;
  default:
    return false;
  }
}

bool NotificationCenterPanel::handleCardKey(std::uint32_t sym, std::uint32_t id) {
  const auto at = std::ranges::find(m_cards, id, &Card::id);
  if (at == m_cards.end()) {
    return false;
  }
  const std::string group = at->group;
  const bool stacked = at->stacked;
  switch (sym) {
  case XKB_KEY_Return:
  case XKB_KEY_KP_Enter:
    openCard(id);
    return true;
  case XKB_KEY_Delete:
  case XKB_KEY_BackSpace:
    clearItems({id});
    return true;
  case XKB_KEY_Right:
    if (stacked && !m_openGroups.contains(group)) {
      m_openGroups.insert(group);
      requestRebuild();
    } else if (!at->expanded && at->marks->expandable) {
      toggleExpanded(id);
    }
    return true;
  case XKB_KEY_Left:
    if (at->expanded) {
      toggleExpanded(id);
    } else if (stacked && m_openGroups.contains(group)) {
      const auto front = std::ranges::find(m_cards, group, &Card::group);
      m_selected = {.kind = Stop::Kind::Card, .id = front->id};
      m_openGroups.erase(group);
      requestRebuild();
    }
    return true;
  default:
    return false;
  }
}

void NotificationCenterPanel::fadeInSwapped(std::uint32_t id, Node& part) {
  if (id == m_swappedId) {
    m_swappedId = 0;
    fadeInReplyPart(part, m_animations);
  }
}

void NotificationCenterPanel::openReply(std::uint32_t id) {
  m_replyId = m_swappedId = id;
  m_replyDraft.clear();
  m_focusReply = true;
  requestRebuild();
}

void NotificationCenterPanel::closeReply() {
  m_swappedId = std::exchange(m_replyId, 0);
  m_replyDraft.clear();
  m_focusReply = false;
  requestRebuild();
}

void NotificationCenterPanel::sendReply(std::uint32_t id, const std::string& text) {
  if (m_notifications == nullptr || !m_notifications->invokeInlineReply(id, text, true)) {
    return;
  }
  closeReply();
}

void NotificationCenterPanel::openLink(std::uint32_t id) {
  const NotificationHistoryEntry* entry = m_notifications != nullptr ? m_notifications->findHistoryEntry(id) : nullptr;
  if (const auto link = entry != nullptr ? notificationLink(entry->notification) : std::nullopt; link.has_value()) {
    const std::string token = m_platform != nullptr ? m_platform->requestActivationToken(m_platform->lastPointerSurface()) : std::string{};
    (void)net::openInBrowser(link->url, token);
    PanelManager::instance().closePanel();
  }
}

void NotificationCenterPanel::copyCode(std::uint32_t id) {
  if (m_notifications == nullptr || m_clipboard == nullptr) {
    return;
  }
  const Notification* notification = m_notifications->findNotification(id);
  if (notification == nullptr) {
    return;
  }
  if (auto code = notificationVerificationCode(*notification);
      code.has_value() && m_clipboard->copySecretText(std::move(code->code))) {
    m_copiedId = id;
    m_notifications->codeCopied(id);
    requestRebuild();
  }
}

void NotificationCenterPanel::activate(std::uint32_t id, const std::string& action) {
  if (m_notifications == nullptr || !m_notifications->canInvoke(id, action)) {
    return;
  }
  const std::string token = m_platform != nullptr ? m_platform->requestActivationToken(m_platform->lastPointerSurface()) : std::string{};
  (void)m_notifications->invokeAction(id, action, token, true);
  PanelManager::instance().closePanel();
}

void NotificationCenterPanel::openCard(std::uint32_t id) {
  const NotificationHistoryEntry* entry = m_notifications != nullptr ? m_notifications->findHistoryEntry(id) : nullptr;
  if (entry == nullptr) {
    return;
  }
  const Notification& n = entry->notification;
  // A message that opens this list only unfolds in it.
  if (opensOnTap(n) && !std::holds_alternative<NoticeTarget::NotificationPanel>(n.target.kind())
      && m_notifications->canInvoke(id, "default")) {
    activate(id, "default");
    return;
  }
  // Another app sent no action, or it has gone since. The shell's own message without one only unfolds.
  if (n.origin != NotificationOrigin::Internal) {
    switch (notification_sender::open(m_platform, n.desktopEntry.value_or(""), n.appName)) {
    case notification_sender::Opened::App: PanelManager::instance().closePanel(); return;
    case notification_sender::Opened::PhonePage: return;
    case notification_sender::Opened::Nothing: break;
    }
  }
  if (const auto card = std::ranges::find(m_cards, id, &Card::id); card != m_cards.end() && card->marks->expandable) {
    toggleExpanded(id);
  }
}

void NotificationCenterPanel::loadIcons(Renderer& renderer) {
  const int px = static_cast<int>(std::ceil(Tokens::sizeControlM * contentScale()));
  for (IconSlot& slot : m_icons) {
    if (slot.done) {
      continue;
    }
    slot.done = true;
    const NotificationIconResult icon = loadNotificationIcon(
        *slot.image, renderer, {.raw = slot.raw.get(), .icon = slot.icon, .desktopEntry = slot.desktopEntry}, &m_iconResolver,
        {.targetSize = px, .mipmap = true}
    );
    slot.fallback->setGlyph(icon.glyph);
    slot.image->setVisible(icon.loaded);
    slot.fallback->setVisible(!icon.loaded);
  }
}

void NotificationCenterPanel::syncProgress() {
  for (const Progress& progress : m_progress) {
    const NotificationHistoryEntry* entry = m_notifications != nullptr ? m_notifications->findHistoryEntry(progress.id) : nullptr;
    if (entry != nullptr && entry->notification.progress.has_value()) {
      progress.bar->setProgress(*entry->notification.progress);
      progress.value->setText(std::format("{}%", std::lround(*entry->notification.progress * 100.0F)));
    }
  }
}

void NotificationCenterPanel::doUpdate(Renderer& /*renderer*/) {
  if (m_list != nullptr && (m_dirty || contentKey() != m_key)) {
    // A rebuild frees the pressed button, and its click with it: it waits for the release.
    auto& panels = PanelManager::instance();
    if (panels.inputDispatcher().pointerCaptured()) {
      panels.updateOnRelease();
    } else {
      rebuild();
      panels.requestLayout();
    }
  }
  syncProgress();
  if (m_focusReply && m_reply != nullptr) {
    m_focusReply = false;
    PanelManager::instance().inputDispatcher().setFocus(m_reply->inputArea());
  }
}

float NotificationCenterPanel::measureContentHeight(Renderer& /*renderer*/, float /*contentWidth*/) {
  if (m_column == nullptr || m_list == nullptr) {
    return 0.0F;
  }
  // The scroll view lays its content out at its natural height.
  const float natural = (Tokens::sizeControlXl + Tokens::spaceP8) * contentScale() + m_list->height();
  return m_maxHeight > 0.0F ? std::min(natural, m_maxHeight) : natural;
}

void NotificationCenterPanel::doLayout(Renderer& renderer, float width, float height) {
  if (m_column == nullptr) {
    return;
  }
  loadIcons(renderer);
  const float scale = contentScale();
  // Card padding, icon tile and gap beside the text column.
  const float pictureWidth = std::max(1.0F, width - (3.0F * Tokens::spaceP12 + Tokens::sizeControlM) * scale);
  for (Card& card : m_cards) {
    if (card.body != nullptr && !card.chat.empty()) {
      card.body->setMaxWidth(pictureWidth);
      card.older = showNewestLines(*card.body, card.chat, renderer);
    }
  }
  for (Picture& picture : m_pictures) {
    picture.image->setSize(pictureWidth, notificationPictureHeight(*picture.raw, pictureWidth / scale) * scale);
    if (!std::exchange(picture.done, true)) {
      picture.image->setVisible(loadNotificationIcon(*picture.image, renderer, {.raw = picture.raw.get(), .icon = {}, .desktopEntry = {}}, nullptr, {}).loaded);
    }
  }
  // The first layout of an open gets the whole slot, later ones the fitted height (never more): the largest is the slot.
  // The column stops center_reserve - center_top above the slot's bottom.
  m_slotHeight = std::max(m_slotHeight, height);
  m_maxHeight = std::max(0.0F, m_slotHeight - (Tokens::componentNotificationCenterReserve - Tokens::componentNotificationCenterTop) * scale);
  m_reflow.beforeLayout();
  m_column->setSize(width, height);
  m_column->layout(renderer);

  for (const Card& card : m_cards) {
    CardMarks& marks = *card.marks;
    marks.clear->layout(renderer);
    marks.expand->layout(renderer);
    marks.quiet->layout(renderer);
    // On the line of the age, above the title.
    const float inset = Tokens::spaceP8 * scale;
    const float top = Tokens::spaceP4 * scale;
    marks.clear->setPosition(card.node->width() - inset - marks.clear->width(), top);
    marks.expand->setPosition(marks.clear->x() - Tokens::spaceP4 * scale - marks.expand->width(), top);
    // Whether the text was cut is known only after this layout.
    marks.expandable = card.expanded || card.older || card.title->ellipsized() || (card.body != nullptr && card.body->ellipsized());
    marks.quiet->setPosition(
        (marks.expandable ? marks.expand : marks.clear)->x() - Tokens::spaceP4 * scale - marks.quiet->width(), top
    );
    marks.apply();
  }
  for (const Peek& peek : m_peeks) {
    // A back card `depth` steps deep: scaled about its bottom centre, its bottom edge `depth` steps under the front card's.
    // Only the strip under the card in front shows, so the translucent fills never stack.
    const float s = 1.0F - (1.0F - Tokens::componentNotificationStackScale) * static_cast<float>(peek.depth);
    const float step = Tokens::componentNotificationStackOffset * scale;
    const float w = peek.front->width() * s;
    const float h = peek.front->height() * s;
    const float bottom = peek.front->y() + peek.front->height() + step * static_cast<float>(peek.depth);
    peek.node->setPosition(peek.front->x() + (peek.front->width() - w) * 0.5F, bottom - step);
    peek.node->setSize(w, step);
    peek.card->setPosition(0.0F, step - h);
    peek.card->setSize(w, h);
  }
  // Keep the card the keys chose in view.
  if (const auto at = std::ranges::find(m_stops, m_selected, &StopNode::stop); std::exchange(m_revealSelected, false) && at != m_stops.end()) {
    float x = 0.0F;
    float cardY = 0.0F;
    float listY = 0.0F;
    Node::absolutePosition(at->node, x, cardY);
    Node::absolutePosition(m_list, x, listY);
    const float top = cardY - listY;
    const float view = m_scroll->height();
    if (top < m_scroll->scrollOffset()) {
      m_scroll->setScrollOffset(top);
    } else if (top + at->node->height() > m_scroll->scrollOffset() + view) {
      m_scroll->setScrollOffset(top + at->node->height() - view);
    }
  }
  m_reflow.afterLayout(m_animations);
}
