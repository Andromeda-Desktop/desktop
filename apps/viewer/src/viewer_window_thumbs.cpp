#include "viewer_window.h"

#include "app/app_loop.h"
#include "app/app_window.h"
#include "i18n/i18n.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/flex.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/controls/scroll_view.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <cmath>
#include <linux/input-event-codes.h>

// The small pages of the sidebar. A press goes to one, as it always did; they are also where pages are put in order:
// carried to another place, turned, doubled or taken out, without leaving the page that is read.
namespace viewer {

  namespace {
    constexpr float kDragFrom = 6.0F;  // logical px a press travels before it carries the page
  } // namespace

  PagesView& ViewerWindow::pagesFor(const std::set<std::size_t>& pages) {
    if (!m_pagesView) {
      enterPages();
    }
    m_pagesView->start(m_model.pageCount(), currentPage());
    m_pagesView->choose({pages.begin(), pages.end()});
    return *m_pagesView;
  }

  void ViewerWindow::chooseThumbs(std::set<std::size_t> pages) {
    m_thumbChosen = std::move(pages);
    for (std::size_t i = 0; i < m_thumbMarks.size(); ++i) {
      if (m_thumbMarks[i] != nullptr) {
        m_thumbMarks[i]->setVisible(m_thumbChosen.contains(i));
      }
    }
    m_window.invalidate();
  }

  std::unique_ptr<Node> ViewerWindow::buildThumbChoice(std::size_t page, float width, float height) {
    m_thumbMarks.resize(m_thumbs.size());
    auto mark = ui::box({.fill = colorSpecFromRole(ColorRole::Accent), .width = width, .height = height, .opacity = 0.3F,
                         .visible = m_thumbChosen.contains(page), .participatesInLayout = false});
    m_thumbMarks[page] = mark.get();
    return mark;
  }

  void ViewerWindow::thumbPress(std::size_t page, const InputArea::PointerData& d) {
    if (d.button == BTN_RIGHT) {
      if (d.pressed) {
        if (!m_thumbChosen.contains(page)) {
          chooseThumbs({page});
          m_thumbAnchor = page;
        }
        pagesFor(m_thumbChosen).menu(d.sceneX, d.sceneY, false);
      }
      return;
    }
    if (d.pressed) {
      const std::uint32_t mods = m_loop.wayland().keyboardModifiers();
      const bool some = (mods & (KeyMod::Ctrl | KeyMod::Shift)) != 0U;
      if ((mods & KeyMod::Shift) != 0U) {
        const std::size_t from = m_thumbChosen.empty() ? currentPage() : m_thumbAnchor;
        std::set<std::size_t> range;
        for (std::size_t i = std::min(from, page); i <= std::max(from, page); ++i) {
          range.insert(i);
        }
        m_thumbAnchor = from;
        chooseThumbs(std::move(range));
      } else if (some) {
        std::set<std::size_t> now = m_thumbChosen;
        if (!now.insert(page).second) {
          now.erase(page);
        }
        m_thumbAnchor = page;
        chooseThumbs(std::move(now));
      }
      m_thumbDrag = ThumbDrag{.page = page, .x = d.sceneX, .y = d.sceneY, .plain = !some};
      return;
    }
    if (!m_thumbDrag) {
      return;
    }
    const ThumbDrag was = *m_thumbDrag;
    const auto gap = was.moves ? thumbGap(d.sceneX, d.sceneY) : std::nullopt;
    endThumbDrag();
    if (was.moves) {
      if (gap) {
        pagesFor(m_thumbChosen).move(*gap);
      }
      return;
    }
    if (!was.plain) {
      return;
    }
    chooseThumbs({});
    m_thumbAnchor = page;
    if (flows()) {
      goToPage(page);
    } else if (m_scroll != nullptr) {
      m_scroll->glideTo(m_model.pageBox(page).y0);
      onScroll();
    }
    m_window.sidebarChosen();
  }

  void ViewerWindow::thumbMotion(const InputArea::PointerData& d) {
    if (!m_thumbDrag) {
      return;
    }
    const float s = m_window.uiScale();
    if (!m_thumbDrag->moves) {
      if (std::hypot(d.sceneX - m_thumbDrag->x, d.sceneY - m_thumbDrag->y) < kDragFrom * s || m_thumbs.size() < 2) {
        return;
      }
      m_thumbDrag->moves = true;
      const std::size_t page = m_thumbDrag->page;
      if (!m_thumbChosen.contains(page)) {
        chooseThumbs({page});
        m_thumbAnchor = page;
      }
      const Node& thumb = *m_thumbFrames[page]->parent();
      const float w = thumb.width() * 0.8F;
      const float h = thumb.height() * 0.8F;
      std::unique_ptr<Node> ghost;
      m_window.updateInPlace([&](Renderer& renderer) {
        ghost = ui::node({.width = w, .height = h, .opacity = 0.95F, .participatesInLayout = false, .hitTestVisible = false});
        auto shadow = ui::box({.fill = colorSpecFromRole(ColorRole::Shadow, isResolvedLightTheme() ? Tokens::elevationE3.keyLight : Tokens::elevationE3.keyDark),
                               .participatesInLayout = false});
        shadow->setShadow(Tokens::elevationE3.keyBlur * s, Tokens::elevationE3.keyY * s);
        shadow->setFrameSize(w, h);
        shadow->setPosition(0.0F, Tokens::elevationE3.keyY * s);
        ghost->addChild(std::move(shadow));
        ghost->addChild(ui::box({.fill = paperSpec(m_paper), .width = w, .height = h, .participatesInLayout = false}));
        auto image = ui::image({.fit = ImageFit::Contain, .width = w, .height = h, .participatesInLayout = false});
        Image* picture = image.get();
        ghost->addChild(std::move(image));
        dressImage(renderer, picture, page, m_thumbs[page], m_thumbs[page]);
        if (m_thumbChosen.size() > 1) {
          const float high = Tokens::sizeControlS * s;
          auto badge = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .paddingH = Tokens::spaceP8 * s,
                                .fill = colorSpecFromRole(ColorRole::Accent), .radius = high / 2.0F, .minWidth = high, .height = high},
                               ui::label({.text = std::to_string(m_thumbChosen.size()), .fontSize = Tokens::typeFootnote.size * s,
                                          .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(ColorRole::OnAccent), .maxLines = 1}));
          badge->setParticipatesInLayout(false);
          badge->layout(renderer);
          badge->setPosition(w - badge->width() / 2.0F, -high / 2.0F);
          ghost->addChild(std::move(badge));
        }
      });
      m_window.setDragGhost(std::move(ghost));
    }
    m_window.moveDragGhost(d.sceneX + Tokens::spaceP8 * s, d.sceneY + Tokens::spaceP8 * s);
    (void)thumbGap(d.sceneX, d.sceneY);
  }

  // The gap nearest to the point, with the line in it; none outside of the list.
  std::optional<std::size_t> ViewerWindow::thumbGap(float sceneX, float sceneY) {
    if (m_thumbScroll == nullptr || m_thumbLine == nullptr || m_thumbFrames.empty()) {
      return std::nullopt;
    }
    float x = 0.0F;
    float y = 0.0F;
    if (!Node::mapFromScene(m_thumbScroll, sceneX, sceneY, x, y) || x < 0.0F || x > m_thumbScroll->width() || y < 0.0F || y > m_thumbScroll->height()) {
      m_thumbLine->setVisible(false);
      m_window.invalidate();
      return std::nullopt;
    }
    m_thumbScroll->dragHover(m_thumbEdge, sceneX, sceneY);
    Node::mapFromScene(m_thumbScroll->content(), sceneX, sceneY, x, y);
    std::size_t gap = 0;
    while (gap < m_thumbFrames.size() && m_thumbFrames[gap] != nullptr) {
      const Node& thumb = *m_thumbFrames[gap]->parent();
      if (y < thumb.y() + thumb.height() / 2.0F) {
        break;
      }
      ++gap;
    }
    const Node& beside = *m_thumbFrames[std::min(gap, m_thumbFrames.size() - 1)]->parent();
    const float half = (Style::spaceMd * m_window.uiScale() + m_thumbLine->height()) / 2.0F;
    m_thumbLine->setPosition(beside.x(), gap < m_thumbFrames.size() ? beside.y() - half : beside.y() + beside.height() + half - m_thumbLine->height());
    m_thumbLine->setVisible(true);
    m_window.invalidate();
    return gap;
  }

  void ViewerWindow::endThumbDrag() {
    m_thumbEdge.reset();
    if (const auto was = std::exchange(m_thumbDrag, std::nullopt); was && was->moves) {
      m_window.clearDragGhost();
      if (m_thumbLine != nullptr) {
        m_thumbLine->setVisible(false);
      }
      m_window.invalidate();
    }
  }

} // namespace viewer
