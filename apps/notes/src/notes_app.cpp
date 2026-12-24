#include "notes_app.h"

#include "app/app_window.h"
#include "core/input/key_modifiers.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "library.h"
#include "notes_window.h"
#include "share/link_share.h"
#include "unsaved.h"

#include <xkbcommon/xkbcommon-keysyms.h>

namespace notes {

  namespace {
    constexpr Logger kLog("notes");
  }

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
                              if (m_view != nullptr) {
                                m_view->setCatalogue(m_catalogue);
                              }
                            },
                        .fileChanged =
                            [this](const std::filesystem::path& note) {
                              if (m_view != nullptr) {
                                m_view->fileChanged(note);
                              }
                            },
                        .fileRenamed =
                            [this](const std::filesystem::path& from, const std::filesystem::path& to) {
                              if (m_view != nullptr) {
                                m_view->fileRenamed(from, to);
                              }
                            }});
    loop().addSource(&m_library->watcher());
  }

  void NotesApp::addCommands() {
    const auto add = [this](const char* id, const std::string& label, const char* group, std::optional<KeyChord> key,
                            std::function<void(NotesWindow&)> run, std::function<bool(NotesWindow&)> enabled = {}) {
      commands().add({.id = id,
                      .label = label,
                      .group = group,
                      .shortcut = key,
                      .enabled =
                          [this, enabled = std::move(enabled)] {
                            return m_view != nullptr && (!enabled || enabled(*m_view));
                          },
                      .run =
                          [this, run = std::move(run)] {
                            if (m_view != nullptr) {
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
                    .enabled = [this] { return activeWindow() != nullptr; },
                    .run = [this] { activeWindow()->toggleSidebar(); }});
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
    m_view = std::make_unique<NotesWindow>(window, loop().display(), *m_library, m_linkShare.get(), bus(),
                                           [this] { listShown(); });
    if (m_catalogue != nullptr) {
      m_view->setCatalogue(m_catalogue);
    }
    return window;
  }

  void NotesApp::listShown() {
    if (!std::exchange(m_listLogged, true)) {
      const auto after = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - m_started);
      kLog.info("list: {} notes after {} ms", m_catalogue->rows.size(), after.count());
    }
  }

  void NotesApp::open(const std::vector<std::string>&, const std::string& activationToken) { activate(activationToken); }

  void NotesApp::windowClosed(AppWindow&) { m_view.reset(); }

  void NotesApp::shutdown() {
    if (m_view != nullptr) {
      for (Unsaved& note : m_view->saveAll()) {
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
