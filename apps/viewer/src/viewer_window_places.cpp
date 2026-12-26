#include "viewer_window.h"

#include "app/app_window.h"
#include "core/deferred_call.h"
#include "i18n/i18n.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>

// The places that may not be as they were in a Word or Excel file made of this document, one after the other.
namespace viewer {

  void ViewerWindow::showPlaces(std::vector<OfficePlace> places) {
    if (m_mode != Mode::Pdf || places.empty()) {
      return;
    }
    m_unsure = Unsure{.places = std::move(places), .depth = m_depth};
    refreshBars();
  }

  void ViewerWindow::stepPlace(int by) {
    if (!m_unsure) {
      return;
    }
    const auto count = static_cast<long>(m_unsure->places.size());
    m_unsure->open = true;
    m_unsure->current = static_cast<std::size_t>((static_cast<long>(m_unsure->current) + by + count) % count);
    const OfficePlace& place = m_unsure->places[m_unsure->current];
    // A place taller than the view starts below its top.
    lookAt({.page = place.page, .area = place.area});
    refreshMarks();
    refreshBars();
  }

  void ViewerWindow::endPlaces() {
    if (std::exchange(m_unsure, std::nullopt) && m_mode == Mode::Pdf) {
      refreshMarks();
      refreshBars();
    }
  }

  void ViewerWindow::addPlaceTools(Flex& bar, bool wide, float s) {
    const float side = Tokens::sizeControlM * s;
    if (!m_unsure->open) {
      const std::size_t count = m_unsure->places.size();
      auto dot = ui::row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP8 * s},
                         ui::box({.fill = colorSpecFromRole(ColorRole::Warning), .radius = 4.0F * s, .width = 8.0F * s, .height = 8.0F * s}));
      bar.addChild(std::move(dot));
      bar.addChild(ui::button({.text = count == 1 ? i18n::tr("viewer.look.one") : i18n::tr("viewer.look.many", "count", count),
                               .variant = ButtonVariant::Ghost, .radius = side / 2.0F, .height = side,
                               .onClick = [this] { DeferredCall::callLaterIfAlive(m_alive, [this] { stepPlace(0); }); }}));
      bar.addChild(ui::button({.glyph = std::string("x"), .glyphSize = Tokens::sizeSymbolInline * s, .variant = ButtonVariant::Ghost,
                               .tooltip = i18n::tr("viewer.compare.done"), .radius = side / 2.0F, .width = side, .height = side,
                               .onClick = [this] { DeferredCall::callLaterIfAlive(m_alive, [this] { endPlaces(); }); }}));
      return;
    }
    const OfficePlace& place = m_unsure->places[m_unsure->current];
    const auto say = [&](std::string text, ColorRole role) {
      auto row = ui::row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP8 * s});
      row->addChild(ui::label({.text = std::move(text), .fontSize = Style::fontSizeBody * s, .color = colorSpecFromRole(role), .maxLines = 1}));
      bar.addChild(std::move(row));
    };
    const auto why = [&]() -> std::string {
      switch (place.why) {
      case OfficePlace::Why::Scan:
        return place.last == place.page ? i18n::tr("viewer.look.scan") : i18n::tr("viewer.look.scans", "from", place.page + 1, "to", place.last + 1);
      case OfficePlace::Why::Letters: return i18n::tr("viewer.look.letters");
      case OfficePlace::Why::Columns: return i18n::tr("viewer.look.columns");
      case OfficePlace::Why::Figures: return i18n::tr("viewer.look.figures");
      case OfficePlace::Why::Lost: return i18n::tr("viewer.look.lost");
      }
      return {};
    };
    say(why(), ColorRole::Label1);
    if (m_unsure->places.size() > 1) {
      if (wide) {
        say(i18n::tr("viewer.compare.at", "at", m_unsure->current + 1, "all", m_unsure->places.size()), ColorRole::Label2);
      }
      for (const int by : {-1, 1}) {
        bar.addChild(ui::button({.glyph = std::string(by < 0 ? "chevron-up" : "chevron-down"), .glyphSize = Tokens::sizeSymbolInline * s,
                                 .variant = ButtonVariant::Ghost, .tooltip = i18n::tr(by < 0 ? "viewer.look.previous" : "viewer.look.next"),
                                 .radius = side / 2.0F, .width = side, .height = side, .onClick = [this, by] { stepPlace(by); }}));
      }
    }
    bar.addChild(ui::button({.text = i18n::tr("viewer.compare.done"), .variant = ButtonVariant::Ghost, .radius = side / 2.0F, .height = side,
                             .onClick = [this] { DeferredCall::callLaterIfAlive(m_alive, [this] { endPlaces(); }); }}));
  }

  void ViewerWindow::drawPlaces(Node& layer, std::size_t page) const {
    if (!m_unsure || !m_unsure->open) {
      return;
    }
    const float s = m_window.uiScale();
    const float zoom = m_model.zoom();
    const RectF edge = m_model.pageBox(page);
    for (std::size_t i = 0; i < m_unsure->places.size(); ++i) {
      const OfficePlace& place = m_unsure->places[i];
      if (page < place.page || page > place.last) {
        continue;
      }
      const bool inHand = i == m_unsure->current;
      const float grow = 3.0F * s;
      // Inside the page, also when all of it is meant.
      RectF r{.x0 = 0.0F, .y0 = 0.0F, .x1 = edge.x1 - edge.x0, .y1 = edge.y1 - edge.y0};
      if (place.why != OfficePlace::Why::Scan) {
        const RectF at = fromFile(page, place.area);
        r = {.x0 = std::max(at.x0 * zoom - grow, 0.0F), .y0 = std::max(at.y0 * zoom - grow, 0.0F), .x1 = std::min(at.x1 * zoom + grow, r.x1),
             .y1 = std::min(at.y1 * zoom + grow, r.y1)};
      }
      auto ring = ui::box({.border = colorSpecFromRole(ColorRole::Warning), .borderWidth = (inHand ? 2.5F : 1.0F) * s, .radius = 5.0F * s,
                           .width = r.x1 - r.x0, .height = r.y1 - r.y0});
      ring->setParticipatesInLayout(false);
      ring->setPosition(r.x0, r.y0);
      layer.addChild(std::move(ring));
    }
  }

} // namespace viewer
