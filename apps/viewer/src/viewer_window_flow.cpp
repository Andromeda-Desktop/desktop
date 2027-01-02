#include "viewer_window.h"

#include "app/state_store.h"
#include "core/log.h"
#include "ui/controls/scroll_view.h"

#include <algorithm>
#include <cmath>

// The document as text that fits the window: what it shares with the pages, and going from one to the other.
namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");
    constexpr std::chrono::milliseconds kReads{1500}; // most pages take a tenth of it; past it the empty paper shows that it goes on
    constexpr const char* kSizeKey = "/viewer/text-size";
  } // namespace

  bool ViewerWindow::flows() const { return m_mode == Mode::Pdf && m_flowing && m_flow && wordOf(m_tool) == Word::Read && m_comparison == nullptr; }

  void ViewerWindow::enterFlow() {
    m_flow = std::make_unique<FlowView>(FlowView::Host{
        .window = &m_window,
        .helper = [this] { return m_helper.get(); },
        .pages = [this] { return m_model.pageCount(); },
        .size = [this](std::size_t page) { return m_model.pageSize(page); },
        .shown = [this](std::size_t page, const RectF& area) { return fromFile(page, area); },
        .turned = [this](std::size_t page) { return renderPage(page); },
        .picture = [this](std::size_t page) { return pictureOf(page); },
        .paper = [this] { return paperSpec(m_paper); },
        .ink = [this] { return inkSpec(m_paper); },
        .link =
            [this] {
              // The accent is chosen for the window: on dark paper it is lighter.
              Color link = resolveColorSpec(colorSpecFromRole(ColorRole::Accent));
              if (m_paper == Paper::Dark) {
                for (float* part : {&link.r, &link.g, &link.b}) {
                  *part += 0.45F * (1.0F - *part);
                }
              }
              return link;
            },
        .tints = [this](std::size_t page) { return flowTints(page); },
        .near =
            [this](std::size_t page) {
              requestLinks(page);
              requestMarks(page);
            },
        .isLink = [this](std::size_t page, float x, float y) { return linkAt(page, x, y) != nullptr; },
        .follow =
            [this](std::size_t page, float x, float y) {
              if (const PageLink* link = linkAt(page, x, y)) {
                follow(PageLink(*link));
              }
            },
        .onPage =
            [this](const FlowView::Place& place) {
              setFlowing(false);
              m_restorePage = place.page;
              m_restoreDown = place.area.y0;
            },
        .menu =
            [this](const FlowView::Place& place, float x, float y) {
              const RectF at = fromFile(place.page, place.area);
              pageMenu(place.page, {(at.x0 + at.x1) / 2.0F, (at.y0 + at.y1) / 2.0F}, x, y);
            },
        .selected =
            [this] {
              m_selection.reset();
              if (std::string text = m_flow->selected(); !text.empty()) {
                m_selection = Selection{.text = std::move(text)};
                auto areas = m_flow->selectedAreas();
                if (!areas.empty()) {
                  auto first = areas.extract(areas.begin());
                  m_selection->page = first.key();
                  m_selection->rects = std::move(first.mapped());
                }
                for (auto& [page, rects] : areas) {
                  m_selection->more[page] = {.rects = std::move(rects), .known = true};
                }
              }
            },
        .wheel = [this](const InputArea::PointerData& data) { return wheelZoom(data); },
        .scrolled =
            [this] {
              saveViewState();
              refreshLabels();
            },
    });
    m_flow->setSize(flowSize());
  }

  int ViewerWindow::flowSize() const { return std::clamp(m_state.get<int>(kSizeKey, 0), FlowView::kSmallest, FlowView::kLargest); }

  void ViewerWindow::setFlowSize(int step) {
    step = std::clamp(step, FlowView::kSmallest, FlowView::kLargest);
    m_state.set(kSizeKey, step);
    m_flow->setSize(step);
    refreshZoom();
  }

  void ViewerWindow::setFlowing(bool flowing) {
    if (m_mode != Mode::Pdf || flowing == m_flowing) {
      if (flowing) {
        setWord(Word::Read);
      }
      return;
    }
    const bool flowed = flows();
    const auto [page, down] = flowed ? flowPlace() : readingAt();
    m_flowWait.stop();
    if (flowing && !std::exchange(m_flowRead, false) && wordOf(m_tool) == Word::Read && m_comparison == nullptr) {
      // The pages stay until there is text to show in their place.
      if (!m_flow) {
        enterFlow();
      }
      if (!m_flow->known(page)) {
        const auto go = [this] {
          m_flowRead = true;
          setFlowing(true);
        };
        m_flowWait.start(kReads, go);
        m_flow->read(page, [this, go] {
          if (m_flowWait.active()) {
            go();
          }
        });
        return;
      }
    }
    m_flowRead = false;
    m_flowing = flowing;
    kLog.info("{}", flowing ? "the text fits the window" : "the pages as they are");
    if (flowing && wordOf(m_tool) != Word::Read) {
      setWord(Word::Read);
      return; // that goes to the text
    }
    clearSelection();
    turnFlow(flowed, page, down);
    saveViewState();
  }

  std::pair<std::size_t, float> ViewerWindow::flowPlace() const {
    const FlowView::Place place = m_flow->top();
    return {place.page, place.area.y0};
  }

  void ViewerWindow::turnFlow(bool flowed, std::size_t page, float down) {
    if (m_flowing && !m_flow && m_mode == Mode::Pdf) {
      enterFlow();
    }
    if (flowed == flows()) {
      return;
    }
    if (flowed) {
      m_restorePage = page;
      m_restoreDown = down;
    } else {
      m_flow->start(page, down < 1e6F ? down : 0.0F);
      m_restorePage.reset();
    }
    rebuild(kPages);
  }

  std::unique_ptr<Node> ViewerWindow::buildFlow() {
    followPaper();
    if (m_restorePage) {
      m_flow->start(*m_restorePage, 0.0F, std::exchange(m_restoreBlock, 0));
      m_restorePage.reset();
    }
    return m_flow->build(barSpace(true));
  }

  std::vector<FlowView::Tint> ViewerWindow::flowTints(std::size_t page) const {
    std::vector<FlowView::Tint> out;
    if (page < m_marks.size()) {
      for (const Mark& mark : m_marks[page].marks) {
        const bool highlight = mark.kind == preview::kAnnotHighlight;
        if (highlight || mark.kind == preview::kAnnotUnderline || mark.kind == preview::kAnnotStrike) {
          out.push_back({.areas = {mark.area}, .color = fixedColorSpec(rgbHex(mark.rgb)), .opacity = highlight ? 0.5F : 1.0F,
                         .line = highlight ? 0.0F : mark.kind == preview::kAnnotUnderline ? 0.88F : 0.55F});
        }
      }
    }
    if (const auto& hits = m_model.hits(page); !hits.empty()) {
      const auto current = m_model.currentHit();
      for (std::size_t i = 0; i < hits.size(); ++i) {
        const bool now = current && current->page == page && current->index == i;
        out.push_back({.areas = {hits[i]}, .what = m_searchText, .color = colorSpecFromRole(now ? ColorRole::TermFindHitCurrent : ColorRole::TermFindHit), .over = now});
      }
    }
    if (m_aloud) {
      const auto add = [&](std::span<const spoken::Word> words, float opacity) {
        FlowView::Tint tint{.color = colorSpecFromRole(ColorRole::Accent), .opacity = opacity, .over = true};
        for (const spoken::Word& word : words) {
          if (word.page == page) {
            tint.areas.push_back(fromFile(page, word.area));
          }
        }
        if (!tint.areas.empty()) {
          out.push_back(std::move(tint));
        }
      };
      add(m_aloud->sentence(), 0.16F);
      add(m_aloud->word(), 0.38F);
    }
    return out;
  }

} // namespace viewer
