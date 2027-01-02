// Text in photos and scanned pages: read by org.andromeda.PictureText1, selected like the text of a document.
#include "viewer_window.h"

#include "photo_button.h"

#include "app/app_window.h"
#include "app/command_table.h"
#include "app/script_notice.h"
#include "core/input/cursor_shape.h"
#include "core/input/input_codes.h"
#include "core/input/key_chord.h"
#include "core/text_clipboard.h"
#include "dbus/shell1/shell_text_client.h"
#include "i18n/i18n.h"
#include "render/scene/input_area.h"
#include "system/launch_context.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/input.h"
#include "ui/controls/scroll_view.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace viewer {

  namespace {
    // The accent over found and over selected text. It lies on the letters: past 0.45 they lose 4.5:1 on their ground.
    constexpr float kFoundOpacity = 0.28F;
    constexpr float kSelectedOpacity = 0.45F;
    // Over a line that Show Text marks already, the two together make kSelectedOpacity.
    constexpr float kSelectedOverFoundOpacity = 1.0F - (1.0F - kSelectedOpacity) / (1.0F - kFoundOpacity);
    constexpr float kDragSlop = 2.0F; // points of a page, logical px on a photo: a press that stays is no drag

    RectF boxAround(const picture_text::Quad& quad) {
      const auto [left, right] = std::minmax({quad[0].x, quad[1].x, quad[2].x, quad[3].x});
      const auto [top, bottom] = std::minmax({quad[0].y, quad[1].y, quad[2].y, quad[3].y});
      return {.x0 = left, .y0 = top, .x1 = right, .y1 = bottom};
    }

    bool hasText(const PageResult* result) {
      return result != nullptr
          && std::ranges::any_of(result->lines, [](const picture_text::Line& line) { return !line.text.empty(); });
    }

    // Show Text and Copy All Text answer for text, and for a script that would have to be downloaded to read it.
    bool offersText(const PageResult* result) { return result != nullptr && (hasText(result) || !result->missing.empty()); }
  } // namespace

  void ViewerWindow::markQuad(
      Node& layer, const picture_text::Quad& quad, float scale, float opacity, float radius
  ) {
    const picture_text::Turned t = picture_text::turned(quad, scale);
    auto box = ui::box({.fill = colorSpecFromRole(ColorRole::Accent), .radius = radius, .width = t.width,
                        .height = t.height, .opacity = opacity});
    box->setParticipatesInLayout(false);
    box->setPosition(t.x, t.y);
    box->setRotation(t.radians);
    layer.addChild(std::move(box));
  }

  void ViewerWindow::initText() {
    if (m_text.client == nullptr) {
      return;
    }
    m_reader = std::make_unique<PageReader>(
        *m_text.client, m_text.cache,
        PageReader::Hooks{
            .after = [this](std::chrono::milliseconds delay, std::function<void()> call) {
              m_textRest.start(delay, std::move(call));
            },
            .cancel = [this] { m_textRest.stop(); },
            .pixels = [this](const TextKey& key, std::function<void(std::optional<PageReader::Raster>)> done) {
              textPixels(key, std::move(done));
            },
            .changed = [this](const TextKey& key) { textChanged(key); },
        }
    );
  }

  bool ViewerWindow::readsText(std::size_t page) const {
    return m_mode == Mode::Image
        || (m_mode == Mode::Pdf && page < m_pageText.size() && m_pageText[page] == PageText::Scanned);
  }

  TextKey ViewerWindow::textKey(std::size_t page) const {
    if (m_mode == Mode::Image) {
      return {.path = m_photo.path.string(), .version = m_photo.version, .page = 0};
    }
    return {.path = m_path.string(), .version = m_identity, .page = page, .turn = m_model.turns().of(page)};
  }

  const PageResult* ViewerWindow::pageText(std::size_t page) const {
    if (!m_reader || !m_text.settings.selectInViewer || !readsText(page)) {
      return nullptr;
    }
    const PageResult* result = m_text.cache.peek(textKey(page));
    return result != nullptr && result->width != 0 ? result : nullptr;
  }

  float ViewerWindow::textScaleOf(std::size_t page, const PageResult& result) const {
    if (m_mode == Mode::Image) {
      return 1.0F;
    }
    const RectF box = m_model.pageBox(page);
    return static_cast<float>(result.width) * m_model.zoom() / (box.x1 - box.x0);
  }

  void ViewerWindow::updateTextShown() {
    if (!m_reader) {
      return;
    }
    std::vector<TextKey> shown;
    if (m_onScreen && m_text.settings.selectInViewer) {
      if (m_mode == Mode::Image) {
        if (m_photo.path == m_path && m_photo.width > 0.0F) {
          shown.push_back(textKey(0));
          if (const PageResult* read = m_text.cache.peek(shown.back()); read != nullptr && read->done) {
            m_textPixels = {};
          }
        }
      } else if (m_mode == Mode::Pdf && m_scroll != nullptr && m_helper && !m_pageText.empty()) {
        const float top = m_scroll->scrollOffset();
        const auto [first, last] = m_model.visiblePages(top, top + m_scroll->height());
        const std::size_t current = currentPage();
        for (std::size_t i = first; i <= last && i < m_pageText.size(); ++i) {
          if (m_pageText[i] == PageText::Unasked) {
            askPageText(i);
          } else if (m_pageText[i] == PageText::Scanned) {
            shown.insert(i == current ? shown.begin() : shown.end(), textKey(i));
          }
        }
      }
    }
    m_reader->show(std::move(shown));
    updateTextButton();
  }

  void ViewerWindow::textMoved() {
    if (m_reader) {
      m_reader->moved();
    }
  }

  void ViewerWindow::textChanged(const TextKey& key) {
    if (m_mode == Mode::Image && key == textKey(0)) {
      const PageResult* result = m_text.cache.peek(key);
      if (result != nullptr && result->done) {
        m_textPixels = {};
      }
      if (result == nullptr && m_selection && m_selection->words) {
        clearSelection();
      }
      placePhotoText();
      markPhotoText();
    } else if (m_mode == Mode::Pdf && key.path == m_path.string()) {
      if (m_text.cache.peek(key) == nullptr && m_selection && m_selection->words && m_selection->page == key.page) {
        clearSelection();
      }
      fillMarks(key.page);
      // Read only now: a drag went over it before.
      if (Selection::Part* part = m_selection && !flows() ? m_selection->partOn(key.page) : nullptr;
          part != nullptr && pageText(key.page) != nullptr) {
        part->known = false;
        if (!m_selectPending) {
          selectNext();
        }
      }
      if (m_scanSpoken.done && key.page == m_scanSpoken.page) {
        DeferredCall::callLaterIfAlive(m_alive, [this] { scanRead(false); });
      }
    } else {
      return;
    }
    updateTextButton();
    m_window.input().syncPointerHover();
    m_window.invalidate();
  }

  void ViewerWindow::pressSelect(std::size_t page, float x, float y, std::uint32_t time) {
    float reach = 4.0F;
    if (const PageResult* result = m_mode == Mode::Image ? pageText(page) : nullptr) {
      reach *= static_cast<float>(result->width) / m_photoNode->width();
    }
    // Presses within 400 ms and 4 points of the last one count up: glyphs, words, lines, then glyphs again.
    const bool again = m_lastClick.count > 0 && time - m_lastClick.time <= 400 && page == m_lastClick.page &&
                       std::abs(x - m_lastClick.x) <= reach && std::abs(y - m_lastClick.y) <= reach;
    m_lastClick = {.time = time, .page = page, .x = x, .y = y, .count = again ? m_lastClick.count % 3 + 1 : 1};
    beginSelect(page, x, y);
    if (m_lastClick.count > 1) {
      m_selection->unit = m_lastClick.count == 2 ? preview::kSelectWord : preview::kSelectLine;
    }
    if (m_lastClick.count > 1 || readsText(page)) {
      requestSelect();
    }
  }

  void ViewerWindow::showReadSelection(const PageResult& result, const picture_text::Range& range) {
    Selection& s = *m_selection;
    s.words = range;
    s.own = picture_text::textOf(result.lines, range, m_text.settings.keepLineBreaks);
    s.join();
    const float scale = 1.0F / textScaleOf(s.page, result);
    for (picture_text::Quad quad : picture_text::outlines(result.lines, range)) {
      for (picture_text::Point& p : quad) {
        p = {p.x * scale, p.y * scale};
      }
      s.rects.push_back(boxAround(quad));
      s.quads.push_back(quad);
    }
  }

  void ViewerWindow::selectReadPart(std::size_t page, Selection::Part& part) {
    part.rects.clear();
    part.text.clear();
    const PageResult* result = pageText(page);
    if (const auto all = result != nullptr ? picture_text::everything(result->lines) : std::nullopt) {
      const float scale = textScaleOf(page, *result);
      const auto word = [&](const std::optional<annot::Point>& at, const picture_text::Position& end) {
        return at ? picture_text::wordNear(result->lines, {at->x * scale, at->y * scale}).value_or(end) : end;
      };
      const auto range = picture_text::between(result->lines, word(part.from, all->first), word(part.to, all->last),
                                               m_selection->unit == preview::kSelectLine ? picture_text::Unit::Line : picture_text::Unit::Word);
      part.text = picture_text::textOf(result->lines, range, m_text.settings.keepLineBreaks);
      for (picture_text::Quad quad : picture_text::outlines(result->lines, range)) {
        for (picture_text::Point& p : quad) {
          p = {p.x / scale, p.y / scale};
        }
        part.rects.push_back(boxAround(quad));
      }
    }
    m_selection->join();
    fillMarks(page);
    m_window.invalidate();
  }

  void ViewerWindow::selectRead() {
    Selection& s = *m_selection;
    s.words.reset();
    s.quads.clear();
    s.rects.clear();
    s.own.clear();
    s.join();
    const std::size_t page = s.page;
    if (const PageResult* result = pageText(page)) {
      const float scale = textScaleOf(page, *result);
      const float slop = m_mode == Mode::Image
          ? kDragSlop * static_cast<float>(result->width) / m_photoNode->width()
          : kDragSlop;
      const bool glyphs = s.unit == preview::kSelectGlyph;
      // Read text is selected by words: a drag takes the nearest ones, a click alone nothing.
      if (!glyphs || s.over != 0 || std::hypot(s.x1 - s.x0, s.y1 - s.y0) > slop) {
        const picture_text::Point from{s.x0 * scale, s.y0 * scale};
        const picture_text::Point to{s.x1 * scale, s.y1 * scale};
        const auto anchor = glyphs ? picture_text::wordNear(result->lines, from)
                                   : picture_text::wordAt(result->lines, from);
        auto focus = picture_text::wordNear(result->lines, to);
        if (const auto all = s.over != 0 ? picture_text::everything(result->lines) : std::nullopt) {
          focus = s.over > 0 ? all->last : all->first;
        }
        if (anchor && focus) {
          const auto unit = s.unit == preview::kSelectLine ? picture_text::Unit::Line : picture_text::Unit::Word;
          showReadSelection(*result, picture_text::between(result->lines, *anchor, *focus, unit));
        }
      }
    }
    refreshSelection(page);
    if (!m_hideDrag && !m_selectPending) {
      selectNext();
    }
  }

  void ViewerWindow::refreshSelection(std::size_t page) {
    if (m_mode == Mode::Image) {
      markPhotoText();
    } else {
      fillMarks(page);
    }
    m_window.invalidate();
  }

  void ViewerWindow::clearSelection() {
    if (!m_selection) {
      return;
    }
    const Selection was = *std::exchange(m_selection, std::nullopt);
    m_selecting = false;
    for (const auto& [page, part] : was.more) {
      refreshSelection(page);
    }
    refreshSelection(was.page);
  }

  bool ViewerWindow::selectionMenu(std::size_t page, float x, float y) {
    enum : std::int32_t { kCopy = 1, kSearch, kReadAloud, kCopyAll };
    const PageResult* result = pageText(page);
    if (!offersText(result)) {
      return false;
    }
    std::vector<ContextMenuControlEntry> entries;
    // Taken now: the document may show another picture by the time the entry is chosen.
    std::string selected = m_selection ? m_selection->text : std::string{};
    const bool some = !selected.empty();
    if (const auto* copy = m_window.commands().find("edit.copy")) {
      entries.push_back({.id = kCopy, .label = copy->label,
                         .shortcut = copy->shortcut ? keyChordDisplayLabel(*copy->shortcut) : std::string{},
                         .enabled = some, .glyph = "copy"});
    }
    entries.push_back({.id = kSearch, .label = i18n::tr("desk.text.search-web"), .enabled = some, .glyph = "search"});
    entries.push_back({.id = kReadAloud, .label = i18n::tr("desk.text.read-aloud"), .enabled = some, .glyph = "volume"});
    entries.push_back({.separator = true});
    entries.push_back({.id = kCopyAll, .label = i18n::tr("viewer.text.copy-all"), .glyph = "text-recognition"});
    std::string all = picture_text::joined(result->lines, m_text.settings.keepLineBreaks);
    std::string missing = result->missing.empty() ? std::string{} : result->missing.front();
    m_window.openContextMenu(
        std::move(entries), x, y,
        [this, alive = std::weak_ptr<bool>(m_alive), selected = std::move(selected), all = std::move(all),
         missing = std::move(missing)](std::int32_t id) {
          if (alive.expired()) {
            return;
          }
          if (id == kCopy) {
            m_window.commands().run("edit.copy");
          } else if (id == kSearch || id == kReadAloud) {
            sendToShell(id == kReadAloud, selected);
          } else if (id == kCopyAll) {
            if (TextClipboard* clipboard = Input::textClipboard(); clipboard != nullptr && !all.empty()) {
              clipboard->setClipboardText(all);
            }
            offerScript(missing, !all.empty());
          }
        }
    );
    return true;
  }

  void ViewerWindow::offerScript(const std::string& model, bool foundText) {
    if (m_text.client != nullptr && m_toast && !model.empty()) {
      script_notice::offer(*m_text.client, model, {}, foundText ? std::string{} : i18n::tr("desk.text.none"), m_alive, m_toast);
    }
  }

  void ViewerWindow::sendToShell(bool readAloud, const std::string& text) {
    const auto done = [this, readAloud, alive = std::weak_ptr<bool>(m_alive)](bool sent) {
      if (!alive.expired() && !sent && m_toast) {
        m_toast(i18n::tr(readAloud ? "desk.text.read-failed" : "desk.text.search-failed"), {}, {});
      }
    };
    if (m_text.shell == nullptr) {
      done(false);
    } else if (readAloud) {
      m_text.shell->readText(text, done);
    } else {
      // The token names the browser that the shell starts, so that its window comes to the front.
      m_text.shell->searchWeb(text, m_window.activationToken(app_launch::appIdForUri("https://")), done);
    }
  }

  std::optional<annot::Point> ViewerWindow::photoPixel(float sceneX, float sceneY) const {
    const PageResult* result = pageText(0);
    if (result == nullptr || m_photoNode == nullptr) {
      return std::nullopt;
    }
    float x = 0.0F;
    float y = 0.0F;
    // The place also outside the picture: a drag goes on there.
    (void)Node::mapFromScene(m_photoNode, sceneX, sceneY, x, y);
    const float scale = static_cast<float>(result->width) / m_photoNode->width();
    return annot::Point{x * scale, y * scale};
  }

  void ViewerWindow::photoPress(const InputArea::PointerData& data) {
    if (data.button != BTN_LEFT) {
      return;
    }
    const auto at = photoPixel(data.sceneX, data.sceneY);
    if (data.pressed) {
      if (at) {
        m_photoPanned = false;
        pressSelect(0, at->x, at->y, data.time);
      }
    } else if (std::exchange(m_selecting, false) && at) {
      updateSelect(at->x, at->y);
    }
  }

  void ViewerWindow::addPhotoText(ZoomArea& canvas) {
    if (!m_reader) {
      return;
    }
    const auto layer = [&canvas] {
      auto node = ui::node({.participatesInLayout = false});
      return canvas.addChild(std::move(node));
    };
    m_photoMarks = layer();
    m_photoHits = layer();
    canvas.setAcceptedButtons(InputArea::buttonMask({BTN_LEFT, BTN_MIDDLE, BTN_RIGHT}));
    canvas.setOnClick([this](const InputArea::PointerData& d) {
      if (d.button == BTN_RIGHT) {
        (void)selectionMenu(0, d.sceneX, d.sceneY); // also with no line to click: Copy All Text
      } else if (d.button == BTN_LEFT && !std::exchange(m_photoPanned, false)) {
        clearSelection();
      }
    });
  }

  void ViewerWindow::placePhotoText() {
    if (m_photoHits == nullptr || m_photoMarks == nullptr || m_photoNode == nullptr) {
      return;
    }
    for (Node* layer : {m_photoMarks, m_photoHits}) {
      layer->setPosition(m_photoNode->x(), m_photoNode->y());
      layer->setFrameSize(m_photoNode->width(), m_photoNode->height());
    }
    const PageResult* result = pageText(0);
    const std::size_t count = result != nullptr ? result->lines.size() : 0;
    // Areas are only added and hidden: a drag holds on to the one it began on while lines arrive.
    while (m_photoLines.size() < count) {
      auto area = ui::inputArea({.cursorShape = ::CursorShape::Text});
      area->setParticipatesInLayout(false);
      area->setAcceptedButtons(InputArea::buttonMask({BTN_LEFT, BTN_RIGHT}));
      area->setOnEnter([this](const InputArea::PointerData&) { showPhotoArrows(true); });
      area->setOnLeave([this] { showPhotoArrows(false); });
      area->setOnPress([this](const InputArea::PointerData& d) { photoPress(d); });
      area->setOnMotion([this](const InputArea::PointerData& d) {
        if (const auto at = m_selecting ? photoPixel(d.sceneX, d.sceneY) : std::nullopt) {
          updateSelect(at->x, at->y);
        }
      });
      area->setOnClick([this](const InputArea::PointerData& d) {
        if (d.button == BTN_RIGHT) {
          selectionMenu(0, d.sceneX, d.sceneY);
        }
      });
      m_photoLines.push_back(static_cast<InputArea*>(m_photoHits->addChild(std::move(area))));
    }
    for (std::size_t i = 0; i < m_photoLines.size(); ++i) {
      InputArea* area = m_photoLines[i];
      const bool selectable = i < count && !result->lines[i].words.empty();
      area->setVisible(selectable);
      if (selectable) {
        const picture_text::Turned t =
            picture_text::turned(result->lines[i].quad, m_photoNode->width() / static_cast<float>(result->width));
        area->setPosition(t.x, t.y);
        area->setFrameSize(t.width, t.height);
        area->setRotation(t.radians);
      }
    }
  }

  void ViewerWindow::markPhotoText() {
    if (m_photoMarks == nullptr || m_photoNode == nullptr) {
      return;
    }
    while (!m_photoMarks->children().empty()) {
      (void)m_photoMarks->removeChild(m_photoMarks->children().back().get());
    }
    const PageResult* result = pageText(0);
    if (result == nullptr) {
      return;
    }
    const float scale = m_photoNode->width() / static_cast<float>(result->width);
    const float radius = Style::scaledRadius(Tokens::radiusR4, m_window.uiScale());
    if (m_showText) {
      for (const picture_text::Line& line : result->lines) {
        if (!line.text.empty()) {
          markQuad(*m_photoMarks, line.quad, scale, kFoundOpacity, radius);
        }
      }
    }
    if (m_selection && m_selection->words) {
      for (const picture_text::Quad& quad : m_selection->quads) {
        markQuad(*m_photoMarks, quad, scale, m_showText ? kSelectedOverFoundOpacity : kSelectedOpacity, radius);
      }
    }
  }

  void ViewerWindow::markReadPage(Node& layer, std::size_t page) {
    const float zoom = m_model.zoom();
    const float radius = Style::scaledRadius(Tokens::radiusR4, m_window.uiScale());
    if (const PageResult* result = m_showText ? pageText(page) : nullptr) {
      const float scale = zoom / textScaleOf(page, *result);
      for (const picture_text::Line& line : result->lines) {
        if (!line.text.empty()) {
          markQuad(layer, line.quad, scale, kFoundOpacity, radius);
        }
      }
    }
    if (m_selection && m_selection->words && m_selection->page == page) {
      for (const picture_text::Quad& quad : m_selection->quads) {
        markQuad(layer, quad, zoom, m_showText ? kSelectedOverFoundOpacity : kSelectedOpacity, radius);
      }
    }
  }

  void ViewerWindow::addTextButton(Renderer& renderer, Node& content) {
    if (!m_reader) {
      return;
    }
    const float s = m_window.uiScale();
    auto button = ui::button({.out = &m_textButton, .text = i18n::tr("viewer.text.show"),
                              .glyph = std::string("text-recognition"), .glyphSize = Tokens::sizeSymbolInline * s,
                              .variant = ButtonVariant::Default, .customPalette = photoButtonPalette(),
                              .radius = Style::scaledRadius(Tokens::radiusR8, s), .height = Tokens::sizeControlM * s,
                              .participatesInLayout = false, .onClick = [this] { toggleShowText(); }});
    button->setSelected(m_showText);
    const LayoutSize size = button->measure(renderer, {});
    button->arrange(renderer, {.x = 0.0F, .y = 0.0F, .width = size.width, .height = size.height});
    m_textButtonWidth = size.width;
    content.addChild(std::move(button));
    placeTextButton();
    updateTextButton();
  }

  void ViewerWindow::placeTextButton() {
    if (m_textButton == nullptr) {
      return;
    }
    const float s = m_window.uiScale();
    const float pad = Tokens::spaceP16 * s;
    m_textButton->setPosition(m_areaWidth - m_textButtonWidth - pad, m_areaHeight - barSpace(false) - Tokens::sizeControlM * s - pad);
  }

  // Shown while something on screen has text.
  void ViewerWindow::updateTextButton() {
    if (m_textButton == nullptr) {
      return;
    }
    const bool found = std::ranges::any_of(pagesOnScreen(), [this](std::size_t i) { return offersText(pageText(i)); });
    if (m_textButton->visible() != found) {
      m_textButton->setVisible(found);
      m_window.invalidate();
    }
  }

  std::vector<std::size_t> ViewerWindow::pagesOnScreen() const {
    std::vector<std::size_t> pages;
    if (m_mode == Mode::Image) {
      pages.push_back(0);
    } else if (m_mode == Mode::Pdf && m_scroll != nullptr && !m_pageText.empty()) {
      const float top = m_scroll->scrollOffset();
      const auto [first, last] = m_model.visiblePages(top, top + m_scroll->height());
      for (std::size_t i = first; i <= last && i < m_pageText.size(); ++i) {
        pages.push_back(i);
      }
    }
    return pages;
  }

  void ViewerWindow::textDropped(const std::vector<TextKey>& keys) {
    for (const TextKey& key : keys) {
      textChanged(key);
    }
    textMoved(); // asked for anew once at rest
  }

  void ViewerWindow::toggleShowText() {
    if (!m_showText) {
      // Text in a script that is not here cannot be marked: the notice says so, beside the marks of the rest.
      std::string missing;
      bool text = false;
      for (const std::size_t i : pagesOnScreen()) {
        const PageResult* result = pageText(i);
        text = text || hasText(result);
        if (missing.empty() && result != nullptr && !result->missing.empty()) {
          missing = result->missing.front();
        }
      }
      offerScript(missing, text);
      if (!text && !missing.empty()) {
        return;
      }
    }
    m_showText = !m_showText;
    if (m_textButton != nullptr) {
      m_textButton->setSelected(m_showText);
    }
    markPhotoText();
    for (std::size_t i = 0; i < m_markLayers.size(); ++i) {
      fillMarks(i);
    }
    m_window.invalidate();
  }

  void ViewerWindow::textSettingsChanged() {
    if (!m_text.settings.selectInViewer) {
      if (m_selection && m_selection->words) {
        clearSelection();
      }
      m_showText = false;
      if (m_textButton != nullptr) {
        m_textButton->setSelected(false);
      }
    }
    updateTextShown();
    placePhotoText();
    markPhotoText();
    for (std::size_t i = 0; i < m_markLayers.size(); ++i) {
      fillMarks(i);
    }
    updateTextButton();
    m_window.invalidate();
  }

} // namespace viewer
