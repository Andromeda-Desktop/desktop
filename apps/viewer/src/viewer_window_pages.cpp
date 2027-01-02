#include "viewer_window.h"

#include "app/app_loop.h"
#include "app/app_window.h"
#include "chapters_view.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "new_file.h"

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
        .paper = [this] { return paperSpec(m_paper); },
        .others = [this] { return m_otherPdfs ? m_otherPdfs() : std::vector<OpenPdf>{}; },
        .chooser = [this] { return m_chooser ? m_chooser() : nullptr; }, .chapters = [this] { return chapters(); },
        .clean = [this](std::vector<std::size_t> pages) { pages.empty() ? stopCleaning() : cleanPages(std::move(pages)); },
        .cleaning =
            [this] {
              return m_scans ? i18n::tr("viewer.scans.working", "done", std::min(m_scans->done() + 1, m_scans->total()), "all", m_scans->total()) : std::string{};
            },
        .path = m_path});
    askScans();
  }

  // The button for them is there once the document has scans.
  void ViewerWindow::askScans() {
    if (!m_helper) {
      return;
    }
    m_helper->request({.op = preview::op::ScanAny}, [this, generation = m_generation](const preview::HelperReply& reply) {
      if (generation == m_generation && m_pagesView && reply.msg.op == preview::op::Saved && m_pagesView->setScans(reply.msg.a > 0)
          && arranging()) {
        rebuild(kPages);
      }
    });
  }

  void ViewerWindow::cleanScans() {
    if (m_mode == Mode::Pdf) {
      arrange();
      if (arranging()) {
        m_pagesView->clean();
      }
    }
  }

  void ViewerWindow::stopCleaning() {
    if (m_scans) {
      m_scans.reset();
      m_helper->request({.op = preview::op::ScanGo, .a = 1}, [](const preview::HelperReply&) {}); // what waits is dropped
      std::exchange(m_cleanNew, false);
      refreshBars();
    }
  }

  void ViewerWindow::cleanPages(std::vector<std::size_t> pages) {
    if (m_scans || !m_helper || pages.empty()) {
      return;
    }
    m_scans = std::make_unique<ScanPages>(ScanPages::Host{
        .loop = &m_loop, .helper = [this] { return m_helper.get(); },
        .copy = [this](std::function<void(std::shared_ptr<preview::SharedFd>)> ready) { openCopy(std::move(ready)); },
        .text = m_text.settings.selectInViewer ? m_text.client : nullptr,
        .change =
            [this](preview::HelperMsg msg, std::function<void()> done, std::function<void()> refused) {
              change({.msg = msg}, [done = std::move(done)](std::uint32_t) { done(); }, [refused = std::move(refused)](std::uint32_t) { refused(); });
            },
        .moved = [this] { refreshBars(); }, .ended = [this](const ScanPages::Result& result) { cleaned(result); }});
    m_scans->start(pages);
    refreshBars();
  }

  void ViewerWindow::cleaned(const ScanPages::Result& result) {
    // It is what called this.
    DeferredCall::callLater([old = std::shared_ptr<ScanPages>(std::move(m_scans))] {});
    refreshBars();
    const bool fresh = std::exchange(m_cleanNew, false);
    const auto say = [this, result, fresh] {
      if (!m_toast) {
        return;
      }
      if (fresh) {
        m_toast(i18n::tr("viewer.scans.made", "name", m_path.filename().string(), "folder", m_path.parent_path().filename().string()),
                i18n::tr("viewer.scans.show"), [path = m_path] { showInFiles(path); });
        return;
      }
      if (result.changed + result.words == 0) {
        m_toast(i18n::tr(result.scans == 0 ? "viewer.scans.none" : "viewer.scans.clean-already"), {}, {});
        return;
      }
      std::string text = result.changed == 1 ? i18n::tr("viewer.scans.done-one")
          : result.changed > 0               ? i18n::tr("viewer.scans.done", "count", result.changed)
                                             : i18n::tr("viewer.scans.read");
      if (result.changed > 0 && result.words > 0) {
        text = i18n::tr("viewer.scans.and-read", "done", text);
      }
      m_toast(std::move(text), i18n::tr("viewer.commands.undo"), [this, alive = std::weak_ptr<bool>(m_alive)] {
        if (!alive.expired()) {
          undo();
        }
      });
    };
    // A new file is saved as it became, so nothing is left to do.
    if (fresh && result.changed + result.words > 0) {
      DeferredCall::callLater([this, say, alive = std::weak_ptr<bool>(m_alive)] {
        if (!alive.expired()) {
          saveThen(say);
        }
      });
      return;
    }
    say();
  }

  // The outline's first level that has more than one entry: a book often stands under its own title.
  std::vector<PageSplit::Chapter> ViewerWindow::chapters() const {
    std::vector<PageSplit::Chapter> out;
    for (std::uint32_t depth = 0; depth < 3 && out.size() < 2; ++depth) {
      out.clear();
      for (const Chapter& entry : m_chapters ? m_chapters->all() : Chapters{}) {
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

  void ViewerWindow::numberPages() {
    if (m_mode == Mode::Pdf) {
      arrange();
      if (arranging()) {
        m_pagesView->numbers();
      }
    }
  }

  void ViewerWindow::watermarkPages() {
    if (m_mode == Mode::Pdf) {
      arrange();
      if (arranging()) {
        m_pagesView->watermark();
      }
    }
  }

  void ViewerWindow::sizePages() {
    if (m_mode == Mode::Pdf) {
      arrange();
      if (arranging()) {
        m_pagesView->sizes();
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
    endAloud(); // it goes from page to page by number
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
    std::set<std::size_t> chosen; // the same pages, where they are now
    for (std::size_t i = 0; i < was.size(); ++i) {
      if (m_thumbChosen.contains(was[i])) {
        chosen.insert(i);
      }
    }
    m_thumbChosen = std::move(chosen);
    m_links.assign(was.size(), {}); // they lead to pages by number
    m_cameFrom.clear();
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
    dropOldTiles();
    m_swaps.clear();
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
    if (m_chapters) {
      m_chapters->ask();
    }
    if (!m_searchText.empty()) {
      search(m_searchText);
    }
    refreshBars();
  }

} // namespace viewer
