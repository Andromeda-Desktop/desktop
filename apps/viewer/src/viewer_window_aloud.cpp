#include "viewer_window.h"

#include "aloud.h"
#include "app/app_window.h"
#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "app/state_store.h"
#include "i18n/i18n.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/controls/scroll_view.h"
#include "ui/files/file_format.h"
#include "platform/input_events.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>

// Reading a document aloud: where it begins, its buttons, and the words marked as they are spoken.
namespace viewer {

  namespace {
    constexpr std::array kRates{0.75, 1.0, 1.25, 1.5, 1.75, 2.0};
    constexpr std::chrono::seconds kScanWait{20}; // for the words of a page that is a picture

    std::string rateText(double rate) { return std::format("{:g}×", rate); }

    std::string languageName(const std::string& tag) {
      static constexpr std::array kNames{"en", "ne", "hi", "ar", "bn", "el", "gu", "he", "ja", "kn", "ko", "ml", "my", "or", "pa", "ru", "si", "ta", "te", "th", "zh"};
      return i18n::tr(std::ranges::contains(kNames, tag) ? "viewer.aloud.language." + tag : std::string("viewer.aloud.language.other"));
    }

    // The lines of a picture that was read, as paragraphs. `area` puts a part of the picture on the page.
    spoken::Texts scanned(const PageResult& result, std::size_t page, const std::function<RectF(const RectF&)>& area) {
      spoken::Texts out;
      std::optional<std::uint32_t> block;
      for (const picture_text::Line& line : result.lines) {
        if (line.text.empty()) {
          continue;
        }
        if (block != line.block) {
          block = line.block;
          out.emplace_back();
        } else if (out.back().text.ends_with('-')) {
          out.back().text.pop_back();
          if (!out.back().words.empty()) {
            out.back().words.back().end = std::min(out.back().words.back().end, out.back().text.size());
          }
        } else {
          out.back().text += ' ';
        }
        spoken::Text& text = out.back();
        for (const picture_text::Word& word : line.words) {
          RectF box{word.quad[0].x, word.quad[0].y, word.quad[0].x, word.quad[0].y};
          for (const picture_text::Point& p : word.quad) {
            box = {std::min(box.x0, p.x), std::min(box.y0, p.y), std::max(box.x1, p.x), std::max(box.y1, p.y)};
          }
          text.words.push_back({.start = text.text.size() + word.start, .end = text.text.size() + word.end, .page = page, .area = area(box)});
        }
        text.text += line.text;
      }
      return out;
    }
  } // namespace

  void ViewerWindow::readAloud() {
    if (m_mode != Mode::Pdf || m_text.speech == nullptr || (m_scroll == nullptr && !flows()) || arranging()) {
      return;
    }
    if (m_aloud && m_aloud->state() != Aloud::State::Off) {
      endAloud();
      return;
    }
    if (m_selection && !m_selection->text.empty()) {
      const Selection& s = *m_selection;
      const auto [page, rects] = s.first();
      const RectF first = rects->empty() ? RectF{s.x0, s.y0, s.x0, s.y0} : rects->front();
      if (!s.words) {
        readAloudFrom(page, {first.x0 + 1.0F, (first.y0 + first.y1) / 2.0F});
        return;
      }
    }
    if (flows()) {
      const FlowView::Place at = m_flow->top();
      beginAloud(at.page, [at](const spoken::Texts& texts) { return spoken::nearest(texts, at.area.x0 + 1.0F, (at.area.y0 + std::min(at.area.y1, at.area.y0 + 12.0F)) / 2.0F); });
      return;
    }
    const float top = m_scroll->scrollOffset();
    const std::size_t page = m_model.pageAt(top + 1.0F);
    const float in = (top - m_model.pageBox(page).y0) / std::max(0.01F, m_model.zoom());
    beginAloud(page, in <= 0.0F || m_model.turns().of(page) != 0
                         ? Aloud::Find{}
                         : [in](const spoken::Texts& texts) { return spoken::below(texts, in); });
  }

  void ViewerWindow::readAloudFrom(std::size_t page, const annot::Point& at) {
    const annot::Point in = toFile(page, at);
    beginAloud(page, [in](const spoken::Texts& texts) { return spoken::nearest(texts, in.x, in.y); });
  }

  bool ViewerWindow::canReadAloud() const { return m_mode == Mode::Pdf && m_text.speech != nullptr && !arranging(); }

  void ViewerWindow::beginAloud(std::size_t page, Aloud::Find find) {
    if (!m_aloud) {
      m_aloud = std::make_unique<Aloud>(Aloud::Host{
          .speech = m_text.speech,
          .pages = [this] { return m_model.pageCount(); },
          .read = [this](std::size_t of, std::function<void(std::optional<spoken::Texts>, bool)> done) { askSpoken(of, std::move(done)); },
          .scan = [this](std::size_t of, std::function<void(std::optional<spoken::Texts>)> done) { scanSpoken(of, std::move(done)); },
          .changed = [this] { refreshBars(); },
          .moved = [this] { aloudMoved(); },
          .passed =
              [this](const std::string& language) {
                if (m_toast) {
                  m_toast(i18n::tr("viewer.aloud.passed", "language", languageName(language)), {}, {});
                }
              },
          .failed =
              [this] {
                if (m_toast) {
                  m_toast(i18n::tr("viewer.aloud.not-downloaded"), {}, {});
                }
              },
          .rate = [this] { return aloudRate(); },
      });
    }
    m_aloudAt.reset();
    m_aloud->start(page, std::move(find));
  }

  void ViewerWindow::endAloud() {
    m_scanSpoken = {};
    m_scanWait.stop();
    if (m_aloud) {
      m_aloud->stop();
    }
  }

  double ViewerWindow::aloudRate() const { return std::clamp(m_state.get<double>("/viewer/reading-rate", 1.0), 0.5, 3.0); }

  void ViewerWindow::askSpoken(std::size_t page, std::function<void(std::optional<spoken::Texts>, bool)> done) {
    if (!m_helper) {
      done(std::nullopt, false);
      return;
    }
    m_helper->request({.op = preview::op::Flow, .a = static_cast<std::uint32_t>(page)},
                      [this, page, done = std::move(done), generation = m_generation](const preview::HelperReply& reply) {
                        if (generation != m_generation) {
                          return;
                        }
                        if (reply.msg.op != preview::op::FlowReply) {
                          done(std::nullopt, false);
                          return;
                        }
                        auto texts = spoken::read(reply.data != nullptr ? reply.data->bytes() : std::span<const std::uint8_t>{}, reply.msg.b, page);
                        const bool picture = texts && texts->empty() && m_reader && (page >= m_pageText.size() || m_pageText[page] != PageText::Text);
                        done(std::move(texts), picture);
                      });
  }

  void ViewerWindow::scanSpoken(std::size_t page, std::function<void(std::optional<spoken::Texts>)> done) {
    if (!m_reader || !m_text.settings.selectInViewer) {
      done(std::nullopt);
      return;
    }
    // Only a page in view is read off its picture.
    if (m_scroll != nullptr) {
      const auto [first, last] = m_model.visiblePages(m_scroll->scrollOffset(), m_scroll->scrollOffset() + m_scroll->height());
      if (page < first || page > last) {
        goToPage(page);
      }
    }
    m_scanSpoken = {.page = page, .done = std::move(done)};
    m_scanWait.start(kScanWait, [this] { scanRead(true); });
    DeferredCall::callLaterIfAlive(m_alive, [this] { scanRead(false); });
  }

  void ViewerWindow::scanRead(bool late) {
    if (!m_scanSpoken.done) {
      return;
    }
    const std::size_t page = m_scanSpoken.page;
    const bool text = page < m_pageText.size() && m_pageText[page] == PageText::Text; // nothing that can be read aloud
    const PageResult* result = pageText(page);
    if (!late && !text && (result == nullptr || !result->done)) {
      return;
    }
    m_scanWait.stop();
    const auto done = std::exchange(m_scanSpoken, {}).done;
    if (result == nullptr || result->lines.empty()) {
      done(std::nullopt);
      return;
    }
    const float point = textScaleOf(page, *result) / std::max(0.01F, m_model.zoom()); // pixels of the picture to points of the page
    done(scanned(*result, page, [&](const RectF& r) { return toFile(page, RectF{r.x0 * point, r.y0 * point, r.x1 * point, r.y1 * point}); }));
  }

  void ViewerWindow::aloudMoved() {
    if (m_mode != Mode::Pdf || !m_aloud) {
      return;
    }
    const auto sentence = m_aloud->sentence();
    const auto word = m_aloud->word();
    std::vector<std::size_t> pages;
    for (const spoken::Word& one : sentence) {
      if (!std::ranges::contains(pages, one.page)) {
        pages.push_back(one.page);
      }
    }
    // The view goes along as long as what was spoken last is in it: one that was scrolled away stays where it is.
    if (!sentence.empty() && flows()) {
      const spoken::Word& at = word.empty() ? sentence.front() : word.front();
      if (!m_aloudAt || m_flow->inView({m_aloudAt->page, m_aloudAt->area})) {
        m_flow->show({at.page, at.area}, false);
      }
      m_aloudAt = ComparePlace{.page = at.page, .area = at.area};
    } else if (!sentence.empty() && m_scroll != nullptr && !arranging()) {
      const spoken::Word& at = word.empty() ? sentence.front() : word.front();
      if (!m_aloudAt || inView(m_aloudAt->page, m_aloudAt->area, 0.0F)) {
        if (!inView(at.page, at.area, Tokens::spaceP40 * m_window.uiScale())) {
          lookAt({.page = at.page, .area = at.area});
        }
      }
      m_aloudAt = ComparePlace{.page = at.page, .area = at.area};
    }
    for (const std::size_t page : std::exchange(m_aloudPages, pages)) {
      if (!std::ranges::contains(pages, page)) {
        pages.push_back(page);
      }
    }
    for (const std::size_t page : pages) {
      fillMarks(page);
    }
    m_window.invalidate();
  }

  bool ViewerWindow::inView(std::size_t page, const RectF& area, float margin) const {
    if (m_scroll == nullptr || page >= m_model.pageCount()) {
      return false;
    }
    const RectF at = fromFile(page, area);
    const float zoom = m_model.zoom();
    const float top = m_model.pageBox(page).y0 + at.y0 * zoom - m_scroll->scrollTarget();
    const float bottom = m_model.pageBox(page).y0 + at.y1 * zoom - m_scroll->scrollTarget();
    return (margin == 0.0F ? bottom > 0.0F : top >= 0.0F) && bottom + margin <= m_scroll->height() - (margin == 0.0F ? 0.0F : barSpace());
  }

  void ViewerWindow::drawAloud(Node& layer, std::size_t page) const {
    if (!m_aloud) {
      return;
    }
    const float s = m_window.uiScale();
    const float zoom = m_model.zoom();
    const auto mark = [&](std::span<const spoken::Word> words, float opacity, float grow) {
      for (const spoken::Line& line : spoken::lines(words)) {
        if (line.page != page) {
          continue;
        }
        const RectF at = fromFile(page, line.area);
        auto box = ui::box({.fill = colorSpecFromRole(ColorRole::Accent), .radius = 3.0F * s, .width = (at.x1 - at.x0) * zoom + 2.0F * grow,
                            .height = (at.y1 - at.y0) * zoom + 2.0F * grow, .opacity = opacity});
        box->setParticipatesInLayout(false);
        box->setPosition(at.x0 * zoom - grow, at.y0 * zoom - grow);
        layer.addChild(std::move(box));
      }
    };
    mark(m_aloud->sentence(), 0.16F, 2.0F * s);
    mark(m_aloud->word(), 0.38F, 1.0F * s);
  }

  bool ViewerWindow::aloudKey(const KeyboardEvent& event) {
    if (!m_aloud || m_aloud->state() == Aloud::State::Off || (event.modifiers & (KeyMod::Ctrl | KeyMod::Alt)) != 0) {
      return false;
    }
    if (m_aloud->state() == Aloud::State::Offer && wordOf(m_tool) == Word::Read && (event.sym == XKB_KEY_Return || event.sym == XKB_KEY_KP_Enter)) {
      m_aloud->download();
      return true;
    }
    if (!m_aloud->speaks()) {
      return false;
    }
    switch (event.sym) {
    case XKB_KEY_space:
      m_aloudAt.reset();
      m_aloud->togglePause();
      return true;
    // The pages go along by themselves: the arrows go by sentence.
    case XKB_KEY_Left:
    case XKB_KEY_Right:
      m_aloudAt.reset();
      m_aloud->skip(event.sym == XKB_KEY_Left ? -1 : 1);
      return true;
    default: return false;
    }
  }

  bool ViewerWindow::aloudShown() const { return m_aloud && m_aloud->state() != Aloud::State::Off; }

  void ViewerWindow::addAloudTools(Flex& bar, bool wide, float s) {
    const float side = Tokens::sizeControlM * s;
    // The press lands after the click: it builds this bar again.
    const auto later = [this](auto run) {
      return [this, run] { DeferredCall::callLaterIfAlive(m_alive, [this, run] {
                             if (m_aloud) {
                               run();
                             }
                           }); };
    };
    const auto button = [&](const char* glyph, const char* tip, auto run) {
      bar.addChild(ui::button({.glyph = std::string(glyph), .glyphSize = Tokens::sizeSymbol * s, .variant = ButtonVariant::Ghost, .tooltip = i18n::tr(tip),
                               .radius = side / 2.0F, .width = side, .height = side, .onClick = later(run)}));
    };
    const auto say = [&](std::string text) {
      auto row = ui::row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP12 * s});
      row->addChild(ui::label({.text = std::move(text), .fontSize = Style::fontSizeBody * s, .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1}));
      bar.addChild(std::move(row));
    };
    const auto close = [&] {
      bar.addChild(ui::button({.glyph = std::string("x"), .glyphSize = Tokens::sizeSymbolInline * s, .variant = ButtonVariant::Ghost,
                               .tooltip = i18n::tr("viewer.aloud.stop"), .radius = side / 2.0F, .width = side, .height = side, .onClick = later([this] { endAloud(); })}));
    };
    const std::string language = languageName(m_aloud->language());
    switch (m_aloud->state()) {
    case Aloud::State::Off: return;
    case Aloud::State::Offer:
      say(i18n::tr("viewer.aloud.offer", "language", language, "size", formatFileSize(m_aloud->voiceSize())));
      bar.addChild(ui::button({.text = i18n::tr("viewer.aloud.download"), .variant = ButtonVariant::Primary, .tooltip = m_aloud->credit(),
                               .radius = side / 2.0F, .height = side, .onClick = later([this] { m_aloud->download(); })}));
      close();
      return;
    case Aloud::State::Loading: {
      const std::uint64_t size = std::max<std::uint64_t>(1, m_aloud->voiceSize());
      say(i18n::tr("viewer.aloud.loading", "part", std::min<std::uint64_t>(100, m_aloud->voiceLoaded() * 100 / size)));
      close();
      return;
    }
    case Aloud::State::Silent:
      say([&] {
        switch (m_aloud->why()) {
        case Aloud::Why::NoText: return i18n::tr("viewer.aloud.no-text");
        case Aloud::Why::NoVoice: return i18n::tr("viewer.aloud.no-voice", "language", language);
        case Aloud::Why::NoSpeech: return i18n::tr("viewer.aloud.no-speech");
        case Aloud::Why::Failed: return i18n::tr("viewer.aloud.failed");
        }
        return std::string{};
      }());
      close();
      return;
    case Aloud::State::Starting:
    case Aloud::State::Speaking:
    case Aloud::State::Paused: break;
    }
    const bool held = m_aloud->state() == Aloud::State::Paused;
    const auto skip = [this](int by) {
      m_aloudAt.reset(); // the view goes there, wherever it is
      m_aloud->skip(by);
    };
    button("player-skip-back", "viewer.aloud.back", [skip] { skip(-1); });
    button(held ? "player-play" : "player-pause", held ? "viewer.aloud.resume" : "viewer.aloud.pause", [this, held] {
      if (held) {
        m_aloudAt.reset();
      }
      m_aloud->togglePause();
    });
    button("player-skip-forward", "viewer.aloud.ahead", [skip] { skip(1); });
    if (wide) {
      bar.addChild(ui::button({.out = &m_rateButton, .text = rateText(aloudRate()), .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("viewer.aloud.speed"),
                               .radius = side / 2.0F, .height = side, .onClick = later([this] { rateMenu(); })}));
    }
    close();
  }

  void ViewerWindow::rateMenu() {
    if (m_rateButton == nullptr) {
      return;
    }
    std::vector<ContextMenuControlEntry> entries;
    for (std::size_t i = 0; i < kRates.size(); ++i) {
      entries.push_back({.id = static_cast<std::int32_t>(i), .label = rateText(kRates[i]), .radio = true, .toggleState = std::abs(kRates[i] - aloudRate()) < 0.01 ? 1 : 0});
    }
    float x = 0.0F;
    float y = 0.0F;
    Node::mapToScene(m_rateButton, 0.0F, 0.0F, x, y);
    m_window.openContextMenu(std::move(entries), x, y, [this, alive = std::weak_ptr<bool>(m_alive)](std::int32_t id) {
      if (alive.expired() || id < 0 || static_cast<std::size_t>(id) >= kRates.size()) {
        return;
      }
      m_state.set("/viewer/reading-rate", kRates[static_cast<std::size_t>(id)]);
      if (m_aloud) {
        m_aloud->rateChanged();
      }
      refreshBars();
    }, AppWindow::ContextMenuOrigin::PopupButton);
  }

} // namespace viewer
