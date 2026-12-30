#include "files_window.h"

#include "core/deferred_call.h"
#include "core/log.h"
#include "files_app.h"
#include "i18n/i18n.h"
#include "off_thread.h"
#include "photo_codec.h"
#include "photo_finder.h"
#include "photo_save.h"
#include "render/core/color_profile.h"
#include "render/core/raw_preview.h"
#include "render/core/thumbnail_service.h"
#include "ui/controls/alert.h"
#include "ui/controls/button.h"

#include <glib.h>
#include <mutex>
#include <utility>

namespace fs = std::filesystem;

// Photo edits in the Gallery (rulebook 9.19): the editor is PhotoEditor, the files are photo_save's. Reading and writing
// a large photo takes a second, so both run on the blocking pool.
namespace {
  constexpr Logger kLog("files-photo");

  using Session = std::shared_ptr<PhotoEditor::Session>;

  // A photo as it was read, with what the editor shows of it.
  struct Read {
    std::shared_ptr<const photo_save::Opened> photo;
    photo_edit::Picture preview;
    photo_edit::Picture beyond;
  };
  Read readyToShow(photo_save::Opened opened) {
    const auto small = [&](const photo_edit::Picture& p) {
      return p.rgba.empty() ? photo_edit::Picture{} : photo_edit::preview(p.rgba.data(), opened.size(), PhotoEditor::kPreviewPx);
    };
    Read out{.photo = nullptr, .preview = small(opened.photo), .beyond = small(opened.beyond)};
    if (!opened.raw) { // the camera's own picture is sRGB already
      // The photo keeps the colours of its own range, and the saved file its profile; the screen gets them as sRGB.
      convertToSrgb(reinterpret_cast<const std::uint8_t*>(opened.bytes.data()), opened.bytes.size(), out.preview.rgba, 4);
    }
    out.photo = std::make_shared<const photo_save::Opened>(std::move(opened));
    return out;
  }

  void takePixels(PhotoEditor::Session& session, Read read) {
    const auto& from = read.photo;
    session.preview = std::move(read.preview);
    session.pixels = from->photo.rgba.data();
    session.beyond = std::move(read.beyond);
    session.pixelsBeyond = from->beyond.rgba.empty() ? nullptr : from->beyond.rgba.data();
    session.top = from->top;
    session.mended = nullptr;
    session.mendedBeyond = nullptr;
    session.mendedWith.clear();
    session.edges = nullptr;
    session.source = from;
  }
} // namespace

fs::path FilesWindow::picturesFolder() {
  const char* pictures = g_get_user_special_dir(G_USER_DIRECTORY_PICTURES);
  return pictures != nullptr ? fs::path(pictures) : fs::path(g_get_home_dir()) / "Pictures";
}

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
  session->raw = raw_preview::isRaw(photo.native());
  session->goes = session->raw ? PhotoEditor::Goes::Beside : PhotoEditor::Goes::Here;
  session->finder = std::make_shared<PhotoFinder>();
  if (!m_browser->editPhoto(session)) {
    return;
  }
  offThread(m_alive, photo, [photo] { return photo_save::open(photo, photoCodec()).transform(readyToShow); },
            [this, session, photo, left = std::move(left)](std::expected<Read, photo_save::Problem>& read) {
    if (!read) {
      if (m_browser->photoEdit() == session) {
        m_browser->endPhotoEdit();
        showPhotoProblem(read.error(), photo);
      }
      return;
    }
    const std::shared_ptr<const photo_save::Opened> held = read->photo;
    const photo_save::Opened& opened = *held;
    session->size = opened.size();
    session->developing = opened.developing;
    takePixels(*session, std::move(*read));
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
    session->ready = true;
    kLog.debug("photo edit ready {}x{} edited {}", session->size.width, session->size.height, opened.kept ? 1 : 0); // tests/e2e/files_photo_edit.sh
    m_browser->syncPhotoEdit();
    if (session->developing) {
      developPhoto(session);
    }
  });
}

// A raw photo opened on the camera's own picture gets the one made from its raw data, with every edit made meanwhile.
void FilesWindow::developPhoto(const Session& session) {
  const auto opened = std::static_pointer_cast<const photo_save::Opened>(session->source);
  offThread(m_alive, opened->path, [opened, wanted = std::weak_ptr(session)]() -> std::optional<Read> {
    static std::mutex one; // it takes a lot of memory
    const std::scoped_lock lock(one);
    auto photo = wanted.expired() ? std::nullopt : photo_save::developed(*opened, photoCodec());
    return photo ? std::optional(readyToShow(std::move(*photo))) : std::nullopt;
  }, [this, held = std::weak_ptr(session)](std::optional<Read>& made) {
    const Session open = held.lock();
    if (open == nullptr || m_browser->photoEdit() != open) {
      return;
    }
    open->developing = false;
    if (made) {
      takePixels(*open, std::move(*made));
    }
    kLog.debug("raw photo developed {}", made ? 1 : 0); // tests/e2e/files_photo_raw.sh
    m_browser->syncPhotoEdit();
  });
}

// `session` is its own hold: the Gallery drops the one it passes when the edit ends.
void FilesWindow::photoEditAsks(FileBrowser& browser, Session session, PhotoEditor::Ask ask) {
  if (session == nullptr || session->busy) {
    return;
  }
  if (ask != PhotoEditor::Ask::Cancel) {
    if (session->ready && (ask == PhotoEditor::Ask::SaveCopy || session->raw || session->changed())) {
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

FileBrowser* FilesWindow::unsavedPhoto() const {
  for (FileBrowser* pane : browsers()) {
    if (const Session session = pane->photoEdit();
        session != nullptr && (session->busy || (session->ready && session->changed()))) {
      return pane;
    }
  }
  return nullptr;
}

// The message with the way back closes with the window, so here an edit does ask.
void FilesWindow::closeAfterPhotos() {
  FileBrowser* pane = unsavedPhoto();
  if (pane == nullptr) {
    m_window.finishClose();
    return;
  }
  const Session session = pane->photoEdit();
  if (session->busy) {
    m_closeOnceSaved = true;
    return;
  }
  const auto answer = [this, session](bool save) {
    m_window.dismissSheet();
    for (FileBrowser* at : browsers()) {
      if (at->photoEdit() != session) {
        continue;
      }
      if (save) {
        m_closeOnceSaved = true;
        savePhoto(*at, session, false);
        return;
      }
      at->endPhotoEdit();
    }
    closeAfterPhotos();
  };
  kLog.debug("photo edit asks before the window closes"); // tests/e2e/files_photo_edit.sh
  const auto stay = [this] {
    kLog.debug("photo edit stays"); // tests/e2e/files_photo_edit.sh
    m_window.dismissSheet();
  };
  m_window.presentAlert(
      {.title = i18n::tr("files.photo.close-title", "name", session->path.filename().string()),
       .titleEllipsize = TextEllipsize::Middle,
       .body = i18n::tr("files.photo.close-body"),
       .buttons = {{.text = i18n::tr("files.picker.save"), .variant = ButtonVariant::Primary,
                    .onClick = [answer] { answer(true); }},
                   {.text = i18n::tr("files.photo.discard"), .variant = ButtonVariant::Destructive,
                    .onClick = [answer] { answer(false); }},
                   {.text = i18n::tr("common.actions.cancel"), .onClick = stay}}},
      stay);
}

void FilesWindow::savePhoto(FileBrowser& browser, const Session& session, bool copy) {
  session->busy = true;
  browser.syncPhotoEdit();
  const auto opened = std::static_pointer_cast<const photo_save::Opened>(session->source);
  const photo_edit::Recipe recipe = session->now.recipe;
  offThread(m_alive, opened->path,
            [opened, recipe, copy] { return photo_save::save(*opened, recipe, copy, picturesFolder(), photoCodec()); },
            [this, session, recipe](const std::expected<photo_save::Saved, photo_save::Problem>& saved) {
    session->busy = false;
    const bool closes = std::exchange(m_closeOnceSaved, false);
    if (!saved) {
      m_browser->syncPhotoEdit(); // the edit stays open: nothing is lost
      showPhotoProblem(saved.error(), session->path);
      return;
    }
    kLog.debug("photo edit saved {} original {}", Private{saved->path.filename().string()}, saved->original ? 1 : 0); // tests/e2e/files_photo_edit.sh
    for (FileBrowser* pane : browsers()) {
      if (pane->photoEdit() == session) {
        pane->endPhotoEdit();
      }
    }
    if (closes) {
      closeAfterPhotos();
      return;
    }
    if (recipe.grade != photo_edit::Grade{}) {
      m_app.setCopiedEdit({.photo = saved->path, .grade = recipe.grade}); // ready to go on other photos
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
  offThread(m_alive, photo, [photo, undo] { return photo_save::undo(photo, undo, photoCodec()); },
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
  offThread(m_alive, photo, [photo] { return photo_save::backToOriginal(photo); },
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
