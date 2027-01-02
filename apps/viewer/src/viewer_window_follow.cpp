#include "viewer_window.h"

#include "app/app_loop.h"
#include "app/app_window.h"
#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "core/sys/secure_wipe.h"
#include "flow_view.h"
#include "hide_view.h"
#include "page_edit.h"
#include "save_copy.h"

#include <utility>

// Another program writes the file of an open tab. What it wrote shows once it is quiet and opens; a tab with unsaved
// changes keeps its own and asks what a refused save asks.
namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");

    struct Looked {
      std::optional<FileId> file;
      std::unique_ptr<OpenedFile> opened; // when it is another one than the tab has
    };
  } // namespace

  void ViewerWindow::follow() {
    if (m_watched == m_path) {
      return;
    }
    unfollow();
    m_watched = m_path;
    if (!m_path.empty()) {
      m_watch = m_files.watch(m_path, [this] { checkFile(); }, FileWatcher::WatchTrigger::Modified, FileWatcher::kQuiet);
    }
    m_foreign.reset();
    m_told.reset();
  }

  void ViewerWindow::unfollow() {
    if (m_watch >= 0) {
      m_files.unwatch(m_watch);
      m_watch = -1;
    }
    m_watched.clear();
    ++m_look;
    m_held = false;
    dropNext();
  }

  void ViewerWindow::checkFile() {
    // While it opens, saves or gets its helper back, the end of that looks again. One that did not come back shows an
    // error, which a new version ends.
    if (m_watched.empty() || m_asleep || m_mode == Mode::Empty || m_mode == Mode::Loading || m_saving ||
        (m_lost && m_mode != Mode::Error)) {
      return;
    }
    const std::uint64_t look = ++m_look;
    BlockingPool::instance().run<Looked>(
        m_path, m_alive,
        [path = m_path, known = m_identity] {
          Looked out{.file = FileId::read(path), .opened = nullptr};
          if (out.file && out.file != known) {
            out.opened = OpenedFile::open(path);
          }
          return out;
        },
        [this, look, path = m_path](Looked seen) {
          if (look != m_look || path != m_path || m_saving || (m_lost && m_mode != Mode::Error)) {
            return;
          }
          dropNext();
          m_held = false;
          if (!seen.file || seen.file == m_identity) {
            m_foreign.reset(); // gone: the document stays; or the same one again
            return;
          }
          if (unsaved()) {
            m_foreign = seen.file;
            sayChanged();
            return;
          }
          if (inHand()) {
            m_held = true;
            return;
          }
          if (m_mode == Mode::Error || m_mode == Mode::Locked) {
            const DocumentGroup folder = m_folder;
            const std::size_t at = m_folderIndex;
            open(path, seen.file, {path});
            if (!folder.empty()) {
              m_folder = folder;
              m_folderIndex = at;
            }
          } else if (m_mode == Mode::Image) {
            decodePhoto(path, seen.file);
          } else if (seen.opened) {
            readAgain(std::move(seen.opened));
          }
        });
  }

  bool ViewerWindow::inHand() const {
    return m_drag || (m_onScreen && m_window.hasSheet()) || (m_hideView && m_hideView->picked()) ||
        (m_edit && m_edit->writing()) || (m_saveCopy && m_saveCopy->writing());
  }

  void ViewerWindow::sayChanged() {
    if (m_foreign && m_foreign != m_told && m_mode == Mode::Pdf && unsaved() && m_onScreen && !m_window.hasSheet()) {
      askChanged(*m_foreign, {});
    }
  }

  // A helper of its own opens the new one, so that the pages stay until it is known to open.
  void ViewerWindow::readAgain(std::unique_ptr<OpenedFile> file, bool withPassword) {
    auto helper = preview::HelperClient::start(preview::HelperKind::Pdf, file->path());
    if (!helper) {
      return;
    }
    m_next = std::make_unique<NextVersion>(NextVersion{.file = std::move(file), .helper = std::move(helper), .withPassword = withPassword});
    m_loop.addSource(m_next->helper.get());
    std::vector<std::uint8_t> bytes;
    if (withPassword) {
      bytes.assign(m_openPassword.begin(), m_openPassword.end());
    }
    m_next->helper->request({.op = preview::op::Info}, bytes, [this, look = m_look](const preview::HelperReply& reply) {
      // Not from within the helper's own answer: it is dropped or becomes the document's.
      DeferredCall::callLaterIfAlive(m_alive, [this, look, info = reply.msg] {
        if (look == m_look && m_next) {
          readSizes(info, look);
        }
      });
    });
    if (!bytes.empty()) {
      util::secureWipe(bytes.data(), bytes.size());
    }
  }

  // All there is to lay it out, so that it takes the place of the one before in one step.
  void ViewerWindow::readSizes(const preview::HelperMsg& info, std::uint64_t look) {
    const std::size_t first = m_next->sizes.size();
    if (info.op != preview::op::InfoReply || info.b <= 1 || first >= info.b) {
      showAgain(info);
      return;
    }
    m_next->helper->request({.op = preview::op::Sizes, .a = static_cast<std::uint32_t>(first)}, [this, info, look](const preview::HelperReply& reply) {
      DeferredCall::callLaterIfAlive(m_alive, [this, info, look, sizes = sizesIn(reply)] {
        if (look != m_look || !m_next) {
          return;
        }
        m_next->sizes.insert(m_next->sizes.end(), sizes.begin(), sizes.end());
        if (sizes.empty()) {
          showAgain(info); // it is laid out as it goes
        } else {
          readSizes(info, look);
        }
      });
    });
  }

  void ViewerWindow::dropNext() {
    if (m_next) {
      m_loop.removeSource(m_next->helper.get());
      m_next.reset();
    }
  }

  void ViewerWindow::showAgain(const preview::HelperMsg& info) {
    const bool locked = info.op == preview::op::Error && info.a == preview::kPasswordRequired;
    const bool withPassword = m_next->withPassword;
    // Without it first: half a file opened with a password reads as a wrong password.
    if (locked && !withPassword && !m_openPassword.empty()) {
      std::unique_ptr<OpenedFile> file = std::move(m_next->file);
      dropNext();
      readAgain(std::move(file), true);
      return;
    }
    const bool refused = locked && withPassword;
    // Half a file, or one with a password nobody gave here: the pages stay, and the next change tries again.
    if (!refused && (info.op != preview::op::InfoReply || info.b == 0)) {
      kLog.info("{} does not open as it is now, the pages stay", m_path.string());
      dropNext();
      return;
    }
    if (m_saving || m_lost || unsaved() || inHand()) {
      dropNext();
      checkFile(); // it goes the way of what happened meanwhile
      return;
    }
    std::optional<std::pair<std::size_t, float>> place;
    if (m_restorePage) {
      place = {*m_restorePage, 0.0F};
    } else if (m_scroll != nullptr && !flows()) {
      const std::size_t page = targetPage();
      place = {page, m_scrollOffset - pageTop(page)};
    }
    const std::string words = m_searchText;
    std::optional<std::pair<std::size_t, RectF>> match = m_keepHit;
    if (const auto hit = m_model.currentHit()) {
      match = {hit->page, m_model.hits(hit->page)[hit->index]};
    }
    saveViewState();
    std::unique_ptr<NextVersion> next = std::move(m_next);
    m_loop.removeSource(next->helper.get());
    if (!refused) {
      keepBefore();
    }
    clearDocument();
    m_identity = next->file->version();
    m_file = std::move(next->file);
    m_depth = m_lastDepth = 0;
    m_savedDepth = 0;
    m_copiedDepth.reset();
    m_again.clear();
    m_waitingSave.reset();
    m_losses = {};
    m_changing = 0;
    m_keptCount = 0;
    m_encrypted = withPassword;
    if (withPassword) {
      m_kept.reset(); // nothing of it is written to the disk
      m_keeps = false;
    }
    m_foreign.reset();
    m_told.reset();
    m_searchText = words;
    m_keepHit = match;
    m_searchKeepsView = !words.empty();
    m_keepPlace = place;
    if (refused) {
      util::secureWipe(m_openPassword);
      m_mode = Mode::Locked;
      m_focusPassword = true;
      updateTitle();
      rebuild();
      return;
    }
    m_unlocked = withPassword;
    m_helper = std::move(next->helper);
    m_paper = Paper::White; // a new helper draws on white
    watchHelper();
    m_loop.addSource(m_helper.get());
    m_mode = Mode::Loading;
    updateTitle();
    if (next->sizes.size() < info.b && info.b > 1) {
      next->sizes.clear();
      rebuild();
    }
    layOutPages(info, next->sizes);
  }

} // namespace viewer
