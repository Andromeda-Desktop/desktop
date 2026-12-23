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
#include "render/scene/hover_tracker.h"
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
#include "ui/controls/scroll_view.h"
#include "ui/hover_fade.h"
#include "ui/style.h"

#include <linux/input-event-codes.h>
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

  // What a mute of this notification's app would hold.
  AppMute muteOf(const Notification& n) {
    return {.app = AppMutes::identity(n.desktopEntry.value_or(""), n.appName), .name = notificationDisplayAppName(n), .untilEpochSec = {}};
  }

  // A round mark over a card's corner; the card places it and shows it while the pointer is on the card.
  std::unique_ptr<Button> markButton(std::string_view glyph, float scale, std::function<void()> onClick) {
    const auto state = [](ColorRole fill) {
      return Button::ButtonStateColors{colorSpecFromRole(fill), clearColorSpec(), colorSpecFromRole(ColorRole::Label1)};
    };
    return ui::button({
        .glyph = std::string(glyph),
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
  m_eventToken = m_notifications->addEventCallback([this](const Notification& /*n*/, NotificationEvent event) {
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
  m_reflow.clear();
  m_icons.clear();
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
  auto clearAll = pill(i18n::tr("control-center.detail.notifications.clear-all"), scale, [this] {
    m_notifications->clearHistory();
    requestRebuild();
  });
  m_clearAll = clearAll.get();
  head->addChild(std::move(clearAll));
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
        "{}:{}:{};", entry.notification.id, nc::ageText(entry.notification), entry.notification.imageData.has_value()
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
  m_peeks.clear();
  m_icons.clear();
  m_reflow.take(*m_scroll, *m_list);
  const float scale = contentScale();
  std::vector<nc::Group> groups =
      m_notifications != nullptr ? nc::buildGroups(m_notifications->history(), m_openGroups, m_replyId) : std::vector<nc::Group>{};
  m_key = contentKey();
  m_clearAll->setVisible(!groups.empty());
  m_clearAll->setParticipatesInLayout(!groups.empty());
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
    for (const nc::Group& group : groups) {
      addGroup(*m_list, group);
    }
  }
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
    footer->addChild(plainPill(i18n::tr("control-center.detail.notifications.clear"), scale, [this, ids] {
      for (const std::uint32_t id : ids) {
        m_notifications->removeHistoryEntry(id);
      }
      requestRebuild();
    }));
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
  if (n.imageData.has_value()) {
    slot.raw = std::make_shared<const NotificationImageData>(*n.imageData);
  }
  slot.icon = n.icon.value_or("");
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
      ui::label({.out = &entry.marks->age,.text = nc::ageText(n), .fontSize = small, .color = colorSpecFromRole(ColorRole::Label2)})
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
  // Up to three named actions as pills under the text; "default" is the card click. A one-time code in the text adds
  // a Copy pill in front, which works after the app has gone too. An open reply field replaces the pills.
  const std::optional<VerificationCode> code = m_clipboard != nullptr ? notificationVerificationCode(n) : std::nullopt;
  const bool appActions = m_notifications != nullptr && m_notifications->canInvokeActions(n.id);
  if (appActions || code.has_value()) {
    auto named = appActions ? namedActions(n, code.has_value() ? 2 : 3) : std::vector<std::pair<std::string, std::string>>{};
    if (code.has_value()) {
      named.insert(named.begin(), {std::string(kCopyCodeAction),
                                   m_copiedId == n.id ? i18n::tr("notifications.copy-code.copied")
                                                      : i18n::tr("notifications.copy-code.button", "code", code->code)});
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
      activate(id, "default");
    }
  });
  area->addChild(std::move(content));
  card->addChild(std::move(area));

  // The clear mark replaces the age while the pointer is on the card (proto .o-x).
  auto clear = markButton("x", scale, [this, id = n.id] {
    m_notifications->removeHistoryEntry(id);
    requestRebuild();
  });
  entry.marks->clear = clear.get();
  card->addChild(std::move(clear));
  // The chevron mark beside it shows while the text is cut or the card is expanded (doLayout knows which).
  auto expand = markButton(entry.expanded ? "chevron-up" : "chevron-down", scale, [this, id = n.id] { toggleExpanded(id); });
  entry.marks->expand = expand.get();
  card->addChild(std::move(expand));
  auto quiet = markButton("bell-off", scale, [this, id = n.id, marks = std::weak_ptr(entry.marks)] {
    if (const auto held = marks.lock()) {
      openQuietMenu(id, *held->quiet);
    }
  });
  quiet->setTooltip(i18n::tr("notifications.quiet.title", "app", muteOf(n).name));
  entry.marks->quiet = quiet.get();
  card->addChild(std::move(quiet));
  entry.hover = card->setOnHoverFade([marks = entry.marks](float shown) {
    marks->shown = shown;
    marks->apply();
    PanelManager::instance().requestRedraw();
  });
  entry.node = card.get();
  m_cards.push_back(entry);
  return card;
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
    const float inset = Tokens::spaceP8 * scale;
    marks.clear->setPosition(card.node->width() - inset - marks.clear->width(), inset);
    marks.expand->setPosition(marks.clear->x() - Tokens::spaceP4 * scale - marks.expand->width(), inset);
    // Whether the text was cut is known only after this layout.
    marks.expandable = card.expanded || card.title->ellipsized() || (card.body != nullptr && card.body->ellipsized());
    marks.quiet->setPosition(
        (marks.expandable ? marks.expand : marks.clear)->x() - Tokens::spaceP4 * scale - marks.quiet->width(), inset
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
  m_reflow.afterLayout(m_animations);
}
