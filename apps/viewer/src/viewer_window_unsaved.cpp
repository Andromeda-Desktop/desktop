#include "viewer_window.h"

#include "app/app_window.h"
#include "app/state_store.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "ui/controls/alert.h"
#include "ui/controls/button.h"

#include <iterator>
#include <utility>

// Unsaved changes outlive the Viewer: they are on disk as they are made, and the next Viewer that opens the document
// makes them again, as after the loss of a helper (viewer_window_repair.cpp).
namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");
  }

  // Once the document shows. One with a password keeps nothing: its words would lie on the disk without a lock.
  void ViewerWindow::lookForUnsaved() {
    if (m_kept || m_encrypted || !m_file || inVault(m_file->fd())) {
      return;
    }
    m_kept = std::make_unique<UnsavedChanges>(unsavedFolder(m_state) / m_documentKey);
    m_kept->find([this, document = m_document, alive = std::weak_ptr<bool>(m_alive)](std::unique_ptr<UnsavedChanges::Found> found) {
      if (alive.expired() || document != m_document || !m_kept) {
        return;
      }
      if (!found) {
        m_keeps = true;
        keepUnsaved(); // what was made meanwhile
        return;
      }
      if (!found->tried) {
        bringBack(std::move(found));
        return;
      }
      // They may be what ended it: not without asking, and until there is an answer they stay where they are.
      kLog.info("the unsaved changes were tried before");
      auto shared = std::make_shared<std::unique_ptr<UnsavedChanges::Found>>(std::move(found));
      m_window.presentAlert(
          {.title = i18n::tr("viewer.unsaved.title", "name", title()),
           .titleEllipsize = TextEllipsize::Middle,
           .body = i18n::tr("viewer.unsaved.body"),
           .buttons = {{.text = i18n::tr("viewer.unsaved.again"), .variant = ButtonVariant::Primary,
                        .onClick = [this, shared] {
                          m_window.dismissSheet();
                          if (*shared) {
                            bringBack(std::move(*shared));
                          }
                        }},
                       {.text = i18n::tr("viewer.unsaved.discard"), .variant = ButtonVariant::Destructive,
                        .onClick = [this] {
                          m_window.dismissSheet();
                          m_kept->forget();
                          m_keeps = true;
                          keepUnsaved();
                        }},
                       {.text = i18n::tr("common.actions.cancel"), .onClick = [this] { m_window.dismissSheet(); }}}},
          [this] { m_window.dismissSheet(); });
    });
  }

  void ViewerWindow::bringBack(std::unique_ptr<UnsavedChanges::Found> found) {
    if (m_lost || !m_helper || m_saving) {
      return; // they wait for the next time
    }
    m_kept->trying();
    endNote();
    finishTyping();
    if (m_edit) {
      m_edit->finish();
    }
    // What was changed in the moment since it opened goes on top.
    m_again = std::move(found->changes);
    std::vector<preview::HelperClient::Sent> since = m_helper->takeChanges();
    m_again.insert(m_again.end(), std::make_move_iterator(since.begin()), std::make_move_iterator(since.end()));
    m_file = std::move(found->document);
    m_savedDepth = found->state.savedDepth;
    m_copiedDepth.reset();
    // A drive can have another number after a restart. A file that is another one than then is asked about at the save.
    if (auto file = found->state.file; file && m_identity) {
      file->device = m_identity->device;
      m_identity = file;
    }
    m_lost = true;
    m_bringingBack = true;
    m_losses = {};
    clearDocument();
    openPdf();
    rebuild();
  }

  void ViewerWindow::keepUnsaved() {
    if (!m_kept || !m_keeps || m_lost || !m_helper || !m_file) {
      return;
    }
    if (m_savedDepth == m_depth) {
      if (std::exchange(m_keptCount, 0) > 0) {
        m_kept->forget();
      }
      return;
    }
    const auto& changes = m_helper->changes();
    UnsavedChanges::State state{.path = m_path.string(), .savedDepth = m_savedDepth, .file = m_identity};
    const bool all = m_keptCount == 0 || m_keptCount > changes.size() || state != m_keptState;
    const std::size_t from = all ? 0 : m_keptCount;
    if (from == changes.size()) {
      return;
    }
    m_kept->keep(state, m_file->fd(), {changes.begin() + static_cast<std::ptrdiff_t>(from), changes.end()}, all);
    m_keptCount = changes.size();
    m_keptState = std::move(state);
  }

  std::filesystem::path unsavedFolder(const StateStore& state) { return state.path().parent_path() / "unsaved"; }

} // namespace viewer
