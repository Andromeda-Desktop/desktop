#include "files_window.h"

#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "files_app.h"
#include "i18n/i18n.h"
#include "photo_codec.h"
#include "photo_finder.h"
#include "photo_save.h"
#include "render/core/color_profile.h"
#include "render/core/thumbnail_service.h"

#include <glib.h>
#include <utility>

namespace fs = std::filesystem;

// Photo edits in the Gallery (rulebook 9.19): the editor is PhotoEditor, the files are photo_save's. Reading and writing
// a large photo takes a second, so both run on the blocking pool.
namespace {
  constexpr Logger kLog("files-photo");

  using Session = std::shared_ptr<PhotoEditor::Session>;

  fs::path picturesFolder() {
    const char* pictures = g_get_user_special_dir(G_USER_DIRECTORY_PICTURES);
    return pictures != nullptr ? fs::path(pictures) : fs::path(g_get_home_dir()) / "Pictures";
  }

  // Runs `work` off the UI thread and hands its result to `done` on it, unless the window is gone by then.
  template <typename Work, typename Done> void offThread(const std::shared_ptr<bool>& window, Work work, Done done) {
    BlockingPool::instance().run([alive = std::weak_ptr<bool>(window), work = std::move(work), done = std::move(done)]() mutable {
      auto result = std::make_shared<decltype(work())>(work());
      DeferredCall::callLater([alive = std::move(alive), done = std::move(done), result = std::move(result)]() mutable {
        if (!alive.expired()) {
          done(*result);
        }
      });
    });
  }
} // namespace

void FilesWindow::showPhotoProblem(photo_save::Problem problem, const fs::path& photo) {
  const char* key = "files.photo.failed";
  switch (problem) {
  case photo_save::Problem::Unreadable: key = "files.photo.unreadable"; break;
  case photo_save::Problem::Animated: key = "files.photo.animated"; break;
  case photo_save::Problem::Changed: key = "files.photo.changed"; break;
  case photo_save::Problem::NoSpace: key = "files.photo.no-space"; break;
  case photo_save::Problem::ReadOnly: key = "files.photo.read-only"; break;
  case photo_save::Problem::Failed: break;
  }
  kLog.info("{}", key);
  showToast(i18n::tr(key, "name", photo.filename().string()), false);
}

bool FilesWindow::canEditPhoto(const fs::path& photo) const {
  return !m_picker && adminHere() == nullptr && !inTrash() && photo_save::editable(photo);
}

// The editor opens at once on the picture the Gallery already shows; its controls wake up when the photo is read.
void FilesWindow::editPhoto(const fs::path& photo, std::shared_ptr<const PhotoEditor::Session> left) {
  if (!canEditPhoto(photo) || m_browser->photoEdit() != nullptr) { // E asks here too, without the button
    return;
  }
  const Session session = std::make_shared<PhotoEditor::Session>();
  session->path = photo;
  session->finder = std::make_shared<PhotoFinder>();
  if (!m_browser->editPhoto(session)) {
    return;
  }
  struct Read {
    std::expected<std::shared_ptr<const photo_save::Opened>, photo_save::Problem> photo;
    photo_edit::Picture preview;
  };
  offThread(m_alive, [photo]() -> Read {
    auto opened = photo_save::open(photo, photoCodec());
    if (!opened) {
      return {.photo = std::unexpected(opened.error()), .preview = {}};
    }
    auto preview = photo_edit::preview(opened->photo.rgba.data(), opened->size(), PhotoEditor::kPreviewPx);
    // The photo keeps the colours of its own range, and the saved file its profile; the screen gets them as sRGB.
    convertToSrgb(reinterpret_cast<const std::uint8_t*>(opened->bytes.data()), opened->bytes.size(), preview.rgba, 4);
    return {.photo = std::make_shared<const photo_save::Opened>(std::move(*opened)), .preview = std::move(preview)};
  }, [this, session, photo, left = std::move(left)](Read& read) {
    if (!read.photo) {
      if (m_browser->photoEdit() == session) {
        m_browser->endPhotoEdit();
        showPhotoProblem(read.photo.error(), photo);
      }
      return;
    }
    const photo_save::Opened& opened = **read.photo;
    session->size = opened.size();
    session->preview = std::move(read.preview);
    session->opened = opened.recipe;
    session->now = {.recipe = opened.recipe, .framed = opened.recipe};
    if (left != nullptr && left->opened == opened.recipe && left->size.width == session->size.width && left->size.height == session->size.height) {
      session->now = left->now;
      session->undo = left->undo;
      session->redo = left->redo;
    }
    session->goes = opened.place == photo_save::Place::Here     ? PhotoEditor::Goes::Here
                    : opened.place == photo_save::Place::Beside ? PhotoEditor::Goes::Beside
                                                                : PhotoEditor::Goes::Pictures;
    session->source = *read.photo;
    session->pixels = opened.photo.rgba.data();
    session->ready = true;
    kLog.debug("photo edit ready {}x{} edited {}", session->size.width, session->size.height, opened.kept ? 1 : 0); // tests/e2e/files_photo_edit.sh
    m_browser->syncPhotoEdit();
  });
}

// `session` is its own hold: the Gallery drops the one it passes when the edit ends.
void FilesWindow::photoEditAsks(FileBrowser& browser, Session session, PhotoEditor::Ask ask) {
  if (session == nullptr || session->busy) {
    return;
  }
  if (ask != PhotoEditor::Ask::Cancel) {
    if (session->ready && (ask == PhotoEditor::Ask::SaveCopy || session->changed())) {
      savePhoto(browser, session, ask == PhotoEditor::Ask::SaveCopy);
    }
    return;
  }
  if (browser.photoEdit() == session) {
    browser.endPhotoEdit();
  }
  if (!session->ready || !session->changed()) {
    return;
  }
  // Nothing asks "are you sure": leaving is one press, and so is coming back with every step still there. The message
  // keeps the steps, not the pixels: those are read again.
  const auto left = std::make_shared<PhotoEditor::Session>();
  left->path = session->path;
  left->size = session->size;
  left->opened = session->opened;
  left->now = session->now;
  left->undo = session->undo;
  left->redo = session->redo;
  showActionToast(i18n::tr("files.photo.not-saved", "name", left->path.filename().string()), i18n::tr("files.window.undo"), [this, left] {
    m_toast.hide();
    m_browser->showInGallery(left->path.filename().string());
    DeferredCall::callLaterIfAlive(m_alive, [this, left] { editPhoto(left->path, left); });
  });
}

void FilesWindow::savePhoto(FileBrowser& browser, const Session& session, bool copy) {
  session->busy = true;
  browser.syncPhotoEdit();
  const auto opened = std::static_pointer_cast<const photo_save::Opened>(session->source);
  const photo_edit::Recipe recipe = session->now.recipe;
  offThread(m_alive, [opened, recipe, copy] { return photo_save::save(*opened, recipe, copy, picturesFolder(), photoCodec()); },
            [this, session](const std::expected<photo_save::Saved, photo_save::Problem>& saved) {
    session->busy = false;
    if (!saved) {
      m_browser->syncPhotoEdit(); // the edit stays open: nothing is lost
      showPhotoProblem(saved.error(), session->path);
      return;
    }
    kLog.debug("photo edit saved {} original {}", Private{saved->path.filename().string()}, saved->original ? 1 : 0); // tests/e2e/files_photo_edit.sh
    if (m_browser->photoEdit() == session) {
      m_browser->endPhotoEdit();
    }
    const std::string name = saved->path.filename().string();
    if (saved->place != photo_save::Place::Here) {
      showActionToast(i18n::tr(saved->place == photo_save::Place::Pictures ? "files.photo.saved-pictures" : "files.photo.saved-copy", "name", name),
                      i18n::tr("files.photo.show"), [this, path = saved->path] {
                        m_toast.hide();
                        if (m_browser->location() != path.parent_path()) {
                          go(path.parent_path());
                        }
                        m_browser->showInGallery(path.filename().string());
                      });
      return;
    }
    photoChanged(session->path);
    showActionToast(i18n::tr(saved->original ? "files.photo.saved" : "files.photo.saved-plain"), i18n::tr("files.window.undo"),
                    [this, path = session->path, undo = saved->undo] { undoPhotoSave(path, undo); });
  });
}

void FilesWindow::undoPhotoSave(const fs::path& photo, const photo_save::Undo& undo) {
  m_toast.hide(); // its Undo was pressed
  offThread(m_alive, [photo, undo] { return photo_save::undo(photo, undo, photoCodec()); },
            [this, photo](const std::expected<void, photo_save::Problem>& done) {
    if (!done) {
      showPhotoProblem(done.error(), photo);
      return;
    }
    kLog.debug("photo edit undone"); // tests/e2e/files_photo_edit.sh
    photoChanged(photo);
  });
}

void FilesWindow::photoToOriginal(const fs::path& photo) {
  offThread(m_alive, [photo] { return photo_save::backToOriginal(photo); },
            [this, photo](const std::expected<photo_save::Undo, photo_save::Problem>& back) {
    if (!back) {
      showPhotoProblem(back.error(), photo);
      return;
    }
    kLog.debug("photo back to its original"); // tests/e2e/files_photo_edit.sh
    photoChanged(photo);
    showActionToast(i18n::tr("files.photo.back", "name", photo.filename().string()), i18n::tr("files.window.undo"),
                    [this, photo, undo = *back] { undoPhotoSave(photo, undo); });
  });
}

void FilesWindow::photoChanged(const fs::path& photo) {
  m_app.thumbnails().reload(photo.string());
  m_browser->refreshGallery(true);
}
