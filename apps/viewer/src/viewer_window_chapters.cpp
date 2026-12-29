#include "viewer_window.h"

#include "app/app_window.h"
#include "chapters_view.h"
#include "i18n/i18n.h"
#include "ui/controls/scroll_view.h"
#include "ui/style.h"

#include <algorithm>
#include <cctype>
#include <cstring>

// The document's chapters: where they go, and what a new one is called.
namespace viewer {

  namespace {
    // How far from the top of the view a chapter stands when it was gone to.
    constexpr float kUnderTop = 16.0F;

    // A line that can be the name of a chapter: no sentence, and not half of one.
    std::string nameOf(const std::string& text) {
      std::string line = text.substr(0, text.find('\n'));
      while (!line.empty() && (line.back() == ' ' || line.back() == '\r')) {
        line.pop_back();
      }
      const auto letters = std::ranges::count_if(line, [](char c) { return static_cast<unsigned char>(c) >= 0x80 || std::isalpha(static_cast<unsigned char>(c)) != 0; });
      return letters < 2 || line.size() > 160 || line.back() == '.' || line.back() == ',' || line.ends_with("।") ? std::string{} : line;
    }
  } // namespace

  void ViewerWindow::enterChapters() {
    m_chapters = std::make_unique<ChaptersView>(ChaptersView::Host{
        .window = &m_window,
        .helper = [this] { return m_helper.get(); },
        .pages = [this] { return m_model.pageCount(); },
        .change =
            [this](std::vector<std::uint8_t> list, std::function<void(bool)> done) {
              change({.msg = {.op = preview::op::OutlineSet}, .body = std::move(list)}, [done](std::uint32_t) { done(true); }, [done](std::uint32_t) { done(false); });
            },
        .go =
            [this](const Chapter& chapter) {
              goTo(chapter);
              m_window.sidebarChosen();
            },
        .here = [this](std::function<void(Chapter)> then) { chapterHere(std::move(then)); },
        .toast =
            [this](std::string text, bool undoes) {
              if (!m_toast) {
                return;
              }
              m_toast(std::move(text), undoes ? i18n::tr("viewer.commands.undo") : std::string{}, undoes ? std::function<void()>([this, alive = std::weak_ptr<bool>(m_alive)] {
                if (!alive.expired()) {
                  undo();
                }
              }) : std::function<void()>{});
            }});
    m_chapters->ask();
  }

  bool ViewerWindow::hasChapters() const { return m_chapters && (m_model.pageCount() > 1 || !m_chapters->all().empty()); }

  void ViewerWindow::goTo(const Chapter& chapter) {
    if (!chapter.page) {
      return;
    }
    const std::size_t page = std::min(*chapter.page, m_model.pageCount() - 1);
    if (flows() && chapter.down >= 0.0F) {
      m_flow->show({.page = page, .area = {0.0F, chapter.down, 0.0F, chapter.down + 1.0F}}, true);
      return;
    }
    if (chapter.down < 0.0F || m_scroll == nullptr) {
      goToPage(page);
      return;
    }
    const RectF at = fromFile(page, {0.0F, chapter.down, 0.0F, chapter.down});
    const bool lies = m_model.turns().of(page) % 2 == 1; // down the page is across the view
    m_scroll->glideTo(std::max(m_model.pageBox(page).y0, m_model.pageBox(page).y0 + (lies ? 0.0F : at.y0 * m_model.zoom()) - kUnderTop * m_window.uiScale()));
    onScroll();
  }

  std::pair<std::size_t, float> ViewerWindow::readingAt() const {
    if (flows()) {
      return flowPlace();
    }
    if (arranging() || m_scroll == nullptr) {
      return {currentPage(), 1e6F};
    }
    const float y = m_scroll->scrollOffset() + 2.0F * kUnderTop * m_window.uiScale();
    const std::size_t page = m_model.pageAt(y);
    const float in = std::max(0.0F, (y - m_model.pageBox(page).y0) / std::max(0.01F, m_model.zoom()));
    const int turn = m_model.turns().of(page);
    return {page, turn % 2 == 1 ? 1e6F : toFile(page, {0.0F, in, 0.0F, in}).y0};
  }

  void ViewerWindow::addChapter() {
    if (m_mode != Mode::Pdf || !m_chapters) {
      return;
    }
    setSidebarView(SidebarView::Outline);
    m_chapters->add();
  }

  void ViewerWindow::findChapters() {
    if (m_mode != Mode::Pdf || !m_chapters) {
      return;
    }
    setSidebarView(SidebarView::Outline);
    m_chapters->find(true);
  }

  void ViewerWindow::chapterHere(std::function<void(Chapter)> then) {
    auto [page, down] = readingAt();
    if (m_selection && !m_selection->text.empty() && !m_selection->first().second->empty()) {
      const auto [first, rects] = m_selection->first();
      const auto top = std::ranges::min_element(*rects, {}, &RectF::y0);
      std::string text = m_selection->text;
      std::ranges::replace(text, '\n', ' ');
      then({.page = first, .down = toFile(first, *top).y0, .title = std::move(text)});
      return;
    }
    Chapter here{.page = page, .down = down < 1e6F ? down : -1.0F, .title = i18n::tr("viewer.sidebar.page", "number", page + 1)};
    if (here.down < 0.0F || !m_helper) {
      then(std::move(here));
      return;
    }
    // The first line in view, when it can be a name.
    const PageSize size = fileSize(page);
    const float from = std::max(0.0F, here.down - kUnderTop / std::max(0.01F, m_model.zoom()));
    const RectF area{0.0F, from, size.width, std::min(size.height, from + size.height * 0.12F)};
    std::vector<std::uint8_t> payload(sizeof(area));
    std::memcpy(payload.data(), &area, sizeof(area));
    m_helper->request({.op = preview::op::Select, .a = static_cast<std::uint32_t>(page), .b = preview::kSelectLine}, payload,
                      [this, here, then = std::move(then), generation = m_generation](const preview::HelperReply& reply) mutable {
                        if (generation != m_generation) {
                          return;
                        }
                        if (reply.msg.op == preview::op::SelectReply && reply.data != nullptr && reply.msg.b > 0) {
                          const auto bytes = reply.data->bytes();
                          const std::size_t text = static_cast<std::size_t>(reply.msg.b) * sizeof(RectF);
                          if (text + reply.msg.a <= bytes.size()) {
                            if (auto name = nameOf(std::string(reinterpret_cast<const char*>(bytes.data()) + text, reply.msg.a)); !name.empty()) {
                              RectF first;
                              std::memcpy(&first, bytes.data(), sizeof(first));
                              here.title = std::move(name);
                              here.down = first.y0;
                            }
                          }
                        }
                        then(std::move(here));
                      });
  }

} // namespace viewer
