#include "viewer_window.h"

#include "app/app_loop.h"
#include "app/app_window.h"
#include "core/log.h"

#include <algorithm>
#include <cstring>

// The Pages view in the window, and what the window keeps by page when pages come, go or move.
namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");
  }

  PageSize ViewerWindow::fileSize(std::size_t page) const {
    PageSize size = m_model.pageSize(page);
    if (m_model.turns().of(page) % 2 == 1) {
      std::swap(size.width, size.height);
    }
    return size;
  }

  void ViewerWindow::enterPages() {
    m_pagesView = std::make_unique<PagesView>(PagesView::Host{
        .loop = &m_loop, .window = &m_window, .helper = [this] { return m_helper.get(); },
        .size = [this](std::size_t page) { return page < m_model.pageCount() ? fileSize(page) : PageSize{612.0F, 792.0F}; },
        .change =
            [this](preview::HelperMsg msg, std::vector<std::uint8_t> body, std::shared_ptr<preview::SharedFd> fd,
                   std::function<void(std::uint32_t)> done, std::function<void()> refused) {
              change({.msg = msg, .body = std::move(body), .fd = std::move(fd)}, std::move(done),
                     [refused = std::move(refused)](std::uint32_t) {
                       if (refused) {
                         refused();
                       }
                     });
            },
        .read =
            [this](std::size_t page) {
              m_pagesView->stand(page);
              setWord(Word::Read);
            },
        .bars = [this] { refreshBars(); }, .sidebar = [this] { rebuild(kSidebar); },
        .toast =
            [this](std::string text, std::string action, std::function<void()> run) {
              if (m_toast) {
                m_toast(std::move(text), std::move(action), std::move(run));
              }
            },
        .others = [this] { return m_otherPdfs ? m_otherPdfs() : std::vector<OpenPdf>{}; },
        .chooser = [this] { return m_chooser ? m_chooser() : nullptr; }, .chapters = [this] { return chapters(); }, .path = m_path});
  }

  // The outline's first level that has more than one entry: a book often stands under its own title.
  std::vector<PageSplit::Chapter> ViewerWindow::chapters() const {
    std::vector<PageSplit::Chapter> out;
    for (std::uint32_t depth = 0; depth < 3 && out.size() < 2; ++depth) {
      out.clear();
      for (const OutlineEntry& entry : m_outline) {
        if (entry.depth == depth && entry.page) {
          out.push_back({.title = entry.title, .page = *entry.page});
        }
      }
    }
    return out;
  }

  OpenPdf ViewerWindow::asOpenPdf() {
    return {.name = title(), .path = m_path,
            .copy = [this, alive = std::weak_ptr<bool>(m_alive)](std::function<void(std::shared_ptr<preview::SharedFd>)> ready) {
              if (!alive.expired()) {
                openCopy(std::move(ready));
              }
            }};
  }

  void ViewerWindow::addPages() {
    if (m_mode == Mode::Pdf) {
      arrange();
      if (arranging()) {
        m_pagesView->pickSource();
      }
    }
  }

  void ViewerWindow::splitPages() {
    if (m_mode == Mode::Pdf) {
      arrange();
      if (arranging()) {
        m_pagesView->split();
      }
    }
  }

  void ViewerWindow::turnPageLeft() {
    if (arranging()) {
      m_pagesView->turn(-1);
    } else {
      turnPage(currentPage(), -1);
    }
  }

  void ViewerWindow::turnPageRight() {
    if (arranging()) {
      m_pagesView->turn(1);
    } else {
      turnPage(currentPage(), 1);
    }
  }

  // The sizes come first, so that everything shows once at its place.
  void ViewerWindow::pagesMoved(const std::vector<std::uint32_t>& was, const std::vector<std::size_t>& changed) {
    ++m_shape;
    auto sizes = std::make_shared<std::vector<PageSize>>();
    // By itself for a document past what one reply holds.
    auto ask = std::make_shared<std::function<void()>>();
    *ask = [this, was, changed, sizes, weak = std::weak_ptr(ask), generation = m_generation] {
      m_helper->request({.op = preview::op::Sizes, .a = static_cast<std::uint32_t>(sizes->size())},
                        [this, was, changed, sizes, again = weak.lock(), generation](const preview::HelperReply& reply) {
                          if (generation != m_generation) {
                            return;
                          }
                          const std::size_t before = sizes->size();
                          if (reply.msg.op == preview::op::SizesReply && reply.data != nullptr) {
                            const auto bytes = reply.data->bytes();
                            const std::size_t count = std::min<std::size_t>({reply.msg.b, bytes.size() / sizeof(PageSize), was.size() - before});
                            sizes->resize(before + count);
                            std::memcpy(sizes->data() + before, bytes.data(), count * sizeof(PageSize));
                          }
                          if (sizes->size() < was.size() && sizes->size() > before && again) {
                            (*again)();
                            return;
                          }
                          sizes->resize(was.size(), PageSize{612.0F, 792.0F});
                          applyMoved(was, changed, *sizes);
                        });
    };
    (*ask)();
  }

  void ViewerWindow::applyMoved(const std::vector<std::uint32_t>& was, const std::vector<std::size_t>& changed,
                                const std::vector<PageSize>& sizes) {
    const std::size_t before = m_pages.size();
    // Turned or cropped, a page is the same one, but its picture is of no use.
    std::vector<std::size_t> resized;
    for (std::size_t i = 0; i < was.size(); ++i) {
      if (was[i] < before) {
        const PageSize old = m_model.pageSize(was[i]);
        if (old.width != sizes[i].width || old.height != sizes[i].height) {
          resized.push_back(i);
        }
      }
    }
    kLog.info("the document has {} pages now", was.size());
    // What the user is in the middle of ends; what is kept by page goes with it.
    closeComment();
    m_selecting = false;
    m_drawing = false;
    m_stroke.clear();
    m_lastClick = {};
    m_selection.reset();
    m_pendingNote.reset();
    m_pendingInk.clear();
    m_restorePage.reset();
    m_savedView.reset();
    const std::size_t shown = currentPage();
    const auto carry = [&]<typename T>(std::vector<T>& kept) {
      std::vector<T> now(was.size());
      for (std::size_t i = 0; i < was.size(); ++i) {
        if (was[i] < kept.size()) {
          now[i] = std::exchange(kept[was[i]], T{});
        }
      }
      return std::exchange(kept, std::move(now));
    };
    for (std::vector<Page>* cache : {&m_pages, &m_thumbs}) {
      for (Page& page : *cache) {
        if (page.pixels == nullptr && !page.texture.valid()) {
          page.requestedWidth = 0; // its picture was asked for by the old number
        }
      }
      for (Page& gone : carry(*cache)) {
        dropPage(gone);
      }
      for (const std::size_t page : resized) {
        dropPage((*cache)[page]);
      }
    }
    m_links.assign(was.size(), {}); // they lead to pages by number
    m_marks.assign(was.size(), {});
    if (m_reader) {
      for (std::size_t page = 0; page < before; ++page) {
        if (page >= was.size() || was[page] != page || std::ranges::contains(changed, page)) {
          TextKey key = textKey(page);
          for (key.turn = 0; key.turn < 4; ++key.turn) {
            m_reader->drop(key);
          }
        }
      }
    }
    m_pageText.assign(was.size(), PageText::Unasked);
    for (auto& [key, tile] : m_tiles) {
      dropTile(tile);
    }
    m_tiles.clear();
    m_jobs.clear();
    PageTurns turns{.all = m_model.turns().all, .pages = {}};
    for (std::size_t i = 0; i < was.size(); ++i) {
      if (const auto it = m_model.turns().pages.find(was[i]); it != m_model.turns().pages.end()) {
        turns.pages[i] = it->second;
      }
    }
    m_model.setPages(sizes, std::move(turns));
    for (const std::size_t page : changed) {
      if (page < m_pages.size()) {
        m_pages[page].requestedWidth = 0;
        m_thumbs[page].requestedWidth = 0;
      }
    }
    if (arranging()) {
      m_pagesView->moved(was, changed, resized);
    } else {
      // The page in view stays there, or the one that took its place.
      const auto now = std::ranges::find(was, static_cast<std::uint32_t>(shown));
      m_restorePage = now != was.end() ? static_cast<std::size_t>(now - was.begin()) : std::min(shown, was.size() - 1);
      resetColumn();
      refreshZoom();
      rebuild(kPages | kSidebar);
    }
    m_outline.clear();
    requestOutline();
    if (!m_searchText.empty()) {
      search(m_searchText);
    }
    refreshBars();
  }

} // namespace viewer
