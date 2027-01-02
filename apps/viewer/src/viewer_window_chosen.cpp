#include "viewer_window.h"

#include "app/app_window.h"
#include "app/command_table.h"
#include "bar_parts.h"
#include "core/deferred_call.h"
#include "i18n/i18n.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <utility>

// Words that are chosen while reading, and the bar beside them with what can be done with them.
namespace viewer {

  namespace {
    constexpr std::size_t kColors = 3; // the others are in its menu
  }

  bool ViewerWindow::chosenWords() const {
    return m_mode == Mode::Pdf && !flows() && m_selection && !m_selecting && !m_selection->text.empty() && !selectedAreas().empty();
  }

  void ViewerWindow::syncChosenBar() {
    if (std::exchange(m_chosenDue, true)) {
      return;
    }
    DeferredCall::callLaterIfAlive(m_alive, [this] {
      m_chosenDue = false;
      // A whole page is chosen to copy it: nothing stands over it.
      const bool show = m_tool == Tool::Select && chosenWords() && !m_selectPending && !m_selection->whole && m_comparison == nullptr;
      if (!show) {
        dropChosenBar();
        return;
      }
      if (m_chosenBar != nullptr) {
        placeChosenBar();
        return;
      }
      if (m_root == nullptr) {
        return;
      }
      m_window.updateInPlace([&](Renderer& renderer) {
        auto bar = buildChosenBar(renderer, true);
        if (bar->width() > m_areaWidth - 2.0F * Tokens::spaceP12 * m_window.uiScale()) {
          bar = buildChosenBar(renderer, false);
        }
        bar->setZIndex(19);
        m_chosenBar = m_root->addChild(std::move(bar));
      });
      placeChosenBar();
    });
  }

  // Over the first line; under the last one where the top of the view is in the way. It goes along as the page scrolls.
  void ViewerWindow::placeChosenBar() {
    if (m_chosenBar == nullptr || !m_selection || m_selection->page >= m_markLayers.size() || m_markLayers[m_selection->page] == nullptr) {
      return;
    }
    const std::vector<RectF> areas = selectedAreas();
    if (areas.empty()) {
      return;
    }
    const float s = m_window.uiScale();
    const float zoom = m_model.zoom();
    const float gap = Tokens::spaceP8 * s;
    const float edge = Tokens::spaceP12 * s;
    RectF all = areas.front();
    for (const RectF& r : areas) {
      all = {std::min(all.x0, r.x0), std::min(all.y0, r.y0), std::max(all.x1, r.x1), std::max(all.y1, r.y1)};
    }
    float left = 0.0F;
    float top = 0.0F;
    float rootX = 0.0F;
    float rootY = 0.0F;
    Node::absolutePosition(m_markLayers[m_selection->page], left, top);
    Node::absolutePosition(m_root, rootX, rootY);
    left += all.x0 * zoom - rootX;
    top += all.y0 * zoom - rootY;
    const float bottom = top + (all.y1 - all.y0) * zoom;
    const float middle = left + (all.x1 - all.x0) * zoom / 2.0F;
    const float end = m_areaHeight - barSpace();
    const float high = m_chosenBar->height();
    float y = top - gap - high;
    if (y < gap) {
      y = bottom + gap;
      if (y + high > end - gap) {
        y = gap; // the words fill the view
      }
    }
    m_chosenBar->setVisible(bottom > 0.0F && top < end);
    m_chosenBar->setPosition(std::round(std::clamp(middle - m_chosenBar->width() / 2.0F, edge, std::max(edge, pageAreaWidth() - edge - m_chosenBar->width()))),
                             std::round(y));
    m_window.invalidate();
  }

  void ViewerWindow::dropChosenBar() {
    if (m_chosenBar == nullptr) {
      return;
    }
    std::shared_ptr<Node> removed = m_chosenBar->parent()->removeChild(std::exchange(m_chosenBar, nullptr));
    m_window.input().forgetDetached();
    DeferredCall::callLater([removed] {}); // one of its buttons can be the caller
    m_window.invalidate();
  }

  std::unique_ptr<Node> ViewerWindow::buildChosenBar(Renderer& renderer, bool wide) {
    const float s = m_window.uiScale();
    const float side = Tokens::sizeControlM * s;
    auto bar = barCapsule(s);
    const auto add = [&](const char* glyph, std::string name, bool named, std::function<void()> run) {
      bar->addChild(ui::button({.text = named ? std::optional(name) : std::nullopt, .glyph = std::string(glyph), .glyphSize = Tokens::sizeSymbol * s,
                                .variant = ButtonVariant::Ghost, .tooltip = named ? std::nullopt : std::optional(std::move(name)), .radius = side / 2.0F,
                                .width = named ? std::nullopt : std::optional(side), .height = side, .onClick = std::move(run)}));
    };
    add("copy", i18n::tr("desk.edit.copy"), false, [this] { m_window.commands().run("edit.copy"); });
    bar->addChild(barDivider(s));
    const auto colors = markColors(preview::kAnnotHighlight);
    for (std::size_t i = 0; i < std::min(kColors, colors.size()); ++i) {
      bar->addChild(colorDot(colors[i], nullptr, s, [this, color = colors[i]] {
        setMarkColor(preview::kAnnotHighlight, color);
        markSelection(preview::kAnnotHighlight);
      }));
    }
    add("underline", i18n::tr("viewer.tools.underline"), false, [this] { markSelection(preview::kAnnotUnderline); });
    bar->addChild(barDivider(s));
    add("note", i18n::tr("viewer.tools.note"), wide, [this] { noteChosen(); });
    add("typography", i18n::tr("viewer.bar.change"), wide, [this] { changeChosen(); });
    add("rectangle-filled", i18n::tr("viewer.words.hide"), wide, [this] { hideChosen(); });
    bar->addChild(barDivider(s));
    add("dots", i18n::tr("viewer.bar.more-with"), false, [this] {
      float x = 0.0F;
      float y = 0.0F;
      Node::mapToScene(m_chosenBar, m_chosenBar->width(), m_chosenBar->height(), x, y);
      const RectF at = selectedAreas().front();
      pageMenu(m_selection->page, {at.x0 + 1.0F, (at.y0 + at.y1) / 2.0F}, x, y);
    });
    return floatingBar(renderer, std::move(bar), s);
  }

  // A note on words is a highlight that says something.
  void ViewerWindow::noteChosen() {
    markSelection(preview::kAnnotHighlight, [this](std::size_t page, std::uint32_t id) {
      // Once the list of notes knows that there is another mark.
      DeferredCall::callLaterIfAlive(m_alive, [this, page, id] { openRemark(page, id, true); });
    });
  }

  void ViewerWindow::changeChosen() {
    const std::size_t page = m_selection->page;
    const RectF first = selectedAreas().front();
    const annot::Point at{first.x0 + 1.0F, (first.y0 + first.y1) / 2.0F};
    setTool(Tool::Edit);
    m_edit->press(page, at, true, 0);
    m_edit->press(page, at, false, 0);
  }

  void ViewerWindow::hideChosen() {
    // Each page has its part.
    struct Part {
      std::size_t page;
      std::vector<RectF> areas;
      std::string text;
    };
    std::vector<Part> parts{{m_selection->page, selectedAreas(), m_selection->more.empty() ? m_selection->text : m_selection->own}};
    for (const auto& [page, part] : m_selection->more) {
      parts.push_back({page, part.rects, part.text});
    }
    const bool scanned = m_selection->words.has_value();
    setTool(Tool::Hide);
    for (Part& part : parts) {
      for (RectF& r : part.areas) {
        r = toFile(part.page, r);
      }
      if (scanned) { // the words of a picture are pixels
        for (const RectF& r : part.areas) {
          m_hideView->addPart(part.page, r);
        }
      } else if (!part.areas.empty()) {
        m_hideView->addWords(part.page, std::move(part.areas), part.text);
      }
    }
  }

} // namespace viewer
