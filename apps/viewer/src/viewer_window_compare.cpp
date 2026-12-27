#include "viewer_window.h"

#include "app/app_window.h"
#include "comparison.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/scroll_view.h"
#include "ui/palette.h"

#include <algorithm>
#include <cmath>

// This document as one side of a comparison.
namespace viewer {

  namespace {
    constexpr float kLevel = 0.3F; // of the view's height: where both versions keep the same words
  }

  void ViewerWindow::setComparison(Comparison* comparison, std::size_t side) {
    const bool flowed = flows();
    const auto [page, down] = readingAt();
    m_comparison = comparison;
    m_compareSide = side;
    m_guidedTo.reset();
    turnFlow(flowed, page, down); // two versions stand side by side as pages
  }

  void ViewerWindow::setCompareOffer(std::function<void()> offer) {
    const bool changes = static_cast<bool>(offer) != static_cast<bool>(m_compareOffer);
    m_compareOffer = std::move(offer);
    if (changes) {
      refreshBars();
    }
  }

  void ViewerWindow::comparisonChanged() {
    if (m_mode == Mode::Pdf) {
      refreshMarks();
      refreshBars();
    }
  }

  void ViewerWindow::copyFor(std::function<void(std::shared_ptr<preview::SharedFd>)> ready) {
    if (m_mode != Mode::Pdf) {
      ready(nullptr);
      return;
    }
    openCopy(std::move(ready));
  }

  std::optional<ComparePlace> ViewerWindow::lookingAt() const {
    if (m_mode != Mode::Pdf || m_scroll == nullptr || arranging() || m_model.pageCount() == 0) {
      return std::nullopt;
    }
    const float at = m_scroll->scrollOffset() + kLevel * m_scroll->height();
    const std::size_t page = m_model.pageAt(at);
    const float y = (at - m_model.pageBox(page).y0) / m_model.zoom();
    return ComparePlace{.page = page, .area = {.x0 = 0.0F, .y0 = y, .x1 = 0.0F, .y1 = y}};
  }

  void ViewerWindow::follow(std::size_t page, float y) {
    if (m_mode != Mode::Pdf || m_scroll == nullptr || arranging() || page >= m_model.pageCount()) {
      return;
    }
    const RectF box = m_model.pageBox(page);
    const float at = std::min(box.y0 + y * m_model.zoom(), box.y1) - kLevel * m_scroll->height();
    m_scroll->setScrollOffset(std::clamp(at, 0.0F, m_scroll->maxScrollOffset()));
    onScroll();
  }

  void ViewerWindow::lookAt(const ComparePlace& place) {
    if (flows()) {
      m_flow->show({place.page, place.area}, true);
      return;
    }
    if (m_mode != Mode::Pdf || m_scroll == nullptr || arranging() || place.page >= m_model.pageCount()) {
      return;
    }
    const float y = fromFile(place.page, place.area).y0;
    m_scroll->glideTo(std::clamp(m_model.pageBox(place.page).y0 + y * m_model.zoom() - kLevel * m_scroll->height(), 0.0F, m_scroll->maxScrollOffset()));
    m_guidedTo = m_scroll->scrollTarget();
  }

  void ViewerWindow::drawComparison(Node& layer, std::size_t page) const {
    const CompareList* list = m_comparison != nullptr ? m_comparison->list() : nullptr;
    if (list == nullptr) {
      return;
    }
    const float s = m_window.uiScale();
    const float zoom = m_model.zoom();
    const auto put = [&](std::unique_ptr<Box> box, const RectF& r, float grow) {
      box->setParticipatesInLayout(false);
      box->setPosition(r.x0 * zoom - grow, r.y0 * zoom - grow);
      layer.addChild(std::move(box));
    };
    for (std::size_t i = 0; i < list->all().size(); ++i) {
      const Difference& d = list->all()[i];
      const bool inHand = m_comparison->current() == i;
      const ColorRole role = d.kind == Difference::Kind::Moved ? ColorRole::Accent : m_compareSide == 0 ? ColorRole::Danger : ColorRole::Success;
      // A ring around every line of a paragraph would be a lattice: there the stronger colour is enough.
      const bool ring = inHand && d.places[m_compareSide].size() == 1;
      for (const ComparePlace& place : d.places[m_compareSide]) {
        if (place.page != page) {
          continue;
        }
        const RectF r = fromFile(page, place.area);
        const float w = (r.x1 - r.x0) * zoom;
        const float h = (r.y1 - r.y0) * zoom;
        if (place.area.x1 - place.area.x0 < 0.5F) { // nothing stands here: only where it would
          const float line = (inHand ? 3.0F : 2.0F) * s;
          put(ui::box({.fill = colorSpecFromRole(role), .radius = line / 2.0F, .width = line, .height = h}), r, line / 2.0F);
          continue;
        }
        const float grow = 2.0F * s;
        const float radius = 3.0F * s;
        if (d.kind == Difference::Kind::Look) { // it is seen through no colour
          // Inside the page, also when all of it is meant: a page that was turned.
          const RectF edge = m_model.pageBox(page);
          const RectF in{.x0 = std::max(r.x0 - grow / zoom, 0.0F), .y0 = std::max(r.y0 - grow / zoom, 0.0F),
                         .x1 = std::min(r.x1 + grow / zoom, (edge.x1 - edge.x0) / zoom), .y1 = std::min(r.y1 + grow / zoom, (edge.y1 - edge.y0) / zoom)};
          put(ui::box({.border = colorSpecFromRole(role), .borderWidth = (inHand ? 2.0F : 1.0F) * s, .radius = radius + grow,
                       .width = (in.x1 - in.x0) * zoom, .height = (in.y1 - in.y0) * zoom}), in, 0.0F);
          continue;
        }
        put(ui::box({.fill = colorSpecFromRole(role), .radius = radius, .width = w, .height = h, .opacity = inHand ? 0.36F : 0.18F}), r, 0.0F);
        if (ring) {
          put(ui::box({.border = colorSpecFromRole(role), .borderWidth = 1.5F * s, .radius = radius + grow, .width = w + 2.0F * grow,
                       .height = h + 2.0F * grow}), r, grow);
        }
      }
    }
  }

} // namespace viewer
