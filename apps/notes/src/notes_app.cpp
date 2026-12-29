#include "notes_app.h"

#include "app/app_window.h"
#include "core/input/key_modifiers.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "library.h"
#include "note_hub.h"
#include "notes_window.h"
#include "pin_window.h"
#include "share/link_share.h"
#include "tokens/note.h"
#include "tokens/sidebar.h"
#include "ui/style.h"
#include "unsaved.h"

#include <charconv>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace notes {

  namespace {
    constexpr Logger kLog("notes");
    // The pinned note: `note` (its path), and the file it is: `id`, `device`, `inode`, `modified` (ns).
    constexpr const char* kPinnedKey = "/pin";
  } // namespace

  NotesApp::NotesApp() : DeskApp({.id = kAppId, .name = "Notes"}) {
    i18n::Service::instance().addDomain("notes", ANDROMEDA_TRANSLATIONS_DIR);
  }

  NotesApp::~NotesApp() = default;

  void NotesApp::startup() {
    if (bus() != nullptr) {
      m_linkShare = std::make_unique<LinkShare>(*bus());
    }
    addCommands();
    m_library = std::make_unique<Library>(
        desk::notes::defaultNotesFolder(), desk::notes::defaultIndexFile(), unsavedFolder(),
        Library::Events{.catalogue =
                            [this](std::shared_ptr<const Catalogue> catalogue) {
                              m_catalogue = std::move(catalogue);
                              followPinned();
                              restorePinned();
                              // The last reads of a lost compositor's session reach windows with no nodes.
                              if (m_view != nullptr && m_view->window().isOpen()) {
                                m_view->setCatalogue(m_catalogue);
                              }
                              if (m_pin != nullptr && m_pin->window().isOpen()) {
                                m_pin->setCatalogue(m_catalogue);
                              }
                              showAsked();
                            },
                        .fileChanged =
                            [this](const std::filesystem::path& note) {
                              if (m_hub != nullptr) {
                                m_hub->apply(m_hub->notes().changed(note));
                              }
                            },
                        .fileRenamed =
                            [this](const std::filesystem::path& from, const std::filesystem::path& to) {
                              if (m_view != nullptr && m_view->window().isOpen()) {
                                m_view->fileRenamed(from, to);
                              }
                              if (m_hub != nullptr) {
                                m_hub->apply(m_hub->notes().renamed(from, to));
                              }
                            }});
    m_hub = std::make_unique<NoteHub>(*m_library, loop().display(), bus());
    const std::string pin = kPinnedKey;
    m_restore.path = state().get<std::string>(pin + "/note", {});
    m_restore.id = state().get<std::string>(pin + "/id", {});
    m_restore.device = state().get<std::uint64_t>(pin + "/device", 0);
    m_restore.inode = state().get<std::uint64_t>(pin + "/inode", 0);
    m_restore.modified =
        decltype(m_restore.modified)(std::chrono::nanoseconds(state().get<std::int64_t>(pin + "/modified", 0)));
    loop().addSource(&m_library->watcher());
  }

  void NotesApp::addCommands() {
    // The commands of the main window: they are off while the small one has the keys.
    const auto inMain = [this] { return m_view != nullptr && activeWindow() == &m_view->window(); };
    const auto add = [this, inMain](const char* id, const std::string& label, const char* group,
                                    std::optional<KeyChord> key, std::function<void(NotesWindow&)> run,
                                    std::function<bool(NotesWindow&)> enabled = {}) {
      commands().add({.id = id,
                      .label = label,
                      .group = group,
                      .shortcut = key,
                      .enabled =
                          [this, inMain, enabled = std::move(enabled)] {
                            return inMain() && (!enabled || enabled(*m_view));
                          },
                      .run =
                          [this, inMain, run = std::move(run)] {
                            if (inMain()) {
                              run(*m_view);
                            }
                          }});
    };
    add("file.new-note", i18n::tr("notes.commands.new-note"), "File", KeyChord{XKB_KEY_n, KeyMod::Ctrl},
        [](NotesWindow& view) { view.newNote(); });
    add("edit.find", i18n::tr("notes.commands.find"), "Edit", KeyChord{XKB_KEY_f, KeyMod::Ctrl},
        [](NotesWindow& view) { view.focusSearch(); });
    // Delete is a key of the list, not a command: a text field keeps it.
    add("file.delete-note", i18n::tr("notes.commands.delete"), "File", std::nullopt,
        [](NotesWindow& view) { view.deleteShown(); }, [](NotesWindow& view) { return view.hasShown(); });
    commands().add({.id = "view.toggle-sidebar",
                    .label = i18n::tr("notes.commands.toggle-sidebar"),
                    .group = "View",
                    .shortcut = KeyChord{XKB_KEY_F9, 0},
                    .enabled = inMain,
                    .run =
                        [this, inMain] {
                          if (inMain()) {
                            m_view->window().toggleSidebar();
                          }
                        }});
  }

  AppWindow& NotesApp::createWindow() {
    AppWindow& window = addWindow({.appId = info().id,
                                   .title = info().name,
                                   .width = 1280,
                                   .height = 804,
                                   .minWidth = 480,
                                   .minHeight = 400,
                                   .sidebarWidth = Tokens::componentSidebarWidth,
                                   .material = AppWindow::Material::GlassSidebar,
                                   .header = false,
                                   .sidebarRail = false,
                                   .floatingSidebarInset = NotesWindow::captionHeight()});
    m_view = std::make_unique<NotesWindow>(window, loop().display(), *m_hub, m_linkShare.get(),
                                           [this] { return hour24(); }, [this] { return noteReminders(); },
                                           [this] { listShown(); },
                                           [this](const std::filesystem::path& note) { keepOnTop(note); });
    if (m_catalogue != nullptr) {
      m_view->setCatalogue(m_catalogue);
    }
    return window;
  }

  void NotesApp::activate(const std::string& activationToken) {
    if (m_view != nullptr) {
      m_view->window().activate(activationToken);
    } else if (m_pin == nullptr) {
      DeskApp::activate(activationToken);
    } else {
      AppWindow& window = createWindow();
      if (!window.open()) {
        closeWindow(window);
        return;
      }
      window.activate(activationToken);
    }
    m_activated = true;
    restorePinned();
  }

  void NotesApp::action(const std::string& name, const std::vector<std::string>& parameter,
                        const std::string& activationToken) {
    Asked asked;
    if (name == "open-note") {
      bool whole = parameter.size() == 3 && desk::notes::isNotePath(parameter[0]);
      if (whole) {
        const std::string& index = parameter[1];
        const auto [end, error] = std::from_chars(index.data(), index.data() + index.size(), asked.line.index);
        whole = error == std::errc() && end == index.data() + index.size();
      }
      if (!whole) {
        kLog.warn("open-note: ignored, its parameters name no line of a note");
        if (windows().empty()) {
          quitWhenIdle();
        }
        return;
      }
      asked.note = parameter[0];
      asked.line.content = parameter[2];
    } else if (name != "today") {
      DeskApp::action(name, parameter, activationToken);
      return;
    }
    m_asked = std::move(asked);
    activate(activationToken);
    showAsked();
  }

  // Today at once; a note once the files list it, or once the whole look at them did not.
  void NotesApp::showAsked() {
    if (!m_asked || m_view == nullptr || !m_view->window().isOpen()) {
      return;
    }
    if (m_asked->note.empty()) {
      m_view->showToday();
    } else if (m_catalogue != nullptr
               && std::ranges::contains(m_catalogue->rows, m_asked->note, &desk::notes::Row::path)) {
      m_view->openAt(m_asked->note, m_asked->line);
    } else if (m_catalogue != nullptr && !m_catalogue->scanning) {
      m_view->showMissing();
    } else {
      return;
    }
    m_asked.reset();
  }

  void NotesApp::restorePinned() {
    if (!m_activated || m_restore.path.empty() || m_catalogue == nullptr || m_catalogue->scanning
        || !m_catalogue->readable) {
      return;
    }
    const desk::notes::Row was = std::exchange(m_restore, {});
    if (const desk::notes::Row* now = foundAgain(was, *m_catalogue)) {
      keepOnTop(now->path);
    } else {
      rememberPinned({});
    }
  }

  void NotesApp::followPinned() {
    const std::filesystem::path note = state().get<std::string>(std::string(kPinnedKey) + "/note", {});
    if (m_restore.path.empty() && !note.empty()
        && std::ranges::contains(m_catalogue->rows, note, &desk::notes::Row::path)) {
      rememberPinned(note);
    }
  }

  void NotesApp::keepOnTop(const std::filesystem::path& note) {
    const std::filesystem::path path = note; // the window that asked can change what it points into
    if (m_pin == nullptr) {
      const auto width = static_cast<std::uint32_t>(Tokens::componentNoteSmallWidth);
      const auto height = static_cast<std::uint32_t>(Tokens::componentNoteSmallHeight);
      AppWindow& window = addWindow({.appId = info().id,
                                     .title = info().name,
                                     .tag = "on-top", // the compositor's built-in rule pins it
                                     .stateKey = "on-top",
                                     .width = width,
                                     .height = height,
                                     .minWidth = width,
                                     .minHeight = height,
                                     .fixedSize = true,
                                     .material = AppWindow::Material::Glass,
                                     .header = false});
      m_pin = std::make_unique<PinWindow>(
          window, loop().display(), *m_hub, [this] { return hour24(); }, [this] { return noteReminders(); },
          [this] {
            if (m_pin != nullptr) {
              closeWindow(m_pin->window());
            }
          });
      m_pin->setMoved([this](const std::filesystem::path& moved) { rememberPinned(moved); });
      if (m_catalogue != nullptr) {
        m_pin->setCatalogue(m_catalogue);
      }
      if (!window.open()) {
        closeWindow(window);
        return;
      }
    }
    // A choice made now replaces the one still to be shown.
    m_restore = {};
    m_pin->show(path);
    rememberPinned(path);
  }

  void NotesApp::rememberPinned(const std::filesystem::path& note) {
    nlohmann::json pin = {{"note", note.string()}};
    if (m_catalogue != nullptr) {
      if (const auto row = std::ranges::find(m_catalogue->rows, note, &desk::notes::Row::path);
          row != m_catalogue->rows.end()) {
        pin["id"] = row->id;
        pin["device"] = row->device;
        pin["inode"] = row->inode;
        pin["modified"] = row->modified.time_since_epoch().count();
      }
    }
    state().set(kPinnedKey, std::move(pin));
    state().save();
  }

  void NotesApp::listShown() {
    if (!std::exchange(m_listLogged, true)) {
      const auto after = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - m_started);
      kLog.info("list: {} notes after {} ms", m_catalogue->rows.size(), after.count());
    }
  }

  void NotesApp::open(const std::vector<std::string>&, const std::string& activationToken) { activate(activationToken); }

  void NotesApp::windowClosed(AppWindow& window) {
    if (m_pin != nullptr && &window == &m_pin->window()) {
      // Closed by its user, not by a logout or the end of the process.
      if (!m_exiting && !sessionEnding()) {
        rememberPinned({});
      }
      m_pin.reset();
    } else if (m_view != nullptr && &window == &m_view->window()) {
      m_view.reset();
      m_asked.reset();
    }
  }

  void NotesApp::shutdown() {
    m_exiting = true;
    if (m_hub != nullptr) {
      for (Unsaved& note : m_hub->saveAll()) {
        kLog.warn("{} cannot be written; its text is kept for the next start", note.path.string());
        m_library->keep(note.path, std::move(note.text));
      }
    }
    if (m_library != nullptr) {
      m_library->finish();
      loop().removeSource(&m_library->watcher());
    }
  }

} // namespace notes
