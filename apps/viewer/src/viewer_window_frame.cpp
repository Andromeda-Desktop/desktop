#include "viewer_window.h"

#include "app/app_window.h"
#include "app/command_table.h"
#include "bar_parts.h"
#include "core/deferred_call.h"
#include "i18n/i18n.h"
#include "tool_finder.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/search_picker.h"
#include "ui/controls/slider.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <utility>
#include <xkbcommon/xkbcommon-keysyms.h>

// What Office mode has around the toolbar (viewer_window_toolbar.cpp): the one search field, which finds words in the text
// and tools, and the line at the foot with the page and the zoom. Nothing of it lies over the pages.
namespace viewer {

  namespace {
    constexpr float kFieldFrom = 160.0F; // a narrower place has the sign of the search alone
    constexpr float kFootHigh = 32.0F;
    constexpr std::size_t kToolHits = 5;
  } // namespace

  // The search field.

  void ViewerWindow::forgetSearch() {
    m_searchOnTop = false;
    m_searchPlace = nullptr;
    m_searchInput = nullptr;
    m_searchArrows = {};
    m_toolHits.clear();
    m_toolHitRows.clear();
    m_toolHit.reset();
  }

  std::unique_ptr<Node> ViewerWindow::buildOfficeSearch(float width) {
    const float s = m_window.uiScale();
    forgetSearch();
    if (m_mode != Mode::Pdf && !office()) {
      return nullptr;
    }
    auto place = ui::row({.align = FlexAlign::Center});
    if (width >= kFieldFrom * s) {
      m_searchOnTop = true;
      place->setPadding(0.0F, Tokens::spaceP8 * s);
      auto field = buildSearchField();
      field->setFlexGrow(1.0F);
      m_searchPlace = field.get();
      place->addChild(std::move(field));
      return place;
    }
    const float side = Tokens::sizeControlM * s;
    place->setJustify(FlexJustify::Center);
    place->addChild(ui::button({.glyph = std::string("search"), .glyphSize = Tokens::sizeSymbol * s, .variant = ButtonVariant::Ghost,
                                .tooltip = i18n::tr("viewer.office.search"), .radius = Style::scaledRadius(Tokens::radiusR8, s), .width = side, .height = side,
                                .onClick = [this] { focusSearch(); }}));
    return place;
  }

  void ViewerWindow::dropToolHits() {
    if (m_toolHits.empty() && m_toolHitRows.empty()) {
      return;
    }
    m_toolHits.clear();
    m_toolHitRows.clear();
    m_toolHit.reset();
    m_window.setTitlePanel(nullptr);
  }

  void ViewerWindow::showToolHits() {
    if (!m_searchOnTop || m_searchInput == nullptr || !office()) {
      return;
    }
    std::vector<std::pair<double, SearchPickerOption>> found;
    if (!m_searchText.empty()) {
      for (SearchPickerOption& tool : allTools()) {
        if (const double fit = tools::fits(m_searchText, tool.label, tools::wordsFor(tool.value)); fit > 0.0) {
          found.emplace_back(fit, std::move(tool));
        }
      }
    }
    std::ranges::stable_sort(found, std::greater{}, &std::pair<double, SearchPickerOption>::first);
    found.resize(std::min(found.size(), kToolHits));
    dropToolHits();
    if (found.empty()) {
      return;
    }
    const float s = m_window.uiScale();
    auto panel = ui::column({.align = FlexAlign::Stretch, .padding = Tokens::spaceP4 * s, .fill = colorSpecFromRole(ColorRole::Popover),
                             .radius = Style::scaledRadius(Tokens::radiusR12, s), .border = colorSpecFromRole(ColorRole::Stroke), .borderWidth = 0.5F * s,
                             .clipChildren = true});
    auto head = ui::row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP8 * s, .minHeight = Tokens::sizeControlS * s});
    head->addChild(ui::label({.text = i18n::tr("viewer.office.tools"), .fontSize = Tokens::typeFootnote.size * s, .fontWeight = FontWeight::SemiBold,
                              .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1}));
    panel->addChild(std::move(head));
    for (auto& [fit, tool] : found) {
      auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .paddingH = Tokens::spaceP8 * s, .radius = Style::scaledRadius(Tokens::radiusR8, s),
                          .height = Tokens::sizeControlM * s,
                          .onClick =
                              [this, id = tool.value] {
                                DeferredCall::callLaterIfAlive(m_alive, [this, id] { takeToolHit(id); });
                              },
                          .hoverFill = colorSpecFromRole(ColorRole::Fill1)});
      row->addChild(ui::glyph({.glyph = tool.icon, .glyphSize = Tokens::sizeSymbol * s, .color = colorSpecFromRole(ColorRole::Label2)}));
      row->addChild(ui::label({.text = tool.label, .fontSize = Style::fontSizeBody * s, .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1,
                               .ellipsize = TextEllipsize::End, .flexGrow = 1.0F}));
      row->addChild(ui::label({.text = tool.description, .fontSize = Style::fontSizeCaption * s, .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1}));
      m_toolHitRows.push_back(row.get());
      panel->addChild(std::move(row));
      m_toolHits.push_back(std::move(tool));
    }
    m_window.setTitlePanel(std::move(panel), m_searchPlace);
    if (m_toolsFirst) {
      m_toolHit = 0;
      markToolHit();
    }
  }

  void ViewerWindow::takeToolHit(const std::string& id) {
    dropToolHits();
    if (m_searchInput != nullptr) {
      m_searchInput->setValue("");
    }
    search("");
    m_toolsFirst = false;
    if (const auto before = std::exchange(m_beforeSearch, std::nullopt); before && m_scroll != nullptr) {
      m_scroll->setScrollOffset(*before); // a tool was wanted, not a place in the text
    }
    if (m_wordEdit) {
      m_wordEdit->focus();
    }
    runTool(id);
  }

  bool ViewerWindow::toolHitKey(std::uint32_t sym) {
    if (m_toolHits.empty()) {
      return false;
    }
    if ((sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) && m_toolHit) {
      DeferredCall::callLaterIfAlive(m_alive, [this, id = m_toolHits[*m_toolHit].value] { takeToolHit(id); });
      return true;
    }
    if (sym != XKB_KEY_Down && sym != XKB_KEY_Up) {
      return false;
    }
    const std::size_t all = m_toolHits.size();
    if (sym == XKB_KEY_Down) {
      m_toolHit = m_toolHit ? std::min(*m_toolHit + 1, all - 1) : 0;
    } else {
      m_toolHit = m_toolHit && *m_toolHit > 0 ? std::optional(*m_toolHit - 1) : std::nullopt; // back to the field
    }
    markToolHit();
    return true;
  }

  void ViewerWindow::markToolHit() {
    for (std::size_t i = 0; i < m_toolHitRows.size(); ++i) {
      static_cast<Flex*>(m_toolHitRows[i])->setFill(i == m_toolHit ? colorSpecFromRole(ColorRole::Fill2) : clearColorSpec());
    }
    m_window.invalidate();
  }

  // The line at the foot.

  std::unique_ptr<Node> ViewerWindow::buildOfficeFoot(float width) {
    if (!office()) {
      return nullptr;
    }
    const float s = m_window.uiScale();
    const float side = Tokens::sizeControlS * s;
    const float round = Style::scaledRadius(Tokens::radiusR8, s);
    const float text = Style::fontSizeCaption * s;
    const ColorSpec quiet = colorSpecFromRole(ColorRole::Label2);
    m_footNarrow = width < kFootNarrow * s;
    auto line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s, .minHeight = kFootHigh * s, .maxHeight = kFootHigh * s});
    line->setPadding(0.0F, Tokens::spaceP12 * s, 0.0F, Tokens::spaceP16 * s);
    m_pageInput = nullptr;
    m_viewButton = nullptr;
    m_zoomSlider = nullptr;
    m_zoomLabel = m_zoomOut = m_zoomIn = nullptr;
    const auto sign = [&](Button** out, const char* glyph, const char* tip, std::function<void()> run) {
      return ui::button({.out = out, .glyph = std::string(glyph), .glyphSize = Tokens::sizeSymbolInline * s, .variant = ButtonVariant::Ghost,
                         .tooltip = i18n::tr(tip), .radius = round, .width = side, .height = side, .onClick = std::move(run)});
    };
    if (m_model.pageCount() > 0) {
      const std::string count = std::to_string(m_model.pageCount());
      line->addChild(ui::label({.text = i18n::tr("viewer.office.page"), .fontSize = text, .color = quiet, .maxLines = 1}));
      auto page = ui::input({
          .value = std::to_string(m_model.pageAt(m_scrollOffset + 1.0F) + 1),
          .fontSize = text,
          .controlHeight = side,
          .horizontalPadding = 0.0F,
          .frameVisible = false,
          .minLayoutWidth = 0.0F,
          .textAlign = TextAlign::Center,
          .width = Tokens::spaceP12 * s + text * 0.62F * static_cast<float>(count.size()),
          .onSubmit = [this](const std::string& typed) { goToTyped(typed); },
          .onFocusLoss =
              [this] {
                if (m_pageInput != nullptr) {
                  m_pageInput->setValue(std::to_string(currentPage() + 1));
                }
              },
      });
      page->inputArea()->setTabFocusKey("page");
      m_pageInput = page.get();
      auto well = ui::row({.align = FlexAlign::Center, .fill = colorSpecFromRole(ColorRole::Fill1), .radius = Style::scaledRadius(Tokens::radiusR4, s), .height = side});
      well->addChild(std::move(page));
      line->addChild(std::move(well));
      line->addChild(ui::label({.text = i18n::tr("viewer.office.of-pages", "count", count), .fontSize = text, .color = quiet, .maxLines = 1}));
    }
    m_wordCount = nullptr;
    if (!m_footNarrow) {
      line->addChild(ui::node({.width = Tokens::spaceP12 * s}));
      line->addChild(ui::label({.out = &m_wordCount, .text = "", .fontSize = text, .color = quiet, .maxLines = 1}));
      showWordCount();
    }
    line->addChild(ui::row({.flexGrow = 1.0F}));
    if (canReadAloud()) {
      line->addChild(sign(nullptr, aloudShown() ? "player-stop" : "volume", aloudShown() ? "viewer.aloud.stop" : "viewer.aloud.title",
                          [this] { m_window.commands().run("view.read-aloud"); }));
    }
    line->addChild(sign(&m_viewButton, "eye", "viewer.commands.page-view", [this] { m_window.commands().run("view.page-view"); }));
    line->addChild(ui::row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP4 * s},
                           ui::box({.fill = colorSpecFromRole(ColorRole::Separator), .width = std::max(1.0F, 0.5F * s), .height = 14.0F * s})));
    line->addChild(sign(&m_zoomOut, "minus", "viewer.commands.zoom-out", [this] { zoomOut(); }));
    if (!m_footNarrow) {
      line->addChild(ui::slider({.out = &m_zoomSlider, .minValue = DocumentModel::kMinZoom, .maxValue = 4.0, .stepRatio = 1.05,
                                 .value = std::clamp(static_cast<double>(m_model.zoom()), static_cast<double>(DocumentModel::kMinZoom), 4.0),
                                 .trackHeight = 3.0F * s, .thumbSize = 14.0F * s, .controlHeight = side, .width = 120.0F * s,
                                 .onValueChanged = [this](double zoom) {
                                   if (!m_zoomShows) {
                                     zoomTo([this, zoom] { m_model.setZoom(static_cast<float>(zoom)); });
                                   }
                                 }}));
    }
    line->addChild(sign(&m_zoomIn, "plus", "viewer.commands.zoom-in", [this] { zoomIn(); }));
    line->addChild(ui::button({.out = &m_zoomLabel, .text = zoomText(), .fontSize = text, .variant = ButtonVariant::Ghost,
                               .tooltip = i18n::tr("viewer.commands.zoom-fit"), .paddingH = Tokens::spaceP4 * s, .radius = round, .height = side,
                               .onClick = [this] { zoomMenu(); }}));
    m_zoomLabel->setMinWidth(Tokens::spaceP48 * s);
    m_officeFoot = line.get();
    return line;
  }

} // namespace viewer
