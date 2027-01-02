#include "viewer_window.h"

#include "app/app_window.h"
#include "core/deferred_call.h"
#include "i18n/i18n.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/flex.h"
#include "ui/palette.h"

#include <algorithm>
#include <cmath>
#include <xkbcommon/xkbcommon-keysyms.h>

// Hide in the window: a press or a drag on a page picks what goes.
namespace viewer {

  namespace {
    constexpr float kSlip = 2.0F;     // points a press may move and still be a click
    constexpr float kLeastPart = 4.0F; // points: a smaller one was a slip

    bool holds(const RectF& r, float x, float y) {
      return x > r.x0 - kSlip && x < r.x1 + kSlip && y > r.y0 - kSlip && y < r.y1 + kSlip;
    }
  } // namespace

  bool ViewerWindow::HideDrag::still() const { return std::abs(x1 - x0) <= kSlip && std::abs(y1 - y0) <= kSlip; }

  void ViewerWindow::enterHide() {
    m_hideView = std::make_unique<HideView>(HideView::Host{
        .loop = &m_loop, .window = &m_window, .helper = [this] { return m_helper.get(); }, .pages = [this] { return m_model.pageCount(); },
        .shown = [this](std::size_t page, const RectF& area) { return fromFile(page, area); }, .marks = [this] {
          if (hiding()) {
            refreshMarks();
          }
        },
        .list = [this] { toggleHidePanel(); }, .bars = [this] { refreshBars(); },
        .sidebar = [this] {
          if (hiding()) {
            refreshHideList();
          }
        },
        .reveal = [this](std::size_t page, const RectF& area) { reveal(page, area); },
        .toast =
            [this](std::string text, std::string action, std::function<void()> run) {
              if (m_toast) {
                m_toast(std::move(text), std::move(action), std::move(run));
              }
            },
        .document = [this](std::function<void(std::shared_ptr<preview::SharedFd>)> ready) { openCopy(std::move(ready)); },
        .chooser = [this] { return m_chooser ? m_chooser() : nullptr; },
        .open = [this](const std::filesystem::path& path) {
          if (m_openBeside) {
            m_openBeside(path);
          }
        },
        .path = m_path});
  }

  void ViewerWindow::hideForGood() {
    if (hiding()) {
      m_hideView->hideForGood();
    } else if (m_mode == Mode::Pdf) {
      hide(); // to pick what goes
    }
  }

  void ViewerWindow::refreshHideList() {
    if (m_hideSide == nullptr || std::exchange(m_hideDue, true)) {
      return;
    }
    DeferredCall::callLaterIfAlive(m_alive, [this] {
      m_hideDue = false;
      if (m_hideSide == nullptr || !hiding()) {
        return;
      }
      m_window.updateInPlace([this](Renderer&) {
        std::vector<std::unique_ptr<Node>> old;
        while (!m_hideSide->children().empty()) {
          old.push_back(m_hideSide->removeChild(m_hideSide->children().back().get()));
        }
        m_window.input().forgetDetached();
        auto list = m_hideView->buildSidebar(m_hideSide->width());
        m_hideSide->addChild(std::move(list));
      });
      m_window.input().syncPointerHover();
    });
  }

  // Beside the pages where there is room for both, else over them, and only when it is asked for.
  float ViewerWindow::besideWidth(float area) const {
    const float s = m_window.uiScale();
    return hiding() && m_hideShown && area >= kHideBeside * s ? kHidePanel * s : 0.0F;
  }

  void ViewerWindow::toggleHidePanel() {
    m_hideShown = !m_hideShown;
    rebuild(kPages);
  }

  // What goes: words that are typed, what the file has of numbers and addresses, and what is inside it but on no page.
  std::unique_ptr<Node> ViewerWindow::buildHidePanel(float width, float height) {
    const float s = m_window.uiScale();
    const float pad = Tokens::spaceP12 * s;
    const float inner = width - 2.0F * pad;
    auto panel = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s, .width = width, .height = height});
    panel->setPadding(Tokens::spaceP8 * s, pad, pad, pad);
    panel->addChild(ui::searchCapsule({
        .out = &m_hideInput, .placeholder = i18n::tr("viewer.hide.type"), .height = Tokens::sizeControlL, .scale = s,
        .onChange = [this](const std::string& text) { m_hideView->type(text); },
        .onSubmit = [this](const std::string& text) {
          m_hideView->take(text);
          m_hideInput->setValue("");
        },
        .onKeyEvent = [this](std::uint32_t sym, std::uint32_t) {
          if (sym != XKB_KEY_Escape || m_hideInput->value().empty()) {
            return false;
          }
          m_hideInput->setValue("");
          m_hideView->type({});
          return true;
        }}));
    m_hideInput->inputArea()->setTabFocusKey("hide");
    auto side = ui::column({.out = &m_hideSide, .align = FlexAlign::Stretch, .width = inner, .flexGrow = 1.0F});
    side->addChild(m_hideView->buildSidebar(inner));
    panel->addChild(std::move(side));
    return panel;
  }

  void ViewerWindow::addHidePanel(Renderer& renderer) {
    if (!hiding() || !m_hideShown || besideWidth(m_areaWidth) > 0.0F) {
      return;
    }
    const float s = m_window.uiScale();
    const float edge = Tokens::spaceP12 * s;
    const float width = std::min(kHidePanel * s, m_areaWidth - 2.0F * edge);
    const float height = std::max(160.0F * s, m_areaHeight - barSpace(true) - 2.0F * edge);
    const float radius = Style::scaledRadius(Tokens::radiusR12, s);
    auto card = ui::node({.width = width, .height = height, .zIndex = 21, .participatesInLayout = false});
    auto shadow = ui::box({.fill = colorSpecFromRole(ColorRole::Shadow, isResolvedLightTheme() ? Tokens::elevationE3.keyLight : Tokens::elevationE3.keyDark),
                           .radius = radius, .participatesInLayout = false});
    shadow->setShadow(Tokens::elevationE3.keyBlur * s, Tokens::elevationE3.keyY * s);
    shadow->setFrameSize(width, height);
    shadow->setPosition(0.0F, Tokens::elevationE3.keyY * s);
    card->addChild(std::move(shadow));
    card->addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Popover), .radius = radius, .width = width, .height = height}));
    auto panel = buildHidePanel(width, height);
    panel->layout(renderer);
    card->addChild(std::move(panel));
    card->setPosition(m_areaWidth - edge - width, edge);
    m_root->addChild(std::move(card));
  }

  void ViewerWindow::hidePress(std::size_t page, float x, float y, bool pressed) {
    if (pressed) {
      m_hideDrag = HideDrag{.page = page, .x0 = x, .y0 = y, .x1 = x, .y1 = y};
      beginSelect(page, x, y);
      m_selection->unit = preview::kSelectWord;
      requestSelect();
      hideSettle();
      return;
    }
    m_selecting = false;
    if (!m_hideDrag) {
      return;
    }
    m_hideDrag->x1 = x;
    m_hideDrag->y1 = y;
    m_hideDrag->over = true;
    const annot::Point at = toFile(page, annot::Point{m_hideDrag->x0, m_hideDrag->y0});
    if (m_hideDrag->still() && (m_tool == Tool::Link ? changeLink(page, x, y) : m_hideView->press(page, at.x, at.y))) {
      m_hideDrag.reset();
      clearSelection();
      return;
    }
    if (m_hideDrag->kind != HideDrag::Kind::Part) {
      updateSelect(x, y);
    }
    hideSettle();
  }

  void ViewerWindow::hideMotion(float x, float y) {
    if (!m_hideDrag || m_hideDrag->over) {
      return;
    }
    m_hideDrag->x1 = x;
    m_hideDrag->y1 = y;
    if (m_hideDrag->kind == HideDrag::Kind::Part) {
      fillMarks(m_hideDrag->page);
      m_window.invalidate();
    } else {
      updateSelect(x, y);
      hideSettle();
    }
  }

  std::vector<RectF> ViewerWindow::selectedAreas() const {
    std::vector<RectF> rects;
    if (m_selection) {
      rects = m_selection->rects;
      if (m_selection->words) {
        for (const picture_text::Quad& quad : m_selection->quads) {
          RectF r{1e9F, 1e9F, -1e9F, -1e9F};
          for (const auto& p : quad) {
            r = {std::min(r.x0, p.x), std::min(r.y0, p.y), std::max(r.x1, p.x), std::max(r.y1, p.y)};
          }
          rects.push_back(r);
        }
      }
    }
    return rects;
  }

  // The first answer tells whether the press was on words; what the last one says goes once the button is up.
  void ViewerWindow::hideSettle() {
    if (!m_hideDrag || m_selectPending) {
      return;
    }
    HideDrag& drag = *m_hideDrag;
    std::vector<RectF> rects = selectedAreas();
    if (drag.kind == HideDrag::Kind::Unknown) {
      const bool on = std::ranges::any_of(rects, [&](const RectF& r) { return holds(r, drag.x0, drag.y0); });
      drag.kind = on ? HideDrag::Kind::Words : HideDrag::Kind::Part;
      if (!on) {
        clearSelection();
      }
    }
    if (!drag.over) {
      return;
    }
    const HideDrag done = *std::exchange(m_hideDrag, std::nullopt);
    if (done.kind == HideDrag::Kind::Part) {
      const RectF part{std::min(done.x0, done.x1), std::min(done.y0, done.y1), std::max(done.x0, done.x1), std::max(done.y0, done.y1)};
      if (part.x1 - part.x0 > kLeastPart && part.y1 - part.y0 > kLeastPart) {
        if (m_tool == Tool::Link) {
          linkPart(done.page, {part}, {});
        } else {
          m_hideView->addPart(done.page, toFile(done.page, part));
        }
      } else {
        fillMarks(done.page);
      }
    } else if (m_selection) {
      const std::string text = m_selection->text;
      const bool scanned = m_selection->words.has_value();
      clearSelection();
      if (m_tool == Tool::Link) {
        linkPart(done.page, std::move(rects), text);
        return;
      }
      for (RectF& r : rects) {
        r = toFile(done.page, r);
      }
      if (scanned) { // the words of a picture are pixels
        for (const RectF& r : rects) {
          m_hideView->addPart(done.page, r);
        }
      } else {
        m_hideView->addWords(done.page, std::move(rects), text);
      }
    }
  }

  void ViewerWindow::drawHide(Node& layer, std::size_t page) {
    const float zoom = m_model.zoom();
    const bool links = !hiding();
    if (links) {
      drawLinks(layer, page);
    } else {
      m_hideView->draw(layer, page, zoom, inkSpec(m_paper));
    }
    if (m_hideDrag && m_hideDrag->page == page && m_hideDrag->kind == HideDrag::Kind::Part) {
      const float s = m_window.uiScale();
      const float x = std::min(m_hideDrag->x0, m_hideDrag->x1) * zoom;
      const float y = std::min(m_hideDrag->y0, m_hideDrag->y1) * zoom;
      auto box = ui::box({.fill = links ? colorSpecFromRole(ColorRole::Accent) : inkSpec(m_paper), .radius = 2.0F * s, .width = std::abs(m_hideDrag->x1 - m_hideDrag->x0) * zoom,
                          .height = std::abs(m_hideDrag->y1 - m_hideDrag->y0) * zoom, .opacity = links ? 0.25F : 0.6F, .participatesInLayout = false});
      box->setPosition(x, y);
      layer.addChild(std::move(box));
    }
  }

} // namespace viewer
