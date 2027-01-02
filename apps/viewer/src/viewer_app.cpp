#include "viewer_app.h"
#include "new_document.h"
#include "new_file.h"
#include "new_scans.h"

#include "protocols/uri.h"
#include "core/input/key_modifiers.h"
#include "core/log.h"
#include "core/files/directory_scanner.h"
#include "i18n/i18n.h"
#include "ui/style.h"
#include "viewer_tabs.h"
#include "viewer_window.h"
#include "app/file_chooser.h"
#include "app/print_dialog.h"
#include "dbus/picture_text/dbus_picture_text_client.h"
#include "dbus/session_bus.h"
#include "dbus/shell1/shell_text_client.h"
#include "dbus/speech/dbus_speech_client.h"
#include "share/link_share.h"
#include "wayland/wayland_connection.h"
#include "tokens/sidebar.h"

#include <gio/gio.h>
#include <tuple>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");
    constexpr std::size_t kAtOnce = 6; // files that all open; of more, each opens when it is shown

    bool isPdfPath(const std::filesystem::path& path) { return g_ascii_strcasecmp(path.extension().c_str(), ".pdf") == 0; }

    std::filesystem::path pathFromUri(const std::string& uri) {
      if (uri.find("://") == std::string::npos) {
        return std::filesystem::absolute(uri);
      }
      return uri::pathFromFileUri(uri).value_or("");
    }
  } // namespace

  ViewerApp::ViewerApp() : DeskApp({.id = kAppId, .name = "Viewer"}) {
    i18n::Service::instance().addDomain("viewer", ANDROMEDA_TRANSLATIONS_DIR);
    loop().addSource(&m_dirs);
  }

  ViewerApp::~ViewerApp() { loop().removeSource(&m_dirs); }

  void ViewerApp::startup() {
    if (bus() != nullptr) {
      m_linkShare = std::make_unique<LinkShare>(*bus());
      m_textClient = std::make_unique<picture_text::DbusClient>(bus()->connection());
      m_text.client = m_textClient.get();
      m_shell = std::make_unique<shell_text::Client>(bus()->connection());
      m_text.shell = m_shell.get();
      m_speech = std::make_unique<DbusSpeechClient>(bus()->connection());
      m_text.speech = m_speech.get();
      // A script that arrived: the pictures that missed it are read again.
      m_textClient->setModelListener(
          [this](const std::string& name, ModelState state, std::uint64_t /*loaded*/, std::optional<ModelFailure>) {
            const auto dropped = state == ModelState::Ready ? m_text.cache.dropMissing(name) : std::vector<TextKey>{};
            if (dropped.empty()) {
              return;
            }
            for (auto& [window, tabs] : m_windows) {
              tabs->textDropped(dropped);
            }
          }
      );
      m_textSettings = std::make_unique<picture_text::SettingsFollower>(bus()->connection(), [this] {
        m_text.settings = m_textSettings->values();
        for (auto& [window, tabs] : m_windows) {
          tabs->textSettingsChanged();
        }
      });
    }
    addCommands();
    clearNew(state(), UnsavedChanges::waiting(unsavedFolder(state())));
  }

  namespace {
    // What a Word file has no use for; some of the keys do something else in it, as Ctrl+L and Ctrl+R.
    bool worksOnPdf(std::string_view id) {
      return id.starts_with("tool.") || id.starts_with("pages.") || id.starts_with("hide.") || id.starts_with("form.") || id.starts_with("sign.")
          || id.starts_with("links.") || id.starts_with("chapters.") || id.starts_with("view.turn-") || id == "view.text" || id == "file.make-pdf";
    }
  } // namespace

  void ViewerApp::addCommands() {
    const auto add = [this](const char* id, const std::string& label, const char* group, std::uint32_t sym,
                            std::uint32_t mods, void (ViewerWindow::*run)(), std::uint32_t altSym = 0) {
      commands().add({.id = id, .label = label, .group = group,
                      .shortcut = sym != 0 ? std::optional<KeyChord>(KeyChord{sym, mods}) : std::nullopt,
                      .enabled = [this, pdf = worksOnPdf(id)] { return active() != nullptr && !(pdf && active()->isWord()); },
                      .run = [this, run] {
                        if (ViewerWindow* w = active(); w != nullptr) {
                          (w->*run)();
                        }
                      },
                      .alternate = altSym != 0 ? std::optional<KeyChord>(KeyChord{altSym, mods}) : std::nullopt});
    };
    add("edit.find", i18n::tr("viewer.commands.find"), "Edit", XKB_KEY_f, KeyMod::Ctrl, &ViewerWindow::focusSearch);
    add("edit.copy", i18n::tr("desk.edit.copy"), "Edit", XKB_KEY_c, KeyMod::Ctrl, &ViewerWindow::copySelection);
    add("file.copy-path", i18n::tr("viewer.commands.copy-path"), "File", XKB_KEY_c, KeyMod::Ctrl | KeyMod::Alt, &ViewerWindow::copyPath);
    commands().add({.id = "file.share", .label = i18n::tr("viewer.commands.share"), .group = "File",
                    .enabled = [this] { return active() != nullptr && !active()->path().empty(); },
                    .run = [this] {
                      if (ViewerWindow* w = active(); w != nullptr) {
                        w->showShareMenu(m_linkShare.get());
                      }
                    }});
    commands().add({.id = "file.save-copy", .label = i18n::tr("viewer.commands.save-copy"), .group = "File",
                    .shortcut = KeyChord{XKB_KEY_s, KeyMod::Ctrl | KeyMod::Shift},
                    .enabled = [this] { return active() != nullptr && (active()->isPdf() || active()->isWord()); },
                    .run = [this] {
                      if (ViewerWindow* w = active(); w != nullptr) {
                        w->showSaveCopy(chooser(), m_linkShare.get());
                      }
                    }});
    commands().add({.id = "file.take-pictures", .label = i18n::tr("viewer.commands.take-pictures"), .group = "File",
                    .enabled = [this] { return active() != nullptr && active()->isPdf(); },
                    .run = [this] {
                      if (ViewerWindow* w = active(); w != nullptr) {
                        w->showSaveCopy(chooser(), m_linkShare.get(), true);
                      }
                    }});
    add("tool.read", i18n::tr("viewer.words.read"), "Tools", XKB_KEY_1, KeyMod::Alt, &ViewerWindow::read);
    add("tool.mark", i18n::tr("viewer.words.mark"), "Tools", XKB_KEY_2, KeyMod::Alt, &ViewerWindow::mark);
    add("tool.sign", i18n::tr("viewer.words.sign"), "Tools", XKB_KEY_3, KeyMod::Alt, &ViewerWindow::sign);
    add("tool.hide", i18n::tr("viewer.words.hide"), "Tools", XKB_KEY_4, KeyMod::Alt, &ViewerWindow::hide);
    add("tool.pages", i18n::tr("viewer.words.pages"), "Tools", XKB_KEY_5, KeyMod::Alt, &ViewerWindow::arrange);
    add("hide.go", i18n::tr("viewer.hide.go"), "Tools", 0, 0, &ViewerWindow::hideForGood);
    add("tool.edit", i18n::tr("viewer.words.edit"), "Tools", XKB_KEY_6, KeyMod::Alt, &ViewerWindow::edit);
    add("pages.add", i18n::tr("viewer.commands.add-pages"), "Tools", 0, 0, &ViewerWindow::addPages);
    add("pages.clean", i18n::tr("viewer.commands.clean-scans"), "Tools", 0, 0, &ViewerWindow::cleanScans);
    add("file.make-pdf", i18n::tr("viewer.scans.make"), "File", 0, 0, &ViewerWindow::makePdf);
    commands().add({.id = "file.from-scans", .label = i18n::tr("viewer.commands.from-scans"), .group = "File",
                    .enabled = [this] { return activeTabs() != nullptr; }, .run = [this] { chooseScans(); }});
    commands().add({.id = "file.change-all", .label = i18n::tr("viewer.commands.change-all"), .group = "File",
                    .enabled = [this] { return activeTabs() != nullptr && activeTabs()->canChangeAll(); }, .run = [this] { activeTabs()->changeAll(); }});
    add("pages.split", i18n::tr("viewer.commands.split-pages"), "Tools", 0, 0, &ViewerWindow::splitPages);
    add("pages.numbers", i18n::tr("viewer.commands.page-numbers"), "Tools", 0, 0, &ViewerWindow::numberPages);
    add("chapters.add", i18n::tr("viewer.chapters.add"), "Tools", 0, 0, &ViewerWindow::addChapter);
    add("chapters.find", i18n::tr("viewer.commands.find-chapters"), "Tools", 0, 0, &ViewerWindow::findChapters);
    add("links.add", i18n::tr("viewer.links.add"), "Tools", XKB_KEY_k, KeyMod::Ctrl, &ViewerWindow::addLink);
    add("pages.watermark", i18n::tr("viewer.commands.watermark"), "Tools", 0, 0, &ViewerWindow::watermarkPages);
    add("pages.size", i18n::tr("viewer.commands.page-size"), "Tools", 0, 0, &ViewerWindow::sizePages);
    add("sign.seal", i18n::tr("viewer.seal.title"), "Tools", 0, 0, &ViewerWindow::sealDocument);
    using Tool = ViewerWindow::Tool;
    for (const auto& [id, label, tool] : {std::tuple{"mark.highlight", "viewer.tools.highlight", Tool::Highlight},
                                          std::tuple{"mark.underline", "viewer.tools.underline", Tool::Underline},
                                          std::tuple{"mark.strike", "viewer.tools.strike", Tool::Strike}, std::tuple{"mark.note", "viewer.tools.note", Tool::Note},
                                          std::tuple{"mark.draw", "viewer.tools.draw", Tool::Draw}, std::tuple{"mark.arrow", "viewer.tools.arrow", Tool::Arrow},
                                          std::tuple{"mark.line", "viewer.tools.line", Tool::Line}, std::tuple{"mark.box", "viewer.tools.square", Tool::Square},
                                          std::tuple{"mark.circle", "viewer.tools.circle", Tool::Circle},
                                          std::tuple{"mark.link", "viewer.tools.link", Tool::Link}}) {
      commands().add({.id = id, .label = i18n::tr(label), .group = "Tools", .enabled = [this] { return active() != nullptr && active()->isPdf(); },
                      .run = [this, tool] {
                        if (ViewerWindow* w = active(); w != nullptr) {
                          w->setTool(tool);
                        }
                      }});
    }
    add("form.make", i18n::tr("viewer.commands.make-form"), "Tools", 0, 0, &ViewerWindow::makeForm);
    add("form.clear", i18n::tr("viewer.commands.clear-form"), "Tools", 0, 0, &ViewerWindow::clearForm);
    if (desk::PrintDialog::supported()) {
      m_printDialog = std::make_unique<desk::PrintDialog>(bus());
      commands().add({.id = "file.print", .label = i18n::tr("viewer.commands.print"), .group = "File",
                      .shortcut = KeyChord{XKB_KEY_p, KeyMod::Ctrl},
                      .enabled = [this] { return active() != nullptr && active()->canPrint(); },
                      .run = [this] {
                        if (ViewerWindow* w = active(); w != nullptr) {
                          w->print(*m_printDialog);
                        }
                      }});
    }
    add("edit.select-all", i18n::tr("desk.edit.select-all"), "Edit", XKB_KEY_a, KeyMod::Ctrl, &ViewerWindow::selectAll);
    add("view.zoom-in", i18n::tr("viewer.commands.zoom-in"), "View", XKB_KEY_plus, KeyMod::Ctrl, &ViewerWindow::zoomIn, XKB_KEY_equal);
    add("view.zoom-out", i18n::tr("viewer.commands.zoom-out"), "View", XKB_KEY_minus, KeyMod::Ctrl, &ViewerWindow::zoomOut);
    add("view.zoom-fit", i18n::tr("viewer.commands.zoom-fit"), "View", XKB_KEY_0, KeyMod::Ctrl, &ViewerWindow::zoomFit);
    add("view.zoom-actual", i18n::tr("viewer.commands.zoom-actual"), "View", XKB_KEY_1, KeyMod::Ctrl, &ViewerWindow::zoomActual);
    add("view.zoom-page", i18n::tr("viewer.commands.zoom-page"), "View", XKB_KEY_2, KeyMod::Ctrl, &ViewerWindow::zoomFitPage);
    add("view.back", i18n::tr("viewer.commands.back"), "View", 0, 0, &ViewerWindow::back); // Alt+Left, where no list has it
    commands().add({.id = "view.office", .label = i18n::tr("viewer.office.mode-command"), .group = "View",
                    .shortcut = KeyChord{XKB_KEY_F1, KeyMod::Ctrl}, // as Word shows and hides its own
                    .enabled = [this] { return active() != nullptr && active()->isWord(); },
                    .run = [this] {
                      if (ViewerWindow* w = active(); w != nullptr) {
                        w->toggleOffice();
                      }
                    }});
    commands().add({.id = "edit.replace", .label = i18n::tr("viewer.word.replace"), .group = "Edit",
                    .shortcut = KeyChord{XKB_KEY_h, KeyMod::Ctrl},
                    .enabled = [this] { return active() != nullptr && active()->isWord(); },
                    .run = [this] {
                      if (ViewerWindow* w = active(); w != nullptr) {
                        w->replaceWords();
                      }
                    }});
    commands().add({.id = "view.find-tool", .label = i18n::tr("viewer.office.find"), .group = "View",
                    .shortcut = KeyChord{XKB_KEY_q, KeyMod::Alt}, // as in Word
                    .enabled = [this] { return active() != nullptr && active()->isWord(); },
                    .run = [this] {
                      if (ViewerWindow* w = active(); w != nullptr) {
                        w->findTool();
                      }
                    }});
    add("view.page-view", i18n::tr("viewer.commands.page-view"), "View", 0, 0, &ViewerWindow::openPageView);
    add("view.two-pages", i18n::tr("viewer.commands.two-pages"), "View", XKB_KEY_3, KeyMod::Ctrl, &ViewerWindow::toggleSpreads);
    add("view.text", i18n::tr("viewer.commands.text"), "View", XKB_KEY_4, KeyMod::Ctrl, &ViewerWindow::toggleFlowing);
    add("view.dark-paper", i18n::tr("viewer.commands.dark-paper"), "View", XKB_KEY_d, KeyMod::Ctrl, &ViewerWindow::toggleDarkPaper);
    commands().add({.id = "view.read-aloud", .label = i18n::tr("viewer.aloud.title"), .group = "View",
                    .shortcut = KeyChord{XKB_KEY_u, KeyMod::Ctrl | KeyMod::Shift},
                    .enabled = [this] { return active() != nullptr && active()->canReadAloud(); },
                    .run = [this] {
                      if (ViewerWindow* w = active(); w != nullptr) {
                        w->readAloud();
                      }
                    }});
    add("view.turn-left", i18n::tr("viewer.commands.turn-left"), "View", XKB_KEY_l, KeyMod::Ctrl, &ViewerWindow::turnPageLeft);
    add("view.turn-right", i18n::tr("viewer.commands.turn-right"), "View", XKB_KEY_r, KeyMod::Ctrl, &ViewerWindow::turnPageRight);
    add("view.turn-all-left", i18n::tr("viewer.commands.turn-all-left"), "View", XKB_KEY_l, KeyMod::Ctrl | KeyMod::Shift, &ViewerWindow::turnAllLeft);
    add("view.turn-all-right", i18n::tr("viewer.commands.turn-all-right"), "View", XKB_KEY_r, KeyMod::Ctrl | KeyMod::Shift, &ViewerWindow::turnAllRight);
    add("edit.undo", i18n::tr("viewer.commands.undo"), "Edit", XKB_KEY_z, KeyMod::Ctrl, &ViewerWindow::undo);
    add("edit.redo", i18n::tr("viewer.commands.redo"), "Edit", XKB_KEY_z, KeyMod::Ctrl | KeyMod::Shift, &ViewerWindow::redo);
    add("file.save", i18n::tr("viewer.commands.save"), "File", XKB_KEY_s, KeyMod::Ctrl, &ViewerWindow::save);
    add("view.toggle-sidebar", i18n::tr("viewer.commands.toggle-sidebar"), "View", XKB_KEY_F9, 0, &ViewerWindow::toggleSidebar);
    const auto tabs = [this](const char* id, const std::string& label, std::optional<KeyChord> key, void (ViewerTabs::*run)(),
                             std::optional<KeyChord> alternate = std::nullopt) {
      commands().add({.id = id, .label = label, .group = "Window", .shortcut = key,
                      .enabled = [this] { return activeTabs() != nullptr; },
                      .run = [this, run] {
                        if (ViewerTabs* t = activeTabs(); t != nullptr) {
                          (t->*run)();
                        }
                      },
                      .alternate = alternate});
    };
    // Ctrl+W closes the tab, the window only with its last tab; Close Window gives up Ctrl+W first: a held shortcut
    // cannot be taken.
    commands().add({.id = "window.close", .label = i18n::tr("desk.window.close"), .group = "Window", .run = [this] {
                      if (AppWindow* window = activeWindow()) {
                        closeWindow(*window);
                      }
                    }});
    tabs("window.close-tab", i18n::tr("viewer.commands.close-tab"), KeyChord{XKB_KEY_w, KeyMod::Ctrl}, &ViewerTabs::closeActive);
    const auto comparing = [this](const char* id, const std::string& label, const char* group, std::optional<KeyChord> key, bool begun,
                                  void (ViewerTabs::*run)()) {
      commands().add({.id = id, .label = label, .group = group, .shortcut = key,
                      .enabled = [this, begun] { return begun ? activeTabs() != nullptr && activeTabs()->comparing() : active() != nullptr && active()->isPdf(); },
                      .run = [this, run] {
                        if (ViewerTabs* t = activeTabs(); t != nullptr) {
                          (t->*run)();
                        }
                      }});
    };
    comparing("compare.with", i18n::tr("viewer.commands.compare"), "Tools", std::nullopt, false, &ViewerTabs::compareWith);
    comparing("compare.next", i18n::tr("viewer.compare.next"), "Tools", KeyChord{XKB_KEY_Down, KeyMod::Alt}, true, &ViewerTabs::nextChange);
    comparing("compare.previous", i18n::tr("viewer.compare.previous"), "Tools", KeyChord{XKB_KEY_Up, KeyMod::Alt}, true, &ViewerTabs::previousChange);
    comparing("compare.end", i18n::tr("viewer.compare.end"), "Tools", std::nullopt, true, &ViewerTabs::endCompare);
    tabs("view.next-tab", i18n::tr("viewer.commands.next-tab"), KeyChord{XKB_KEY_Tab, KeyMod::Ctrl}, &ViewerTabs::next);
    tabs("view.previous-tab", i18n::tr("viewer.commands.previous-tab"), KeyChord{XKB_KEY_ISO_Left_Tab, KeyMod::Ctrl | KeyMod::Shift},
         &ViewerTabs::previous, KeyChord{XKB_KEY_Tab, KeyMod::Ctrl | KeyMod::Shift});
    struct PaneKey {
      const char* id;
      std::string label;
      std::uint32_t sym;
      float dx;
      float dy;
    };
    for (const PaneKey& key : {PaneKey{"view.focus-left", i18n::tr("viewer.commands.focus-left"), XKB_KEY_Left, -1.0F, 0.0F},
                               PaneKey{"view.focus-right", i18n::tr("viewer.commands.focus-right"), XKB_KEY_Right, 1.0F, 0.0F},
                               PaneKey{"view.focus-up", i18n::tr("viewer.commands.focus-up"), XKB_KEY_Up, 0.0F, -1.0F},
                               PaneKey{"view.focus-down", i18n::tr("viewer.commands.focus-down"), XKB_KEY_Down, 0.0F, 1.0F}}) {
      commands().add({.id = key.id, .label = key.label, .group = "Window",
                      .shortcut = KeyChord{key.sym, KeyMod::Ctrl | KeyMod::Alt},
                      .enabled = [this] { return activeTabs() != nullptr; },
                      .run = [this, dx = key.dx, dy = key.dy] {
                        if (ViewerTabs* t = activeTabs(); t != nullptr) {
                          t->focusPane(dx, dy);
                        }
                      }});
    }
    const auto open = [this](const char* id, const std::string& label, std::uint32_t sym) {
      commands().add({.id = id, .label = label, .group = "File", .shortcut = KeyChord{sym, KeyMod::Ctrl},
                      .run = [this] { chooseFile(); }});
    };
    commands().add({.id = "file.new", .label = i18n::tr("viewer.commands.new-document"), .group = "File",
                    .shortcut = KeyChord{.sym = XKB_KEY_n, .modifiers = KeyMod::Ctrl},
                    .enabled = [this] { return activeTabs() != nullptr; },
                    .run = [this] { newDocument(*activeWindow()); }});
    open("file.open", i18n::tr("viewer.commands.open"), XKB_KEY_o);
    open("file.new-tab", i18n::tr("viewer.commands.new-tab"), XKB_KEY_t);
    // F11 belongs to the shared window.fullscreen command.
    commands().add({.id = "view.fullscreen", .label = i18n::tr("desk.window.full-screen"), .group = "View",
                    .enabled = [this] { return activeWindow() != nullptr; },
                    .run = [this] {
                      if (AppWindow* w = activeWindow(); w != nullptr) {
                        w->toggleFullscreen();
                      }
                    }});
    commands().add({.id = "view.leave-fullscreen", .label = i18n::tr("viewer.commands.leave-fullscreen"), .group = "View",
                    .shortcut = KeyChord{.sym = XKB_KEY_Escape, .modifiers = 0},
                    .enabled = [this] { return activeWindow() != nullptr && activeWindow()->fullscreen(); },
                    .run = [this] { activeWindow()->toggleFullscreen(); }});
  }

  ViewerTabs* ViewerApp::activeTabs() const {
    AppWindow* window = activeWindow();
    const auto it = window != nullptr ? m_windows.find(window) : m_windows.end();
    return it != m_windows.end() ? it->second.get() : nullptr;
  }

  ViewerWindow* ViewerApp::active() const {
    const ViewerTabs* tabs = activeTabs();
    return tabs != nullptr ? tabs->active() : nullptr;
  }

  desk::FileChooser* ViewerApp::chooser() {
    if (m_chooser == nullptr && bus() != nullptr) {
      m_chooser = std::make_unique<desk::FileChooser>(bus());
    }
    return m_chooser.get();
  }

  void ViewerApp::chooseFile() {
    AppWindow* window = activeWindow();
    if (window == nullptr || chooser() == nullptr) {
      return;
    }
    window->exportHandle([this, window](const std::string& parent) {
      m_chooser->openFile(parent, i18n::tr("viewer.commands.open-title"), [this, window](std::optional<std::filesystem::path> path) {
        // The window may have closed while the dialog showed.
        if (const auto it = m_windows.find(window); path && it != m_windows.end()) {
          openPaths(window, {*path}, {});
        }
      });
    });
  }

  void ViewerApp::chooseScans() {
    AppWindow* window = activeWindow();
    if (window == nullptr || chooser() == nullptr) {
      return;
    }
    window->exportHandle([this, window](const std::string& parent) {
      m_chooser->chooseFolder(parent, i18n::tr("viewer.scans.choose"), [this, window](std::optional<std::filesystem::path> path) {
        if (path && m_windows.contains(window)) {
          openPaths(window, {*path}, {});
        }
      });
    });
  }

  AppWindow& ViewerApp::createWindow() { return makeWindow(false); }

  AppWindow& ViewerApp::makeWindow(bool office) {
    AppWindow& window = addWindow({.appId = office ? std::string(kOfficeId) : info().id, .title = office ? i18n::tr("viewer.start.name") : info().name, .width = 1220, .height = 800,
                                       .minWidth = 480,
                                       .sidebarWidth = Tokens::componentSidebarWidth,
                                       .material = AppWindow::Material::Glass,
                                       .contentCard = true,
                                       .headerWhenFullscreen = false,
                                       .moreMenu = true,
                                       .moreTop = {"file.save", "file.save-copy", "file.print", "file.share", "edit.find"},
                                       .moreMenuYields = true,
                                       .sidebarToggle = true});
    m_windows[&window] = std::make_unique<ViewerTabs>(loop(), window, state(), m_text, m_files);
    if (office) {
      m_windows.at(&window)->setOffice();
    }
    m_windows.at(&window)->openDropped = [this, target = &window](const auto& paths) {
      return openPaths(target, paths, {});
    };
    m_windows.at(&window)->chooser = [this] { return chooser(); };
    return window;
  }

  AppWindow* ViewerApp::windowOf(bool office) const {
    if (AppWindow* window = activeWindow(); window != nullptr && m_windows.contains(window) && m_windows.at(window)->office() == office) {
      return window;
    }
    const auto it = std::ranges::find_if(m_windows, [&](const auto& one) { return one.second->office() == office; });
    return it != m_windows.end() ? it->first : nullptr;
  }

  void ViewerApp::show(bool office, const std::string& token) {
    AppWindow* window = windowOf(office);
    if (window == nullptr) {
      window = &makeWindow(office);
      window->open();
    }
    window->activate(token);
  }

  void ViewerApp::newDocument(AppWindow& window) {
    if (const auto all = starters(); !all.empty()) {
      m_windows.at(&window)->newDocument(all.front().path);
    }
  }

  void ViewerApp::activate(const std::string& activationToken) {
    // Started without a document: what a Viewer that ended left unsaved comes back by itself.
    if (activeWindow() == nullptr) {
      if (const auto waiting = UnsavedChanges::waiting(unsavedFolder(state())); !waiting.empty() && openPaths(nullptr, waiting, activationToken)) {
        return;
      }
    }
    show(false, activationToken);
  }

  void ViewerApp::open(const std::vector<std::string>& uris, const std::string& activationToken) {
    std::vector<std::filesystem::path> paths;
    for (const std::string& uri : uris) {
      const auto path = pathFromUri(uri);
      if (path.empty()) {
        kLog.warn("cannot open {}", uri);
        continue;
      }
      paths.push_back(path);
    }
    openPaths(windowOf(false), paths, activationToken);
  }

  bool ViewerApp::openPaths(AppWindow* target, const std::vector<std::filesystem::path>& paths, const std::string& token,
                            bool office) {
    if (target == nullptr) {
      target = windowOf(office);
    }
    // A drop or chooser brings no token: the window the user acted in mints one to raise another window.
    std::string activation = token;
    if (activation.empty() && target != nullptr && target->wlSurface() != nullptr) {
      activation = loop().wayland().requestActivationToken(target->wlSurface(), m_windows.at(target)->office() ? kOfficeId : info().id);
    }
    // A folder of scans becomes one PDF, and one of PDFs opens them.
    std::vector<std::filesystem::path> files;
    AppWindow* scans = nullptr;
    for (const auto& path : paths) {
      std::error_code ec;
      if (!std::filesystem::is_directory(path, ec)) {
        files.push_back(path);
        continue;
      }
      const bool fresh = target == nullptr;
      if (fresh) {
        target = &makeWindow(office);
        target->open();
      }
      const auto pictures = NewScans::picturesIn(path);
      if (auto pdfs = filesIn(path, isPdfPath); !pdfs.empty() && pdfs.size() >= pictures.size()) {
        files.insert(files.end(), std::make_move_iterator(pdfs.begin()), std::make_move_iterator(pdfs.end()));
        continue;
      }
      if (pictures.empty()) {
        m_windows.at(target)->say(i18n::tr("viewer.scans.no-pictures", "name", path.filename().string()));
      } else {
        m_windows.at(target)->newFromScans(pictures, true);
      }
      scans = target;
    }
    AppWindow* first = nullptr;
    std::uint64_t firstTab = 0;
    const auto groups = groupPaths(files, [](const auto& file) { return DirectoryScanner::isImagePath(file); });
    for (const auto& group : groups) {
      const auto& path = group.front();
      const auto file = FileId::read(path);
      AppWindow* existing = nullptr;
      if (file) {
        for (auto& [window, tabs] : m_windows) {
          // Without a token another window cannot come forward, so the file opens where the user acted.
          if (window != target && activation.empty()) {
            continue;
          }
          if (const auto id = tabs->reuse(path, *file, group)) {
            if (!first) {
              first = window;
              firstTab = *id;
            }
            existing = window;
            break;
          }
        }
      }
      if (existing != nullptr) {
        continue;
      }
      const bool fresh = target == nullptr;
      if (fresh) {
        target = &makeWindow(office);
      }
      const auto id = m_windows.at(target)->add(path, file, group, first != nullptr && groups.size() > kAtOnce);
      if (!first) {
        first = target;
        firstTab = id;
      }
      if (fresh) {
        target->open();
      }
    }
    // A launch carries one activation token. Keep insertion order and
    // activate only the first document, even when it was already open.
    if (first) {
      m_windows.at(first)->select(firstTab);
      first->activate(activation);
    } else if (scans) {
      scans->activate(activation);
    }
    return first != nullptr || scans != nullptr;
  }

  void ViewerApp::action(const std::string& name, const std::vector<std::string>& parameter, const std::string& token) {
    if (name == "office") { // dev.andromeda.Office.desktop: with files, or without
      std::vector<std::filesystem::path> paths;
      for (const std::string& uri : parameter) {
        if (auto path = pathFromUri(uri); !path.empty()) {
          paths.push_back(std::move(path));
        }
      }
      if (paths.empty() || !openPaths(windowOf(true), paths, token, true)) {
        show(true, token);
      }
      return;
    }
    if (name == "new-document") {
      show(true, token);
      newDocument(*windowOf(true));
      return;
    }
    if (name == "search" && parameter.size() == 1) {
      if (ViewerWindow* w = active(); w != nullptr) {
        w->searchFor(parameter.front());
      }
      return;
    }
    DeskApp::action(name, parameter, token);
  }

  void ViewerApp::windowClosed(AppWindow& window) { m_windows.erase(&window); }

} // namespace viewer
