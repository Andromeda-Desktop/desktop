#include "shell/notification_center/notification_center_panel.h"

#include "shell/notification_center/quiet_menu.h"

#include "clipboard/clipboard_service.h"
#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "core/input/cursor_shape.h"
#include "i18n/i18n.h"
#include "notification/notification_display_name.h"
#include "notification/notification_manager.h"
#include "notification/verification_code.h"
#include "render/scene/input_area.h"
#include "shell/notification_center/notification_icon.h"
#include "shell/notification_center/notification_reply_field.h"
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
#include "ui/style.h"

#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <algorithm>
#include <cmath>
#include <format>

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

} // namespace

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
    if (event == NotificationEvent::Added) {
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
  m_selected = 0;
  m_revealSelected = false;
  m_undo = nullptr;
  m_openGroups.clear();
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
  m_peeks.clear();
  m_moving.clear();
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
        "{}:{}:{}:{}:{:x};", entry.notification.id, nc::ageText(entry.notification), entry.notification.imageData.has_value(),
        entry.notification.progress.has_value(), std::hash<std::string>{}(entry.notification.summary + "\n" + entry.notification.body)
    );
  }
  for (const std::string& group : m_openGroups) {
    key += "+" + group;
  }
  for (const AppMute& mute : m_notifications->mutedApps()) {
    key += std::format("!{}{}", mute.app, mute.untilEpochSec.value_or(0));
  }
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

void NotificationCenterPanel::captureReflow() {
  m_reflowFrom.clear();
  for (const Moving& m : m_moving) {
    float x = 0.0F;
    float y = 0.0F;
    Node::absolutePosition(m.node, x, y);
    m_reflowFrom[m.key] = y;
  }
}

void NotificationCenterPanel::playReflow() {
  for (const Moving& m : m_moving) {
    auto it = m_reflowFrom.find(m.key);
    const bool entering = it == m_reflowFrom.end();
    if (entering) {
      it = m_reflowFrom.find(m.from);
    }
    if (it == m_reflowFrom.end()) {
      continue;
    }
    float x = 0.0F;
    float y = 0.0F;
    Node::absolutePosition(m.node, x, y);
    const float dy = it->second - y;
    Node* node = m.node;
    if (std::abs(dy) < 0.5F || m_animations == nullptr) {
      continue;
    }
    // Cards are translucent: an entering card shows only in the last third of its travel, once it is mostly clear of
    // the card it slides out from under.
    node->setTranslation(0.0F, dy);
    if (entering) {
      node->setOpacity(0.0F);
    }
    m_animations->animateSpatial(
        dy, 0.0F, Style::spring(Tokens::springMove),
        [node, dy, entering](float v) {
          node->setTranslation(0.0F, v);
          if (entering) {
            node->setOpacity(std::clamp(1.0F - 3.0F * v / dy, 0.0F, 1.0F));
          }
        },
        [node] { node->setOpacity(1.0F); }, node
    );
  }
  m_reflowFrom.clear();
}

// Collapse mirrors expand: the group's back cards slide under its front card while the footer and everything below
// move up by the height they free; the rebuild then lands on the same layout, and playReflow absorbs any rest.
void NotificationCenterPanel::collapseGroup(const std::string& key) {
  const std::string footerKey = "f:" + key;
  const auto footer = std::find_if(m_moving.begin(), m_moving.end(), [&](const Moving& m) { return m.key == footerKey; });
  if (footer == m_moving.end() || m_animations == nullptr) {
    m_openGroups.erase(key);
    requestRebuild();
    return;
  }
  const std::string front = footer == m_moving.begin() ? std::string{} : std::prev(footer)->from;
  const auto first = std::find_if(m_moving.begin(), footer, [&](const Moving& m) { return m.key == front; });
  if (first == footer) {
    m_openGroups.erase(key);
    requestRebuild();
    return;
  }
  const auto bottomOf = [](const Node* node) {
    float x = 0.0F;
    float y = 0.0F;
    Node::absolutePosition(node, x, y);
    return y + node->height();
  };
  const float frontBottom = bottomOf(first->node);
  const auto backs = static_cast<std::size_t>(std::distance(first, footer)) - 1;
  const std::size_t peeks = std::min(backs, static_cast<std::size_t>(Tokens::componentNotificationStackVisible) - 1);
  const float shift = bottomOf(std::prev(footer)->node) - frontBottom
                      - Tokens::componentNotificationStackOffset * contentScale() * static_cast<float>(peeks);
  for (auto it = std::next(first); it != footer; ++it) {
    Node* node = it->node;
    const float dy = frontBottom - bottomOf(node);
    m_animations->animateSpatial(
        0.0F, dy, Style::spring(Tokens::springMove),
        [node, dy](float v) {
          node->setTranslation(0.0F, v);
          node->setOpacity(std::clamp(1.0F - 3.0F * v / dy, 0.0F, 1.0F));
        },
        {}, node
    );
  }
  for (auto it = footer; it != m_moving.end(); ++it) {
    Node* node = it->node;
    const bool last = std::next(it) == m_moving.end();
    m_animations->animateSpatial(
        0.0F, -shift, Style::spring(Tokens::springMove), [node](float v) { node->setTranslation(0.0F, v); },
        last ? std::function<void()>([this, key] {
          captureReflow();
          m_openGroups.erase(key);
          requestRebuild();
        })
             : std::function<void()>{},
        node
    );
  }
}

void NotificationCenterPanel::toggleExpanded(std::uint32_t id) {
  captureReflow();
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
  m_focusReply = m_focusReply
                 || (m_reply != nullptr && PanelManager::instance().inputDispatcher().focusedArea() == m_reply->inputArea());
  m_reply = nullptr;
  m_cards.clear();
  m_peeks.clear();
  m_moving.clear();
  m_icons.clear();
  m_pictures.clear();
  m_progress.clear();
  while (!m_list->children().empty()) {
    m_list->removeChild(m_list->children().back().get());
  }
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
    m_list->addChild(std::move(empty));
  } else {
    // Today needs no heading; each earlier day says its name once, above the first app last heard from that day.
    nc::Day day = nc::Day::Today;
    for (const nc::Group& group : groups) {
      if (const nc::Day at = nc::dayOf(*group.items.front(), std::chrono::system_clock::now()); at > day) {
        day = at;
        addHeading(*m_list, i18n::tr(at == nc::Day::Yesterday ? "control-center.notifications.filter.yesterday"
                                                              : "control-center.detail.notifications.earlier"));
      }
      addGroup(*m_list, group);
    }
  }
  if (std::ranges::find(m_cards, m_selected, &Card::id) == m_cards.end()) {
    m_selected = 0;
  }
  styleSelected();
  if (m_reply == nullptr) {
    m_replyId = 0;
    m_replyDraft.clear();
    m_focusReply = false;
  }
}

void NotificationCenterPanel::addGroup(Flex& list, const nc::Group& group) {
  const float scale = contentScale();
  const nc::GroupView view = nc::viewOf(group, static_cast<std::size_t>(Tokens::componentNotificationStackVisible));
  auto column = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
  auto stack = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
  // Back cards come first: they draw under the front card.
  for (std::size_t k = view.peeks; k >= 1; --k) {
    auto peek = ui::row({.participatesInLayout = false});
    peek->setClipChildren(true);
    auto* back = static_cast<Flex*>(peek->addChild(ui::row({.participatesInLayout = false})));
    styleCard(*back, scale);
    m_peeks.push_back({.node = peek.get(), .card = back, .depth = static_cast<int>(k)});
    m_moving.push_back({.key = "p:" + group.key + ":" + std::to_string(k), .from = "c:" + std::to_string(group.items.front()->id), .node = peek.get()});
    stack->addChild(std::move(peek));
  }
  const std::size_t firstPeek = m_peeks.size() - view.peeks;
  for (std::size_t i = 0; i < view.cards; ++i) {
    auto card = makeCard(*group.items[i]);
    m_cards.back().group = group.key;
    m_moving.push_back({.key = "c:" + std::to_string(group.items[i]->id), .from = "c:" + std::to_string(group.items.front()->id), .node = card.get()});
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
        collapseGroup(key);
        return;
      }
      captureReflow();
      m_openGroups.insert(key);
      requestRebuild();
    }, open ? "chevron-up" : "chevron-down"));
    footer->addChild(plainPill(i18n::tr("control-center.detail.notifications.clear"), scale, [this, ids] { clearItems(ids); }));
    m_moving.push_back({.key = "f:" + key, .node = footer.get()});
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
  auto card = ui::row({.align = FlexAlign::Start, .gap = Tokens::spaceP12 * scale, .padding = Tokens::spaceP12 * scale,
                       .fillWidth = true});
  styleCard(*card, scale);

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
  std::shared_ptr<const NotificationImageData> raw = n.imageData.has_value() ? std::make_shared<const NotificationImageData>(*n.imageData) : nullptr;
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
  card->addChild(std::move(frame));

  Card entry;
  entry.expanded = m_expanded.contains(n.id);
  entry.hover = std::make_shared<CardHover>();
  const float small = Tokens::typeFootnote.size * scale;
  const bool showAppName = m_config == nullptr || m_config->config().notification.showAppName;
  // A quiet app says so on its cards, so its missing banners are no riddle.
  std::string source = showAppName ? notificationDisplayAppName(n) : std::string{};
  if (const AppMute* mute = m_notifications != nullptr ? m_notifications->appMute(muteOf(n).app) : nullptr; mute != nullptr) {
    source += (source.empty() ? "" : " · ") + quiet_menu::untilText(*mute);
  }
  auto top = ui::row(
      {.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale, .fillWidth = true},
      ui::label({.text = std::move(source), .fontSize = small, .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1,
                 .flexGrow = 1.0F}),
      ui::label({.out = &entry.age, .text = nc::ageText(n), .fontSize = small, .color = colorSpecFromRole(ColorRole::Label2)})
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
  // a Copy pill in front, which works after the app has gone too. An open reply field replaces the pills.
  std::vector<std::pair<Node*, std::string>> actions;
  bool replying = false;
  const bool actionsShown = m_config == nullptr || m_config->config().notification.showActions;
  const std::optional<VerificationCode> code =
      actionsShown && m_clipboard != nullptr ? notificationVerificationCode(n) : std::nullopt;
  const bool appActions = actionsShown && m_notifications != nullptr && m_notifications->canInvokeActions(n.id);
  if (appActions || code.has_value()) {
    auto named = appActions ? namedActions(n, code.has_value() ? 2 : 3) : std::vector<std::pair<std::string, std::string>>{};
    if (code.has_value()) {
      named.insert(named.begin(), {std::string(kCopyCodeAction),
                                   m_copiedId == n.id ? i18n::tr("notifications.copy-code.copied")
                                                      : i18n::tr("notifications.copy-code.button", "code", code->code)});
    }
    replying = m_replyId == n.id && std::ranges::any_of(named, [](const auto& a) { return a.first == "inline-reply"; });
    if (replying) {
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
    } else {
      auto row = ui::row({.wrap = true, .gap = Tokens::spaceP8 * scale, .paddingV = Tokens::spaceP4 * scale,
                          .fillWidth = true});
      for (auto& [key, label] : named) {
        auto button = pill(label, scale, {});
        if (actions.empty()) {
          button->setVariant(ButtonVariant::Primary);
        }
        actions.emplace_back(button.get(), std::move(key));
        row->addChild(std::move(button));
      }
      if (!actions.empty()) {
        text->addChild(std::move(row));
      }
    }
  }
  card->addChild(std::move(text));

  // The clear mark replaces the age while the pointer is on the card (proto .o-x); one area takes hover and clicks.
  const float mark = Tokens::sizeControlS * scale;
  auto clear = ui::row({.out = &entry.clear, .align = FlexAlign::Center, .justify = FlexJustify::Center,
                        .fill = colorSpecFromRole(ColorRole::Fill1), .radius = mark * 0.5F, .width = mark, .height = mark,
                        .visible = false, .participatesInLayout = false},
                       ui::glyph({.glyph = "x", .glyphSize = Tokens::sizeSymbol * scale, .color = colorSpecFromRole(ColorRole::Label1)}));
  card->addChild(std::move(clear));
  // The chevron mark beside it shows while the text is cut or the card is expanded (doLayout knows which).
  auto expand = ui::row({.out = &entry.expand, .align = FlexAlign::Center, .justify = FlexJustify::Center,
                         .fill = colorSpecFromRole(ColorRole::Fill1), .radius = mark * 0.5F, .width = mark, .height = mark,
                         .visible = false, .participatesInLayout = false},
                        ui::glyph({.glyph = entry.expanded ? "chevron-up" : "chevron-down", .glyphSize = Tokens::sizeSymbol * scale,
                                   .color = colorSpecFromRole(ColorRole::Label1)}));
  card->addChild(std::move(expand));
  auto quiet = ui::row({.out = &entry.quiet, .align = FlexAlign::Center, .justify = FlexJustify::Center,
                        .fill = colorSpecFromRole(ColorRole::Fill1), .radius = mark * 0.5F, .width = mark, .height = mark,
                        .visible = false, .participatesInLayout = false},
                       ui::glyph({.glyph = "bell-off", .glyphSize = Tokens::sizeSymbol * scale, .color = colorSpecFromRole(ColorRole::Label1)}));
  card->addChild(std::move(quiet));
  auto area = std::make_unique<InputArea>();
  area->setParticipatesInLayout(false);
  area->setCursorShape(CursorShape::Pointer);
  area->setAcceptedButtons(InputArea::buttonMask(BTN_LEFT) | InputArea::buttonMask(BTN_RIGHT));
  entry.area = area.get();
  Flex* clearPtr = entry.clear;
  Flex* expandPtr = entry.expand;
  Flex* quietPtr = entry.quiet;
  Label* agePtr = entry.age;
  const auto show = [clearPtr, expandPtr, quietPtr, agePtr, gap = Tokens::spaceP4 * scale, state = entry.hover](bool hover) {
    state->hovered = hover;
    clearPtr->setVisible(hover);
    expandPtr->setVisible(hover && state->expandable);
    quietPtr->setVisible(hover);
    quietPtr->setPosition((expandPtr->visible() ? expandPtr : clearPtr)->x() - gap - quietPtr->width(), clearPtr->y());
    agePtr->setOpacity(hover ? 0.0F : 1.0F);
    PanelManager::instance().requestRedraw();
  };
  area->setOnEnter([show](const InputArea::PointerData&) { show(true); });
  area->setOnLeave([show] { show(false); });
  area->setOnClick([this, areaPtr = entry.area, clearPtr, expandPtr, quietPtr, actions = std::move(actions), id = n.id](const InputArea::PointerData& p) {
    if (p.button == BTN_RIGHT) {
      openQuietMenu(id, *quietPtr);
      return;
    }
    const auto on = [&p, areaPtr](const Node* node) {
      if (node == nullptr || !node->visible()) {
        return false;
      }
      float ax = 0.0F;
      float ay = 0.0F;
      float nx = 0.0F;
      float ny = 0.0F;
      Node::absolutePosition(areaPtr, ax, ay);
      Node::absolutePosition(node, nx, ny);
      const float x = ax + p.localX - nx;
      const float y = ay + p.localY - ny;
      return x >= 0.0F && x <= node->width() && y >= 0.0F && y <= node->height();
    };
    if (on(clearPtr)) {
      clearItems({id});
    } else if (on(expandPtr)) {
      toggleExpanded(id);
    } else if (on(quietPtr)) {
      openQuietMenu(id, *quietPtr);
    } else {
      for (const auto& [button, key] : actions) {
        if (on(button)) {
          if (key == "inline-reply") {
            openReply(id);
          } else if (key == kCopyCodeAction) {
            copyCode(id);
          } else {
            activate(id, key);
          }
          return;
        }
      }
      activate(id, "default");
    }
  });
  // A card with its reply field open keeps the area under the field, so the field and its send button take clicks.
  if (replying) {
    card->insertChildAt(0, std::move(area));
  } else {
    card->addChild(std::move(area));
  }
  entry.id = n.id;
  entry.node = card.get();
  m_cards.push_back(entry);
  return card;
}

void NotificationCenterPanel::addHeading(Flex& list, std::string text) {
  const float scale = contentScale();
  auto label = ui::label({.text = std::move(text), .fontSize = Tokens::typeFootnote.size * scale,
                          .fontWeight = static_cast<FontWeight>(Tokens::typeHeadline.weight),
                          .color = colorSpecFromRole(ColorRole::Label2)});
  m_moving.push_back({.key = "h:" + std::string(label->text()), .from = {}, .node = label.get()});
  auto row = ui::row({.align = FlexAlign::Center, .fillWidth = true}, std::move(label));
  row->setPadding(Tokens::spaceP4 * scale, Tokens::spaceP4 * scale, 0.0F, Tokens::spaceP4 * scale);
  list.addChild(std::move(row));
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
  m_moving.push_back({.key = "focus", .from = {}, .node = card.get()});
  list.addChild(std::move(card));
}

void NotificationCenterPanel::clearItems(std::vector<std::uint32_t> ids) {
  commitClear();
  // The keys go on from the card that takes the cleared one's place.
  if (const auto at = std::ranges::find(m_cards, m_selected, &Card::id); at != m_cards.end() && std::ranges::contains(ids, m_selected)) {
    const auto left = [&ids](const Card& card) { return !std::ranges::contains(ids, card.id); };
    auto next = std::find_if(at, m_cards.end(), left);
    if (next == m_cards.end()) {
      const auto before = std::find_if(std::make_reverse_iterator(at), m_cards.rend(), left);
      m_selected = before != m_cards.rend() ? before->id : 0;
    } else {
      m_selected = next->id;
    }
  }
  captureReflow();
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
  captureReflow();
  m_hidden.clear();
  requestRebuild();
}

void NotificationCenterPanel::select(std::uint32_t id) {
  m_selected = id;
  m_revealSelected = id != 0;
  styleSelected();
  PanelManager::instance().requestLayout();
}

void NotificationCenterPanel::styleSelected() {
  for (const Card& card : m_cards) {
    const bool on = card.id == m_selected;
    card.node->setBorder(on ? focusRingColorSpec() : colorSpecFromRole(ColorRole::GlassCardEdge),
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
  if (m_cards.empty() || modifiers != 0) {
    return false;
  }
  const auto at = std::ranges::find(m_cards, m_selected, &Card::id);
  if (sym == XKB_KEY_Down || sym == XKB_KEY_Up) {
    if (at == m_cards.end()) {
      select(sym == XKB_KEY_Down ? m_cards.front().id : m_cards.back().id);
    } else if (sym == XKB_KEY_Down && std::next(at) != m_cards.end()) {
      select(std::next(at)->id);
    } else if (sym == XKB_KEY_Up && at != m_cards.begin()) {
      select(std::prev(at)->id);
    }
    return true;
  }
  if (at == m_cards.end()) {
    return false;
  }
  const std::string group = at->group;
  const bool stacked = std::ranges::any_of(m_moving, [key = "f:" + group](const Moving& m) { return m.key == key; });
  switch (sym) {
  case XKB_KEY_Return:
  case XKB_KEY_KP_Enter:
    activate(m_selected, "default");
    return true;
  case XKB_KEY_Delete:
  case XKB_KEY_BackSpace:
    clearItems({m_selected});
    return true;
  case XKB_KEY_Right:
    if (stacked && !m_openGroups.contains(group)) {
      captureReflow();
      m_openGroups.insert(group);
      requestRebuild();
    } else if (!at->expanded && at->hover->expandable) {
      toggleExpanded(m_selected);
    }
    return true;
  case XKB_KEY_Left:
    if (at->expanded) {
      toggleExpanded(m_selected);
    } else if (stacked && m_openGroups.contains(group)) {
      const auto front = std::ranges::find(m_cards, group, &Card::group);
      m_selected = front->id;
      collapseGroup(group);
    }
    return true;
  default:
    return false;
  }
}

void NotificationCenterPanel::openReply(std::uint32_t id) {
  m_replyId = id;
  m_replyDraft.clear();
  m_focusReply = true;
  requestRebuild();
}

void NotificationCenterPanel::closeReply() {
  m_replyId = 0;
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
    requestRebuild();
  }
}

void NotificationCenterPanel::activate(std::uint32_t id, const std::string& action) {
  if (m_notifications == nullptr || !m_notifications->canInvokeActions(id)) {
    return;
  }
  const std::string token = m_platform != nullptr ? m_platform->requestActivationToken(m_platform->lastPointerSurface()) : std::string{};
  (void)m_notifications->invokeAction(id, action, token, true);
  PanelManager::instance().closePanel();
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
    rebuild();
    PanelManager::instance().requestLayout();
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
  m_column->setSize(width, height);
  m_column->layout(renderer);

  for (const Card& card : m_cards) {
    card.area->setPosition(0.0F, 0.0F);
    card.area->setSize(card.node->width(), card.node->height());
    const float inset = Tokens::spaceP8 * scale;
    for (Flex* mark : {card.clear, card.expand, card.quiet}) {
      mark->layout(renderer); // out of the card's flow, so nothing else centres its symbol
    }
    card.clear->setPosition(card.node->width() - inset - card.clear->width(), inset);
    card.expand->setPosition(card.clear->x() - Tokens::spaceP4 * scale - card.expand->width(), inset);
    // Whether the text was cut is known only after this layout.
    card.hover->expandable = card.expanded || card.title->ellipsized() || (card.body != nullptr && card.body->ellipsized());
    card.expand->setVisible(card.hover->hovered && card.hover->expandable);
    card.quiet->setPosition(
        (card.expand->visible() ? card.expand : card.clear)->x() - Tokens::spaceP4 * scale - card.quiet->width(), inset
    );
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
  if (const auto at = std::ranges::find(m_cards, m_selected, &Card::id); std::exchange(m_revealSelected, false) && at != m_cards.end()) {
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
  if (!m_dirty && !m_reflowFrom.empty()) {
    playReflow();
  }
}
