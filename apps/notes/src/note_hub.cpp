#include "note_hub.h"

#include "app/app_window.h"
#include "app/file_chooser.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "notes/store.h"
#include "page_files.h"
#include "system/launch_context.h"
#include "ui/builders.h"
#include "ui/controls/alert.h"

#include <algorithm>
#include <gio/gio.h>

namespace notes {

  namespace {
    constexpr Logger kLog("notes");

    // Kept free of the store's limit for front matter a save may add.
    constexpr std::size_t kRoomReserve = 4096;

    using desk::notes::Failure;
    using Text = std::expected<std::string, Failure>;
    using Path = std::expected<std::filesystem::path, Failure>;
    using Made = std::expected<desk::notes::Document, Failure>;
    using Discarded = std::expected<bool, Failure>;
    using Done = std::expected<void, Failure>;
  } // namespace

  NoteHub::NoteHub(Library& library, Display& display, SessionBus* bus)
      : m_library(library), m_display(display), m_chooser(std::make_unique<desk::FileChooser>(bus)),
        m_notes(
            [this](View view) {
              // A view whose window is gone has left its text here already, with the last thing typed.
              return host(view) != nullptr ? host(view)->page().body() : m_notes.shownBody(view);
            },
            library.folder()
        ) {}

  NoteHub::~NoteHub() = default;

  void NoteHub::attach(View view, Host& window) {
    m_hosts[static_cast<std::size_t>(view)] = &window;
    seen(view) = {};
  }

  void NoteHub::detach(View view) {
    // Reads the page a last time, while there is one.
    Jobs jobs = m_notes.hide(view);
    Host* gone = std::exchange(m_hosts[static_cast<std::size_t>(view)], nullptr);
    seen(view) = {};
    if (m_closing == view) {
      m_closing.reset();
    }
    if (m_asking == gone) {
      m_asking = nullptr;
    }
    apply(std::move(jobs));
  }

  PageEvents NoteHub::events(View view) {
    return {.edited = [this, view] { apply(m_notes.edited(view)); },
            .openLink = [this, view](const std::string& uri) { openLink(view, uri); },
            .copy = [this, view](std::vector<desk::notes::Attachment> files,
                                 std::function<void(Copied)> done) { keepFiles(view, std::move(files), std::move(done)); },
            .change = [this](std::uint64_t note, LateEdits edits) { apply(m_notes.change(note, std::move(edits))); },
            .pickPictures = [this, view](Files files) { pickPictures(view, std::move(files)); },
            .pastePicture = [this](Files files) { notes::pastePicture(m_display, std::move(files)); },
            .window = [this, view]() -> AppWindow* {
              Host* at = drawn(view);
              return at != nullptr ? &at->window() : nullptr;
            }};
  }

  void NoteHub::open(View view, const std::filesystem::path& note, std::string text, bool editable, bool made) {
    stayOpen();
    Jobs jobs = m_notes.show(note, std::move(text), editable, made, view);
    present(view);
    apply(std::move(jobs));
  }

  void NoteHub::hide(View view) {
    Jobs jobs = m_notes.hide(view);
    present(view);
    apply(std::move(jobs));
  }

  void NoteHub::edit(const std::filesystem::path& note, const std::string& noteId,
                     std::vector<desk::notes::LineEdit> edits) {
    apply(m_notes.edit(note, noteId, [edits = std::move(edits)](const std::filesystem::path&) { return edits; }));
  }

  void NoteHub::present(View view, bool anew) {
    Host* at = host(view);
    if (at == nullptr) {
      return;
    }
    const std::filesystem::path* shown = m_notes.shownPath(view);
    Seen& given = seen(view);
    given.folder = shown != nullptr ? m_library.folder() / shown->parent_path() : m_library.folder();
    given.note = m_notes.shownId(view);
    given.front = std::string::npos;
    const View other = otherView(view);
    if (!anew && given.note != 0 && host(other) != nullptr && seen(other).note == given.note) {
      share(view, other);
    } else {
      at->page().show(m_notes.shownBody(view), given.folder, m_notes.shownEditable(view), given.note);
    }
    followRooms();
  }

  // Two views of one note are one document, so what is typed in either is in both at once.
  void NoteHub::share(View view, View with) { host(view)->page().share(host(with)->page()); }

  void NoteHub::followFolders() {
    for (const View view : kViews) {
      const std::filesystem::path* shown = m_notes.shownPath(view);
      if (host(view) == nullptr || shown == nullptr || m_notes.shownId(view) != seen(view).note) {
        continue;
      }
      if (auto folder = m_library.folder() / shown->parent_path(); folder != seen(view).folder) {
        seen(view).folder = std::move(folder);
        host(view)->page().moved(seen(view).folder);
      }
    }
  }

  void NoteHub::followRooms() {
    for (const View view : kViews) {
      const std::size_t front = m_notes.shownFront(view).size();
      if (host(view) != nullptr && front != seen(view).front) {
        seen(view).front = front;
        host(view)->page().setRoom(
            desk::notes::kMaxEditableBytes - std::min(front + kRoomReserve, desk::notes::kMaxEditableBytes)
        );
      }
    }
  }

  void NoteHub::failed(const char* key) {
    for (const View view : kViews) {
      if (Host* at = drawn(view)) {
        at->failed(key);
      }
    }
  }

  NoteHub::Host* NoteHub::drawn(View view) const {
    Host* at = host(view);
    return at != nullptr && at->window().isOpen() ? at : nullptr;
  }

  void NoteHub::apply(Jobs jobs) {
    followFolders();
    for (Job& job : jobs) {
      std::visit(
          [this](auto& work) {
            using Kind = std::decay_t<decltype(work)>;
            if constexpr (std::is_same_v<Kind, SaveJob>) {
              m_library.save(work.path, work.base, work.next, guarded<Text>([this, id = work.id](Text result) {
                               apply(m_notes.saved(id, std::move(result)));
                             }));
            } else if constexpr (std::is_same_v<Kind, BesideJob>) {
              m_library.create(work.notebook, work.text, guarded<Made>([this, id = work.id](Made result) {
                                 apply(m_notes.created(id, std::move(result)));
                               }));
            } else if constexpr (std::is_same_v<Kind, ReadJob>) {
              m_library.read(work.path, guarded<Text>([this, id = work.id](Text result) {
                               apply(m_notes.read(id, std::move(result)));
                             }));
            } else if constexpr (std::is_same_v<Kind, FollowJob>) {
              m_library.followTitle(work.path, guarded<Path>([this, id = work.id](Path result) {
                                      apply(m_notes.moved(id, std::move(result)));
                                    }));
            } else if constexpr (std::is_same_v<Kind, MoveJob>) {
              m_library.move(work.path, work.notebook, guarded<Path>([this, id = work.id](Path result) {
                               if (!result) {
                                 failed("notes.failed.move");
                               }
                               apply(m_notes.moved(id, std::move(result)));
                             }));
            } else if constexpr (std::is_same_v<Kind, RemoveJob>) {
              m_library.remove(work.path, guarded<Path>([this, id = work.id](Path result) {
                                 if (!result) {
                                   failed("notes.failed.delete");
                                 }
                                 apply(m_notes.removed(id, std::move(result)));
                               }));
            } else if constexpr (std::is_same_v<Kind, DiscardJob>) {
              m_library.discardEmpty(work.path, work.made, guarded<Discarded>([this, id = work.id](Discarded result) {
                                       apply(m_notes.discarded(id, result));
                                     }));
            } else if constexpr (std::is_same_v<Kind, RestoreJob>) {
              m_library.restore(work.path, guarded<Path>([this, id = work.id, path = work.path](Path result) {
                                  if (!result) {
                                    failed("notes.failed.restore");
                                  } else {
                                    // A restored note is closed: it is in another place now.
                                    for (const View view : kViews) {
                                      const std::filesystem::path* shown = m_notes.shownPath(view);
                                      if (shown != nullptr && *shown == path) {
                                        hide(view);
                                      }
                                    }
                                  }
                                  apply(m_notes.moved(id, std::move(result)));
                                }));
            } else if constexpr (std::is_same_v<Kind, EditJob>) {
              m_library.edit(work.path, work.noteId, std::move(work.edits),
                             guarded<Done>([this, path = work.path, asked = work.asked](Done done) {
                               // A copy for a note that is gone is dropped quietly; what the user asked is not.
                               if (!done && (asked || done.error() != Failure::Missing)) {
                                 failed(asked ? "notes.failed.change" : "notes.page.copy-failed");
                               }
                               apply(m_notes.changed(path));
                             }));
            } else if constexpr (std::is_same_v<Kind, DroppedJob>) {
              failed(work.asked ? "notes.failed.change" : "notes.page.copy-failed");
            } else if constexpr (std::is_same_v<Kind, BlockedJob>) {
              failed(work.action == Action::Delete       ? "notes.failed.delete"
                         : work.action == Action::Restore ? "notes.failed.restore"
                                                          : "notes.failed.move");
            } else if constexpr (std::is_same_v<Kind, TimerJob>) {
              m_timers[work.id].start(work.delay, [this, id = work.id] { apply(m_notes.timer(id)); });
            } else if constexpr (std::is_same_v<Kind, ReshowJob>) {
              present(work.view, true);
              const View other = otherView(work.view);
              if (m_notes.shownId(other) == m_notes.shownId(work.view)) {
                present(other);
              }
            } else {
              static_assert(std::is_same_v<Kind, AdoptJob>);
              if (host(work.view) != nullptr) {
                host(work.view)->page().adopt(std::move(work.body));
              }
            }
          },
          job
      );
    }
    settled();
  }

  void NoteHub::settled() {
    followRooms();
    for (const View view : kViews) {
      if (Host* at = drawn(view)) {
        at->settled();
      }
    }
    if (!m_closing) {
      return;
    }
    askAboutUnsaved();
    // With another window open the text stays here and is written on; the last one waits until it is.
    if (m_closing && !m_copying && m_copies == 0
        && (m_notes.idle() || (attached(otherView(*m_closing)) && !m_notes.failing()))) {
      if (attached(otherView(*m_closing))) {
        m_notes.keepOpen();
      }
      AppWindow& window = host(*m_closing)->window();
      m_closing.reset();
      window.deferClose([&window] { window.finishClose(); });
    }
  }

  bool NoteHub::mayClose(View view) {
    // Unset while the jobs apply: they would close the window from inside its own guard.
    m_closing.reset();
    // While a note cannot be written any close may end the process (app.quit asks every window), so it asks.
    const bool forWrites = !attached(otherView(view)) || m_notes.failing();
    // Files on their way are put into their note first.
    if (m_copies == 0 && forWrites) {
      apply(m_notes.close());
    }
    const bool waits = m_copies > 0 || (forWrites && !m_notes.idle());
    if (waits) {
      m_closing = view;
    }
    return !waits;
  }

  std::vector<Unsaved> NoteHub::saveAll() {
    m_closing.reset();
    if (m_copies > 0) {
      m_library.finish();
    }
    apply(m_notes.close());
    // Each round runs the replies of the last; a failed write gets a few more tries.
    for (int round = 0; round < 8 && !m_notes.idle(); ++round) {
      m_library.finish();
      apply(m_notes.flush());
    }
    return m_notes.unsaved();
  }

  void NoteHub::openLink(View view, const std::string& uri) {
    Host* at = host(view);
    if (at == nullptr) {
      return;
    }
    GError* error = nullptr;
    const auto mint = [at](const std::string& appId) { return at->window().activationToken(appId); };
    if (!app_launch::openUri(uri, mint, &error)) {
      kLog.warn("open link: {}", error != nullptr ? error->message : "?");
      g_clear_error(&error);
      failed("notes.failed.open");
    }
  }

  std::shared_ptr<void> NoteHub::holdShown(View view) {
    const SessionId id = m_notes.hold(view);
    return {nullptr, [this, id, alive = std::weak_ptr<int>(m_alive)](void*) {
              DeferredCall::callLaterIfAlive(alive, [this, id] { apply(m_notes.release(id)); });
            }};
  }

  void NoteHub::pickPictures(View view, Files files) {
    if (host(view) == nullptr) {
      return;
    }
    notes::pickPictures(*m_chooser, host(view)->window(),
                        [this, alive = std::weak_ptr<int>(m_alive), held = holdShown(view),
                         files = std::move(files)](std::vector<desk::notes::Attachment> picked) {
                          if (alive.expired()) {
                            return;
                          }
                          m_picked = held;
                          files(std::move(picked));
                          m_picked.reset();
                        });
  }

  void NoteHub::keepFiles(View view, std::vector<desk::notes::Attachment> files, std::function<void(Copied)> done) {
    using Kept = std::expected<std::vector<std::filesystem::path>, Failure>;
    ++m_copies;
    m_library.attach(std::move(files),
                     guarded<Kept>([this, held = m_picked ? m_picked : holdShown(view), done = std::move(done)](Kept kept) {
                       if (kept) {
                         done(std::move(*kept));
                       } else {
                         kLog.warn("a file could not be kept");
                         done(std::nullopt);
                       }
                       if (--m_copies == 0 && m_closing) {
                         if (!attached(otherView(*m_closing)) || m_notes.failing()) {
                           apply(m_notes.close());
                         } else {
                           settled();
                         }
                       }
                     }));
  }

  void NoteHub::askAboutUnsaved() {
    const std::optional<Failure> why = m_copying ? std::nullopt : m_notes.stuck();
    if (why.has_value() == (m_asking != nullptr)) {
      return;
    }
    if (!why) {
      std::exchange(m_asking, nullptr)->window().dismissSheet();
      return;
    }
    Host* at = host(*m_closing);
    m_asking = at;
    const auto later = [this](void (NoteHub::*answer)()) {
      return [this, answer] { DeferredCall::callLaterIfAlive(m_alive, [this, answer] { (this->*answer)(); }); };
    };
    const auto discard = [this] {
      DeferredCall::callLaterIfAlive(m_alive, [this] {
        if (Host* asked = std::exchange(m_asking, nullptr)) {
          asked->window().dismissSheet();
        }
        for (const Unsaved& text : m_notes.unsaved()) {
          m_notes.drop(text.id, text.revision);
        }
        settled();
      });
    };
    at->window().presentAlert(
        {.title = i18n::tr("notes.unsaved.title"),
         .body = i18n::tr(why == Failure::Refused ? "notes.unsaved.too-large" : "notes.unsaved.folder"),
         .excerpt = {},
         .buttons = {{.text = i18n::tr("notes.unsaved.keep"), .onClick = later(&NoteHub::giveUpClose)},
                     {.text = i18n::tr("notes.unsaved.copy"),
                      .variant = ButtonVariant::Primary,
                      .onClick = later(&NoteHub::saveCopies)},
                     {.text = i18n::tr("notes.unsaved.discard"),
                      .variant = ButtonVariant::Destructive,
                      .onClick = discard}},
         .defaultIndex = 1},
        [this] { giveUpClose(); }
    );
  }

  void NoteHub::giveUpClose() {
    if (Host* asked = std::exchange(m_asking, nullptr)) {
      asked->window().dismissSheet();
    }
    m_copying = false;
    m_closing.reset();
    m_notes.keepOpen();
    settled();
  }

  void NoteHub::saveCopies() {
    if (Host* asked = std::exchange(m_asking, nullptr)) {
      asked->window().dismissSheet();
    }
    m_copying = true;
    copyNext(m_notes.unsaved());
  }

  void NoteHub::copyNext(std::vector<Unsaved> texts) {
    if (texts.empty()) {
      m_copying = false;
      settled();
      return;
    }
    if (!m_closing || host(*m_closing) == nullptr) {
      giveUpClose();
      return;
    }
    const Unsaved text = std::move(texts.back());
    texts.pop_back();
    host(*m_closing)->window().exportHandle([this, alive = std::weak_ptr<int>(m_alive), text,
                                             texts](const std::string& parent) {
      if (alive.expired()) {
        return;
      }
      m_chooser->saveFile(
          parent, i18n::tr("notes.unsaved.choose"), text.path.filename().string(),
          [this, alive, text, texts](std::optional<std::filesystem::path> file) {
            if (alive.expired()) {
              return;
            }
            if (!file) {
              giveUpClose();
              return;
            }
            // As it is now: more may have been typed while the dialog was up.
            Unsaved now = text;
            for (Unsaved& current : m_notes.unsaved()) {
              if (current.id == text.id) {
                now = std::move(current);
              }
            }
            m_library.writeCopy(*file, now.path.parent_path(), now.text,
                                guarded<Done>([this, now, texts](Done done) {
                                  if (!done) {
                                    giveUpClose();
                                    failed("notes.failed.copy");
                                    return;
                                  }
                                  m_notes.drop(now.id, now.revision);
                                  copyNext(texts);
                                }));
          }
      );
    });
  }

} // namespace notes
