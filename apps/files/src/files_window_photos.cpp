// What is done to several photos at once: the edit of one photo on others, and copies to send (rulebook 9.20).
#include "files_window.h"

#include "core/deferred_call.h"
#include "core/log.h"
#include "files_app.h"
#include "i18n/i18n.h"
#include "off_thread.h"
#include "photo_codec.h"
#include "photo_copy.h"
#include "photo_save.h"
#include "photos_page.h"
#include "protocols/async_file_writer.h"
#include "protocols/xdg_dirs.h"
#include "share/share_menu.h"

#include <algorithm>
#include <chrono>
#include <glib.h>
#include <thread>
#include <utility>

namespace fs = std::filesystem;

namespace {
  constexpr Logger kLog("files-photos");
  constexpr std::chrono::milliseconds kSoon{400}; // work that ends sooner shows no progress

  // Copies to send: each time in a folder of their own, so that the names stay the photos' own.
  fs::path sendFolder() {
    const fs::path all = fs::path(xdg::cacheHome()) / "andromeda" / "send";
    std::error_code ec;
    const auto now = fs::file_time_type::clock::now();
    for (const auto& old : fs::directory_iterator(all, ec)) {
      // A mail that is still being written needs its files; after a day nothing does.
      if (std::error_code gone; now - old.last_write_time(gone) > std::chrono::hours(24) && !gone) {
        fs::remove_all(old.path(), gone);
      }
    }
    fs::create_directories(all, ec);
    std::string made = (all / "XXXXXX").string();
    return ::g_mkdtemp_full(made.data(), 0700) != nullptr ? fs::path(made) : fs::path();
  }
} // namespace

// One piece of work for each photo, two at a time; the message says how far it is and stops it.
struct FilesWindow::PhotoJob {
  using After = std::function<void()>;
  std::vector<fs::path> files;
  std::function<After(const fs::path& file)> work; // off the UI thread; what it returns runs on it
  std::function<void(bool stopped)> done;
  const char* words = "";
  std::size_t next = 0;
  std::size_t ended = 0;
  int running = 0;
  bool stopped = false;
  std::chrono::steady_clock::time_point began = std::chrono::steady_clock::now();
};

void FilesWindow::startPhotoJob(PhotoJob job) {
  if (m_photoJob != nullptr) {
    m_photoJob->stopped = true; // the last one ends with what it has done
  }
  m_photoJob = std::make_shared<PhotoJob>(std::move(job));
  stepPhotoJob(m_photoJob);
  m_toastTimer.start(kSoon, [this] { showPhotoJob(); });
}

void FilesWindow::stepPhotoJob(const std::shared_ptr<PhotoJob>& job) {
  const int most = std::thread::hardware_concurrency() >= 4 ? 2 : 1;
  while (!job->stopped && job->running < most && job->next < job->files.size()) {
    ++job->running;
    const fs::path file = job->files[job->next++];
    offThread(m_alive, file, [job, file] { return job->work(file); }, [this, job](const PhotoJob::After& after) {
      --job->running;
      ++job->ended;
      after();
      stepPhotoJob(job);
      if (m_photoJob == job && std::chrono::steady_clock::now() - job->began > kSoon) {
        showPhotoJob();
      }
    });
  }
  if (job->running == 0) {
    if (m_photoJob == job) {
      m_photoJob.reset();
      m_toastTimer.stop();
      m_toast.hide();
      syncToast();
    }
    job->done(job->stopped);
  }
}

// Stays until the job ends, so it can be stopped.
void FilesWindow::showPhotoJob() {
  if (m_photoJob == nullptr) {
    return;
  }
  m_toastTimer.stop();
  placeToast();
  m_toast.show(i18n::tr(m_photoJob->words, "n", std::min(m_photoJob->ended + 1, m_photoJob->files.size()), "count", m_photoJob->files.size()),
               i18n::tr("files.photos.stop"), [this] {
                 if (m_photoJob != nullptr) {
                   m_photoJob->stopped = true;
                 }
               });
  syncToast();
}

// ----- the edit of one photo on others

void FilesWindow::copiedEditChanged() {
  if (m_photosPage != nullptr) {
    m_photosPage->copiedEditChanged();
  }
}

bool FilesWindow::canCopyEdit() const {
  if (isPicker() || inTrash() || adminHere() != nullptr || m_browser->selectionCount() != 1) {
    return false;
  }
  const auto paths = selectedPaths();
  return paths.size() == 1 && photo_save::editable(paths.front()) && photo_save::edited(paths.front());
}

void FilesWindow::copyEdit() {
  if (!canCopyEdit()) {
    return;
  }
  const fs::path selected = selectedPaths().front();
  offThread(m_alive, selected, [photo = selected] { return std::pair(photo, photo_save::keptOf(photo)); },
            [this](const std::pair<fs::path, std::optional<photo_save::Kept>>& read) {
    if (!read.second || read.second->base.empty() || read.second->recipe.grade == photo_edit::Grade{}) {
      showToast(i18n::tr("files.photos.no-look", "name", read.first.filename().string()), false);
      return;
    }
    m_app.setCopiedEdit({.photo = read.first, .grade = read.second->recipe.grade});
    showToast(i18n::tr("files.photos.copied"), false);
  });
}

bool FilesWindow::canPasteEdit() const {
  if (!m_app.copiedEdit() || isPicker() || inTrash() || adminHere() != nullptr || !hasSelection() || m_browser->photoEdit() != nullptr) {
    return false;
  }
  return std::ranges::any_of(selectedPaths(), [&](const fs::path& p) { return p != m_app.copiedEdit()->photo && photo_save::editable(p); });
}

void FilesWindow::pasteEdit() {
  if (!canPasteEdit()) {
    return;
  }
  struct Result {
    std::vector<photo_save::Saved> saved;
    std::vector<std::pair<fs::path, photo_save::Problem>> failed;
  };
  const auto result = std::make_shared<Result>();
  auto files = selectedPaths();
  std::erase_if(files, [&](const fs::path& p) { return p == m_app.copiedEdit()->photo || !photo_save::editable(p); });
  kLog.debug("paste edit on {}", files.size()); // tests/e2e/photos_many.sh
  startPhotoJob({
      .files = std::move(files),
      .work = [this, result, grade = m_app.copiedEdit()->grade, pictures = picturesFolder()](const fs::path& photo) -> PhotoJob::After {
        auto saved = photo_save::paste(photo, grade, pictures, photoCodec());
        return [this, result, photo, saved = std::move(saved)] {
          if (!saved) {
            result->failed.emplace_back(photo, saved.error());
          } else if (*saved) {
            result->saved.push_back(**saved);
            photoChanged((*saved)->path);
          }
        };
      },
      .done = [this, result](bool) {
        const auto& [saved, failed] = *result;
        kLog.debug("edit pasted on {} failed {}", saved.size(), failed.size()); // tests/e2e/photos_many.sh
        if (saved.empty()) {
          if (failed.size() == 1) {
            showPhotoProblem(failed.front().second, failed.front().first);
          } else {
            showToast(failed.empty() ? i18n::tr("files.photos.same") : i18n::tr("files.photos.none-pasted"), false);
          }
          return;
        }
        m_pasted = saved;
        m_pastedAfter = m_app.history().jobs(JobHistory::Step::Undo).size();
        std::string text = i18n::trp("files.photos.pasted", static_cast<long>(saved.size()));
        if (!failed.empty()) {
          text += ", " + i18n::trp("files.photos.not-pasted", static_cast<long>(failed.size()));
        }
        showActionToast(std::move(text), i18n::tr("files.window.undo"), [this] { undoPaste(); });
      },
      .words = "files.photos.pasting",
  });
}

bool FilesWindow::pasteIsLast() const noexcept { return !m_pasted.empty() && m_app.history().jobs(JobHistory::Step::Undo).size() <= m_pastedAfter; }

void FilesWindow::undoPaste() {
  auto saved = std::exchange(m_pasted, {});
  if (saved.empty()) {
    return;
  }
  m_toast.hide(); // its Undo was pressed
  std::vector<fs::path> files;
  std::ranges::transform(saved, std::back_inserter(files), &photo_save::Saved::path);
  const auto failed = std::make_shared<std::vector<std::pair<fs::path, photo_save::Problem>>>();
  startPhotoJob({
      .files = std::move(files),
      .work = [this, failed, saved = std::make_shared<const std::vector<photo_save::Saved>>(std::move(saved))](const fs::path& photo) -> PhotoJob::After {
        const auto back = photo_save::takeBack(*std::ranges::find(*saved, photo, &photo_save::Saved::path), photoCodec());
        return [this, failed, photo, back] {
          if (!back) {
            failed->emplace_back(photo, back.error());
          }
          photoChanged(photo);
        };
      },
      .done = [this, failed](bool) {
        kLog.debug("paste taken back, failed {}", failed->size()); // tests/e2e/photos_many.sh
        if (!failed->empty()) {
          showPhotoProblem(failed->front().second, failed->front().first);
        }
      },
      .words = "files.photos.taking-back",
  });
}

// ----- copies to send

bool FilesWindow::sharesPhotos() const { return (m_photos || m_browser->view() == FileBrowser::View::Gallery) && !inTrash() && adminHere() == nullptr; }

void FilesWindow::addCopyRows(ContextMenuControlEntry& share, std::vector<std::string>& ids) const {
  const photo_copy::Want want = m_app.sendAs();
  const auto row = [&](const char* id, const char* words, std::string subtitle, bool check, bool on) {
    ids.emplace_back(id);
    share.children.push_back({.id = static_cast<std::int32_t>(ids.size()), .label = i18n::tr(words), .checkmark = check, .toggleState = check ? (on ? 1 : 0) : -1,
                              .glyph = check ? std::string() : std::string("folder-plus"), .subtitle = std::move(subtitle)});
  };
  row("share.save-copies", "files.photos.save-copies", {}, false, false);
  share.children.push_back({.separator = true});
  row("share.smaller", "files.photos.smaller", i18n::tr("files.photos.smaller-note", "size", photo_copy::kLongest), true, want.smaller);
  row("share.no-place", "files.photos.no-place", {}, true, !want.place);
}

// `then` gets the photos as they are, or copies of them in a folder of their own.
void FilesWindow::withCopies(std::vector<fs::path> paths, std::function<void(std::vector<fs::path> files, fs::path folder)> then) {
  const photo_copy::Want want = sharesPhotos() ? m_app.sendAs() : photo_copy::Want{};
  if (want.asItIs()) {
    then(std::move(paths), {});
    return;
  }
  offThread(m_alive, {}, [] { return sendFolder(); },
            [this, want, paths = std::move(paths), then = std::move(then)](const fs::path& folder) mutable {
    if (folder.empty()) {
      showToast(i18n::tr("files.photos.no-copies"), false);
      return;
    }
    makeCopies(std::move(paths), folder, want, [folder, then = std::move(then)](std::vector<fs::path> made) { then(std::move(made), folder); });
  });
}

// `then` runs with every copy that could be made, in the order of the photos, unless there is none.
void FilesWindow::makeCopies(std::vector<fs::path> paths, const fs::path& folder, photo_copy::Want want, std::function<void(std::vector<fs::path>)> then) {
  const fs::path first = paths.empty() ? fs::path() : paths.front();
  offThread(m_alive, first,
            [paths = std::move(paths)] {
              std::vector<fs::path> files = paths;
              std::erase_if(files, [](const fs::path& p) {
                std::error_code ec;
                return !fs::is_regular_file(p, ec);
              });
              return files;
            },
            [this, folder, want, then = std::move(then)](const std::vector<fs::path>& files) {
              copyFiles(files, folder, want, then);
            });
}

void FilesWindow::copyFiles(std::vector<fs::path> paths, const fs::path& folder, photo_copy::Want want, std::function<void(std::vector<fs::path>)> then) {
  struct Result {
    std::map<fs::path, fs::path> made;
    std::vector<fs::path> failed;
    photo_save::Problem why = photo_save::Problem::Failed;
  };
  const auto result = std::make_shared<Result>();
  startPhotoJob({
      .files = paths,
      .work = [result, folder, want](const fs::path& photo) -> PhotoJob::After {
        auto copy = photo_copy::make(photo, folder, want, photoCodec());
        return [result, photo, copy = std::move(copy)] {
          if (copy) {
            result->made[photo] = *copy;
          } else {
            result->failed.push_back(photo);
            result->why = copy.error();
          }
        };
      },
      .done = [this, result, paths, then = std::move(then)](bool stopped) {
        kLog.debug("copies made {} failed {}", result->made.size(), result->failed.size()); // tests/e2e/photos_many.sh
        if (stopped) {
          return;
        }
        if (!result->failed.empty()) {
          // Nothing goes out half: which one is missing has to be known first.
          if (result->why == photo_save::Problem::NoSpace) {
            showPhotoProblem(result->why, result->failed.front());
          } else {
            showToast(i18n::trp("files.photos.copies-failed", static_cast<long>(result->failed.size()), "name", result->failed.front().filename().string()), false);
          }
          return;
        }
        std::vector<fs::path> made;
        for (const fs::path& photo : paths) {
          made.push_back(result->made.at(photo));
        }
        if (!made.empty()) {
          then(std::move(made));
        }
      },
      .words = "files.photos.copying",
  });
}

void FilesWindow::saveCopies() {
  m_app.pickFiles(i18n::tr("files.photos.save-copies-to"), i18n::tr("files.picker.choose"),
                  [this, alive = std::weak_ptr<bool>(m_alive), paths = selectedPaths()](const std::vector<fs::path>& picked) {
                    if (alive.expired() || picked.empty()) {
                      return;
                    }
                    const fs::path folder = picked.front();
                    makeCopies(paths, folder, m_app.sendAs(), [this, folder](const std::vector<fs::path>& made) {
                      tellCopiesSaved(folder, made);
                    });
                  }, true);
}

void FilesWindow::tellCopiesSaved(const fs::path& folder, const std::vector<fs::path>& made) {
  const auto failed = std::make_shared<std::vector<fs::path>>();
  andromeda::runFileOpAsync(
      [folder, made, failed] {
        for (const fs::path& copy : made) {
          if (!andromeda::syncPublishedPath(copy)) {
            failed->push_back(copy);
          }
        }
        if (!andromeda::syncPublishedPath(folder)) {
          *failed = made;
        }
        return failed->empty();
      },
      [this, alive = std::weak_ptr<bool>(m_alive), folder, made, failed](bool ok) {
        if (alive.expired()) {
          return;
        }
        if (!ok) {
          showToast(i18n::trp("files.photos.copies-failed", static_cast<long>(failed->size()), "name", failed->front().filename().string()), false);
          return;
        }
        showActionToast(i18n::trp("files.photos.copies-saved", static_cast<long>(made.size()), "folder", folder.filename().string()),
                        i18n::tr("files.photo.show"), [this, made] {
                          std::vector<std::string> items;
                          std::ranges::transform(made, std::back_inserter(items), [](const fs::path& p) { return p.string(); });
                          m_app.showFromFileManager(FileManager1::Show::Items, items, {});
                        });
      }
  );
}

void FilesWindow::toggleSendAs(bool smaller) {
  photo_copy::Want want = m_app.sendAs();
  (smaller ? want.smaller : want.place) = !(smaller ? want.smaller : want.place);
  m_app.setSendAs(want);
  kLog.debug("send as smaller {} place {}", want.smaller ? 1 : 0, want.place ? 1 : 0); // tests/e2e/photos_many.sh
  // The menu closed with the press: it is back where it was, with the mark changed.
  DeferredCall::callLaterIfAlive(m_alive, [this] { showShareMenu(m_shareAt.x, m_shareAt.y, m_shareAt.origin); });
}
