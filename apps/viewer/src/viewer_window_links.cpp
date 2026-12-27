#include "viewer_window.h"

#include "app/app_window.h"
#include "chapters_view.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "core/text_clipboard.h"
#include "i18n/i18n.h"
#include "render/core/color.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/input.h"
#include "ui/controls/scroll_view.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <glib.h>
#include <xkbcommon/xkbcommon-keysyms.h>

// Links in the window: made on the selected words or with their tool, pointed somewhere else and taken away.
namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");
    constexpr float kPanelWidth = 320.0F;
    constexpr std::size_t kMostOffers = 5;
    const float& row() { return Tokens::sizeControlM; }
    enum : std::int32_t { kOpen = 500, kCopyAddress, kChange, kRemove };

    const char* glyphOf(const links::Offer& offer) {
      if (std::holds_alternative<LinkGoal::Place>(offer.goal.to)) {
        return offer.chapter.empty() ? "file-text" : "bookmark";
      }
      return std::get<std::string>(offer.goal.to).starts_with("mailto:") ? "mail" : "world";
    }

    // Short enough for a menu, whole letters only.
    std::string shortened(std::string text) {
      constexpr glong kMost = 40;
      if (g_utf8_validate(text.data(), static_cast<gssize>(text.size()), nullptr) != 0 && g_utf8_strlen(text.c_str(), -1) > kMost) {
        text.erase(static_cast<std::size_t>(g_utf8_offset_to_pointer(text.c_str(), kMost) - text.c_str()));
        text += "…";
      }
      return text;
    }
  } // namespace

  void ViewerWindow::askLinks(std::size_t page) {
    if (page >= m_links.size()) {
      return;
    }
    m_links[page].state = PageLinks::State::Unasked;
    const float top = m_scroll != nullptr ? m_scroll->scrollOffset() : m_scrollOffset;
    const auto [first, last] = m_model.visiblePages(top, top + (m_scroll != nullptr ? m_scroll->height() : m_areaHeight));
    if (page >= first && page <= last) {
      requestLinks(page); // the others when they come into view
    }
  }

  void ViewerWindow::drawLinks(Node& layer, std::size_t page) {
    const float zoom = m_model.zoom();
    const float s = m_window.uiScale();
    const auto area = [&](const RectF& r, float opacity, float border) {
      auto box = ui::box({.fill = colorSpecFromRole(ColorRole::Accent, opacity), .border = colorSpecFromRole(ColorRole::Accent), .borderWidth = border * s,
                          .radius = 2.0F * s, .width = (r.x1 - r.x0) * zoom, .height = (r.y1 - r.y0) * zoom, .participatesInLayout = false});
      box->setPosition(r.x0 * zoom, r.y0 * zoom);
      layer.addChild(std::move(box));
    };
    if (m_tool == Tool::Link && page < m_links.size()) {
      for (const PageLink& link : m_links[page].links) {
        area(link.area, 0.08F, 1.0F);
      }
    }
    if (m_linking && m_linking->page == page && !m_selection) { // selected words show it themselves
      for (const RectF& r : m_linking->areas) {
        area(r, 0.3F, 0.0F);
      }
    }
  }

  void ViewerWindow::addLink() {
    if (m_mode != Mode::Pdf) {
      return;
    }
    if (auto areas = selectedAreas(); !areas.empty()) {
      linkPart(m_selection->page, std::move(areas), m_selection->text);
    } else {
      setTool(Tool::Link);
    }
  }

  void ViewerWindow::back() {
    if (m_cameFrom.empty() || m_mode != Mode::Pdf) {
      return;
    }
    const auto [page, down] = m_cameFrom.back();
    m_cameFrom.pop_back();
    goTo(Chapter{.page = page, .down = down < 1e6F ? down : -1.0F});
  }

  void ViewerWindow::linkPart(std::size_t page, std::vector<RectF> areas, std::string text) {
    // Words that are an address already lead there: Enter is all it takes.
    std::string typed = links::address(text) ? std::move(text) : std::string{};
    m_linking = Linking{.page = page, .areas = std::move(areas), .text = typed.empty() ? std::move(text) : std::string{}, .typed = std::move(typed)};
    openLinkPanel();
  }

  bool ViewerWindow::changeLink(std::size_t page, float x, float y) {
    const PageLink* link = linkAt(page, x, y);
    if (link == nullptr) {
      return false;
    }
    m_linking = Linking{.page = page, .id = link->id, .areas = {link->area}, .typed = {}};
    if (const auto* address = std::get_if<std::string>(&link->goal.to)) {
      m_linking->typed = links::shown(*address);
    } else {
      const auto& place = std::get<LinkGoal::Place>(link->goal.to);
      m_linking->typed = std::to_string(place.page + 1);
    }
    openLinkPanel();
    return true;
  }

  void ViewerWindow::removeLink(std::uint32_t id) { change({.msg = {.op = preview::op::LinkRemove, .b = id}}); }

  std::string ViewerWindow::goalName(const LinkGoal& goal) const {
    if (const auto* place = std::get_if<LinkGoal::Place>(&goal.to)) {
      return i18n::tr("viewer.links.page", "page", place->page + 1);
    }
    std::string name = links::shown(std::get<std::string>(goal.to));
    if (name.starts_with("https://")) {
      name.erase(0, 8);
    }
    return name;
  }

  std::string ViewerWindow::offerName(const links::Offer& offer) const {
    const auto* place = std::get_if<LinkGoal::Place>(&offer.goal.to);
    return place == nullptr || offer.chapter.empty() ? shortened(goalName(offer.goal))
                                                     : i18n::tr("viewer.links.chapter", "name", shortened(offer.chapter), "page", place->page + 1);
  }

  void ViewerWindow::addLinkEntries(std::vector<ContextMenuControlEntry>& entries, const PageLink& link) const {
    const auto* place = std::get_if<LinkGoal::Place>(&link.goal.to);
    if (place != nullptr) {
      entries.push_back({.id = kOpen, .label = i18n::tr("viewer.links.go", "page", place->page + 1)});
    } else {
      const std::string& address = std::get<std::string>(link.goal.to);
      const bool mail = address.starts_with("mailto:");
      entries.push_back({.id = kOpen, .label = i18n::tr(mail ? "viewer.links.write" : "viewer.links.open", "address", shortened(goalName(link.goal))),
                         .enabled = links::opens(address)});
      entries.push_back({.id = kCopyAddress, .label = i18n::tr(mail ? "viewer.links.copy-mail" : "viewer.links.copy")});
    }
    if (link.id != 0) {
      entries.push_back({.id = kChange, .label = i18n::tr("viewer.links.change")});
      entries.push_back({.id = kRemove, .label = i18n::tr("viewer.links.remove")});
    }
  }

  bool ViewerWindow::pickLinkEntry(std::int32_t id, std::size_t page, const PageLink& link) {
    switch (id) {
    case kOpen: follow(link); return true;
    case kCopyAddress:
      if (TextClipboard* clipboard = Input::textClipboard(); clipboard != nullptr) {
        clipboard->setClipboardText(links::shown(std::get<std::string>(link.goal.to)));
      }
      return true;
    case kChange: (void)changeLink(page, (link.area.x0 + link.area.x1) / 2.0F, (link.area.y0 + link.area.y1) / 2.0F); return true;
    case kRemove: removeLink(link.id); return true;
    default: return false;
    }
  }

  // ---- the panel ----

  float ViewerWindow::linkPanelHeight() const {
    const std::size_t rows = std::max<std::size_t>(m_linking->offers.size(), m_linking->typed.empty() ? 0 : 1) + (m_linking->id != 0 ? 1 : 0);
    return 2.0F * Tokens::spaceP12 + Tokens::sizeControlM + (rows > 0 ? Tokens::spaceP8 + static_cast<float>(rows) * row() : 0.0F)
        + (m_linking->id != 0 ? 2.0F * Tokens::spaceP8 + 1.0F : 0.0F);
  }

  void ViewerWindow::lookUpLink() {
    m_linking->offers = links::offers(m_linking->typed, m_linking->text, m_model.pageCount(), m_chapters ? m_chapters->all() : Chapters{}, kMostOffers);
    // Enter does nothing until it is said where to.
    m_linking->chosen = !m_linking->offers.empty() && m_linking->offers.front().meant ? 0 : m_linking->offers.size();
  }

  void ViewerWindow::openLinkPanel() {
    if (m_linking->areas.empty() || m_linking->page >= m_markLayers.size() || m_markLayers[m_linking->page] == nullptr) {
      m_linking.reset();
      return;
    }
    const std::size_t page = m_linking->page;
    RectF all = m_linking->areas.front();
    for (const RectF& r : m_linking->areas) {
      all = {std::min(all.x0, r.x0), std::min(all.y0, r.y0), std::max(all.x1, r.x1), std::max(all.y1, r.y1)};
    }
    lookUpLink();
    fillMarks(page);
    float x = 0.0F;
    float y = 0.0F;
    Node::absolutePosition(m_markLayers[page], x, y);
    const float zoom = m_model.zoom();
    // Under what it is about, its left edge on theirs.
    m_linking->shown = {.at = {.x = x + all.x0 * zoom, .y = y + all.y0 * zoom, .width = kPanelWidth * m_window.uiScale(), .height = (all.y1 - all.y0) * zoom},
                        .height = linkPanelHeight()};
    m_window.openPopover(m_linking->shown.at, kPanelWidth, linkPanelHeight(), [this](float s) { return buildLinkPanel(s); }, AppPopover::Side::Below,
                         [this, alive = std::weak_ptr<bool>(m_alive), page](bool open) {
                           if (open || alive.expired()) {
                             return;
                           }
                           m_linking.reset();
                           DeferredCall::callLaterIfAlive(m_alive, [this, page] {
                             fillMarks(page);
                             m_window.invalidate();
                           });
                         });
  }

  std::unique_ptr<Node> ViewerWindow::buildLinkPanel(float s) {
    auto panel = ui::column({.align = FlexAlign::Stretch, .padding = Tokens::spaceP12 * s, .fillWidth = true, .fillHeight = true});
    if (!m_linking) {
      return panel;
    }
    const float width = (kPanelWidth - 2.0F * Tokens::spaceP12) * s;
    Input* input = nullptr;
    auto field = ui::input({.out = &input, .value = m_linking->typed, .placeholder = i18n::tr("viewer.links.to"), .fontSize = Tokens::typeBody.size * s,
                            .controlHeight = Tokens::sizeControlM * s, .width = width, .onChange = [this](const std::string& text) { linkTyped(text); },
                            .onSubmit =
                                [this](const std::string&) {
                                  if (m_linking && m_linking->chosen < m_linking->offers.size()) {
                                    linkTo(links::Offer(m_linking->offers[m_linking->chosen]));
                                  }
                                },
                            .onKeyEvent = [this](std::uint32_t sym, std::uint32_t) {
                              if (!m_linking || m_linking->offers.empty() || (sym != XKB_KEY_Down && sym != XKB_KEY_Up)) {
                                return false;
                              }
                              const std::size_t count = m_linking->offers.size();
                              const std::size_t now = m_linking->chosen;
                              m_linking->chosen = sym == XKB_KEY_Down ? (now + 1 < count ? now + 1 : 0) : (now > 0 && now < count ? now : count) - 1;
                              linkTyped(m_linking->typed);
                              return true;
                            }});
    input->inputArea()->setTabFocusKey(AppPopover::kFocusKey);
    m_linking->field = input;
    if (m_linking->caret) {
      input->selectRange(*m_linking->caret, *m_linking->caret);
    } else {
      input->selectAll();
    }
    field->setFrameRadius(Style::scaledRadius(Tokens::radiusR8, s));
    panel->addChild(std::move(field));
    const auto choice = [&](std::string text, const char* glyph, bool on, std::function<void()> run) {
      panel->addChild(ui::button({.text = std::move(text), .glyph = std::string(glyph), .glyphSize = Tokens::sizeSymbolInline * s, .selected = on,
                                  .contentAlign = ButtonContentAlign::Start, .variant = ButtonVariant::Ghost, .maxWidth = width,
                                  .radius = Style::scaledRadius(Tokens::radiusR8, s), .width = width, .height = row() * s,
                                  .onClick = [this, run = std::move(run)] { DeferredCall::callLaterIfAlive(m_alive, run); }}));
    };
    if (!m_linking->offers.empty() || !m_linking->typed.empty()) {
      panel->addChild(ui::node({.height = Tokens::spaceP8 * s}));
    }
    for (std::size_t i = 0; i < m_linking->offers.size(); ++i) {
      const links::Offer& offer = m_linking->offers[i];
      choice(offerName(offer), glyphOf(offer), i == m_linking->chosen, [this, offer] { linkTo(offer); });
    }
    if (m_linking->offers.empty() && !m_linking->typed.empty()) {
      auto line = ui::row({.align = FlexAlign::Center, .height = row() * s});
      line->setPadding(0.0F, Tokens::spaceP8 * s);
      line->addChild(ui::label({.text = i18n::tr("viewer.links.nothing"), .fontSize = Tokens::typeFootnote.size * s,
                                .color = colorSpecFromRole(ColorRole::Label2), .maxWidth = width - Tokens::spaceP16 * s, .maxLines = 1}));
      panel->addChild(std::move(line));
    }
    if (m_linking->id != 0) {
      panel->addChild(ui::node({.height = Tokens::spaceP8 * s}));
      panel->addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Separator), .width = width, .height = s}));
      panel->addChild(ui::node({.height = Tokens::spaceP8 * s}));
      choice(i18n::tr("viewer.links.remove"), "trash", false, [this, id = m_linking->id] {
        m_window.closePopover();
        removeLink(id);
      });
    }
    return panel;
  }

  void ViewerWindow::linkTyped(const std::string& text) {
    if (!m_linking) {
      return;
    }
    if (m_linking->field != nullptr) {
      m_linking->caret = m_linking->field->caret(); // the panel is built again around it
    }
    if (text != m_linking->typed) {
      m_linking->typed = text;
      lookUpLink();
    }
    DeferredCall::callLaterIfAlive(m_alive, [this] {
      if (m_linking && m_linking->shown.height != linkPanelHeight()) {
        m_linking->shown.height = linkPanelHeight();
        m_window.resizePopover(m_linking->shown.at, kPanelWidth, linkPanelHeight());
      } else if (m_linking) {
        m_window.refreshPopover();
      }
    });
  }

  void ViewerWindow::linkTo(const links::Offer& offer) {
    if (!m_linking) {
      return;
    }
    const Linking made = *std::exchange(m_linking, std::nullopt);
    m_window.closePopover();
    std::vector<RectF> areas;
    if (made.id == 0) {
      for (const RectF& r : made.areas) {
        areas.push_back(toFile(made.page, r));
      }
    }
    const LinkGoal& goal = offer.goal;
    const auto* place = std::get_if<LinkGoal::Place>(&goal.to);
    kLog.debug("link on page {}: {} areas", made.page + 1, areas.size());
    const auto says = [this](const char* text, const std::string& to, bool undoes) {
      if (!m_toast) {
        return;
      }
      m_toast(i18n::tr(text, "to", to), undoes ? i18n::tr("viewer.commands.undo") : std::string{},
              undoes ? std::function<void()>([this, alive = std::weak_ptr<bool>(m_alive)] {
                if (!alive.expired()) {
                  undo();
                }
              })
                     : std::function<void()>{});
    };
    clearSelection();
    change({.msg = {.op = preview::op::LinkSet, .a = static_cast<std::uint32_t>(made.page), .b = made.id,
                    .c = place != nullptr ? preview::kLinkPage : preview::kLinkUri, .d = place != nullptr ? static_cast<std::uint32_t>(place->page) : 0},
            .body = links::bytes(areas, goal)},
           [says, name = offerName(offer)](std::uint32_t) { says("viewer.links.made", name, true); }, [says, name = offerName(offer)](std::uint32_t) { says("viewer.links.failed", name, false); });
  }

} // namespace viewer
