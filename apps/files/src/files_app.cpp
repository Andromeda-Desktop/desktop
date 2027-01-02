#include "files_app.h"

#include "app/app_notifier.h"
#include "app/single_instance.h"
#include "core/blocking_pool.h"
#include "core/input/key_modifiers.h"
#include "core/log.h"
#include "dbus/picture_text/dbus_picture_text_client.h"
#include "dbus/session_bus.h"
#include "design_tokens.h"
#include "files_window.h"
#include "i18n/i18n.h"
#include "job_text.h"
#include "protocols/async_file_writer.h"
#include "protocols/uri.h"
#include "system/launch_context.h"
#include "tag_manager_sheet.h"
#include "terminal_pane.h"
#include "ui/controls/input.h"
#include "ui/files/file_format.h"
#include "select_pattern_sheet.h"
#include "settings_window.h"
#include "view_store.h"
#include "smart_folder_sheet.h"
#include "smart_folders.h"
#include "tokens/dialog.h"
#include "tokens/files.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <gio/gio.h>
#include <gio/gunixmounts.h>
#include <glib.h>
#include <string_view>
#include <sys/stat.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <xkbcommon/xkbcommon.h>

namespace fs = std::filesystem;

namespace {
  constexpr Logger kLog("files");

  constexpr int kAppIconPixels = 128; // the largest place shows at 44, on a screen of scale 2 or more
  // Print (mockup system-dialogs §3): preview left, 420 wide choices column right.
  constexpr std::uint32_t kPrintWidth = 960;
  constexpr std::uint32_t kPrintHeight = 560;
  constexpr std::uint32_t kPrintMinWidth = 760;
  constexpr std::uint32_t kPrintMinHeight = 480;
  // Open With (mockup §4) and the Access dialog (FILES-UI-SPEC §11).
  std::uint32_t chooserWidth() { return static_cast<std::uint32_t>(Tokens::componentDialogWidth); }
  constexpr std::uint32_t kChooserHeight = 640;
  constexpr std::uint32_t kAccessWidth = 400;
  constexpr std::uint32_t kAccessHeight = 280;
  constexpr std::uint32_t kDialogMinHeight = 240;
  constexpr std::uint32_t kPortalHeight = 360;
  constexpr std::uint32_t kWallpaperWidth = 400;
  constexpr std::uint32_t kWallpaperHeight = 420;

  constexpr std::array<std::string_view, ListColumnLayout::kCount> kListColumnNames{"date", "size", "kind", "dimensions", "duration", "artist"};

  // Only explicit folder creation may change the filesystem; the picker has its own guarded handler.
  bool allowedInPicker(std::string_view id) {
    return (id.starts_with("go.") && id != "go.trash") || id.starts_with("view.") || id.starts_with("picker.")
        || id == "file.open" || id == "edit.select-all" || id == "file.new-folder";
  }

  fs::path pathFromUri(const std::string& uri) {
    if (uri.find("://") == std::string::npos) {
      std::error_code ec;
      const fs::path abs = fs::absolute(uri, ec);
      return ec ? fs::path(uri) : abs.lexically_normal();
    }
    return uri::pathFromFileUri(uri).value_or("");
  }

  struct RevealGroup {
    fs::path folder;
    std::vector<std::string> names;
  };

  bool needsResolution(const fs::path& path) {
    return std::ranges::contains(path, fs::path(".."));
  }

  std::vector<RevealGroup> groupReveals(std::vector<fs::path> paths) {
    std::vector<RevealGroup> groups;
    std::map<fs::path, std::size_t> byFolder;
    std::set<fs::path> seen;
    for (auto& path : paths) {
      const auto name = path.filename();
      if (needsResolution(path)) {
        // Resolve the parent, not the revealed file: a symlink itself must stay selected.
        std::error_code ec;
        const auto folder = fs::canonical(path.parent_path(), ec);
        if (ec) {
          continue;
        }
        path = folder / name;
      } else {
        path = path.lexically_normal();
      }
      if (!seen.insert(path).second) {
        continue;
      }
      const auto [it, added] = byFolder.try_emplace(path.parent_path(), groups.size());
      if (added) {
        groups.push_back({it->first, {}});
      }
      if (!name.empty()) {
        groups[it->second].names.push_back(name.string());
      }
    }
    return groups;
  }
} // namespace

FilesApp::FilesApp(bool picker)
    : DeskApp({.id = picker ? kPickerAppId : kAppId, .name = "Files"}), m_picker(picker), m_folderSizes([this] {
        for (auto& [window, files] : m_windows) {
          files->folderSizesChanged();
        }
      }) {
  i18n::Service::instance().addDomain("files", ANDROMEDA_TRANSLATIONS_DIR);
  i18n::Service::instance().addDomain("terminal", ANDROMEDA_TERMINAL_TRANSLATIONS_DIR); // the terminal pane (andromeda-term)
}

void FilesApp::showFromFileManager(FileManager1::Show show, const std::vector<std::string>& uris,
                                   const std::string& startupId) {
  kLog.debug("FileManager1 show {} {} items", static_cast<int>(show), uris.size());
  if (show == FileManager1::Show::Folders) {
    open(uris, startupId);
    return;
  }
  if (show == FileManager1::Show::Items) {
    std::vector<fs::path> paths;
    for (const auto& item : uris) {
      fs::path path = item.starts_with('/') ? item : uri::pathFromFileUri(item).value_or("");
      if (!path.has_filename()) {
        path = path.parent_path();
      }
      if (!path.empty() && path.filename() != "." && path.filename() != "..") {
        paths.push_back(std::move(path));
      }
    }
    const auto reveal = [this, startupId](const std::vector<RevealGroup>& groups) {
      // The worker completion can follow Quit in the same deferred batch while Files is still alive.
      if (quitting()) {
        return;
      }
      AppWindow* target = nullptr;
      for (const auto& group : groups) {
        // An existing browser may belong to Photos or another workspace.
        FilesWindow& files = openWindow(group.folder);
        if (auto* window = windows().back().get(); window->isOpen()) {
          if (!group.names.empty()) {
            files.browser().revealNames(group.names);
          }
          target = window;
        }
      }
      if (target != nullptr && !startupId.empty()) {
        target->activate(startupId);
      }
    };
    if (std::ranges::any_of(paths, needsResolution)) {
      const std::vector<fs::path> asked = paths;
      BlockingPool::instance().run<std::vector<RevealGroup>>(
          asked, m_alive, [paths = std::move(paths)]() mutable { return groupReveals(std::move(paths)); },
          [reveal, hold = std::make_shared<Lease>(lease())](const std::vector<RevealGroup>& groups) { reveal(groups); });
    } else {
      reveal(groupReveals(std::move(paths)));
    }
    return;
  }
  for (const std::string& uri : uris) {
    const fs::path path = pathFromUri(uri);
    if (path.empty() || !path.has_parent_path()) {
      continue;
    }
    FilesWindow& w = openWindow(path.parent_path());
    w.selectNames({path.filename().string()});
    w.getInfo({path});
    if (windows().back()->isOpen()) {
      windows().back()->activate(startupId);
    }
  }
}

void FilesApp::search(const void* pane, const fs::path& folder, const std::string& text, std::string_view kind) {
  std::shared_ptr<bool>& walk = m_searchWalks[pane];
  walk = std::make_shared<bool>(true);
  const auto answer = [this, folder, text](const std::vector<std::shared_ptr<const FileInfo>>& rows) {
    for (auto& [window, files] : m_windows) {
      files->searchAnswered(folder, text, rows);
    }
  };
  m_index.searchWithStatus(
      text, kind,
      [folder, answer, current = std::weak_ptr<bool>(walk), kind = std::string(kind)](
          const std::string& asked, IndexSearch::Status status, IndexSearch::Rows rows) {
        if (status == IndexSearch::Status::Answered || folder.empty()) {
          answer(rows);
          return;
        }
        kLog.debug("search walks {}", folder.string());
        smart_folders::walk({.name = {}, .text = asked, .kind = kind, .days = 0, .folder = folder}, current, answer);
      },
      folder.string(), pane);
}

FilesApp::~FilesApp() {
  // A folder view changed just before the quit is still on a worker; a hung mount's holds the exit 2 s at most.
  view_store::flush(std::chrono::seconds(2));
  if (m_fileOps != nullptr) {
    for (const std::string& job : m_unattended.take()) {
      m_fileOps->cancel(job); // as a window does with its jobs when Files quits
    }
  }
  if (m_mounts != nullptr) {
    g_signal_handlers_disconnect_by_data(m_mounts, this);
    g_object_unref(m_mounts);
  }
}

picture_text::Client* FilesApp::pictureText() {
  if (!m_textClient && bus() != nullptr) {
    m_textClient = std::make_unique<picture_text::DbusClient>(bus()->connection());
    m_textSettings = std::make_unique<picture_text::SettingsFollower>(bus()->connection(), [] {});
  }
  return m_textClient.get();
}

picture_text::Settings FilesApp::pictureTextSettings() const {
  return m_textSettings ? m_textSettings->values() : picture_text::Settings{};
}

void FilesApp::exportObjects(SessionBus& bus) {
  if (!m_picker) {
    m_openFolders = std::make_unique<open_folders::Service>(
        bus, [this] { return openFolders(); },
        [this](std::function<void()> request) { whenStarted(std::move(request)); }
    );
  }
}

void FilesApp::startup() {
  loop().addSource(&m_watcher);
  m_settings.emplace("files", m_watcher, files_settings::parse, files_settings::write);
  files_settings::adoptState(*m_settings, state(), StateStore::pathFor(m_picker ? kAppId : kPickerAppId), m_picker);
  m_settingsChanged = m_settings->changed().connect([this] { applySettings(); });
  m_settingsEdited = m_settings->edited().connect([this](const FilesSettings& before) {
    for (auto& [window, files] : m_windows) {
      files->applySettings(before);
    }
  });
  if (bus() != nullptr) {
    m_fileOps = std::make_unique<FileOpsClient>(*bus());
    m_fileOps->setJobChangedCallback([this](const FileOpsClient::Job& job) { onJobChanged(job); });
    m_fileOps->setJobRemovedCallback([this](const std::string& job) {
      m_history.dropped(job);
      m_movesApplied.erase(job);
      for (auto& [appWindow, window] : m_windows) {
        window->onJobRemoved(job);
      }
    });
    m_notifier = std::make_unique<AppNotifier>(*this);
  } else {
    kLog.warn("no session bus: file operations are off");
  }
  loop().addSource(&m_thumbnails);
  m_thumbnails.keepReleasedUntil(loop().renderContext().idleCacheExpiry());
  loop().addSource(&m_index);
  m_tags = std::make_shared<TagIndex>([this] {
    for (auto& [window, files] : m_windows) {
      files->tagsChanged();
    }
  });
  // The kernel mount table, watched locally: GVolumeMonitor would start gvfs monitors over D-Bus at startup.
  m_mounts = g_unix_mount_monitor_get();
  const auto onMounts = +[](GUnixMountMonitor*, gpointer self) { static_cast<FilesApp*>(self)->refreshPlaces(); };
  g_signal_connect(m_mounts, "mounts-changed", G_CALLBACK(onMounts), this);
  addCommands();
  applySettings();
  if (m_picker) {
    if (bus() == nullptr) {
      kLog.error("the picker needs the session bus");
      quit(1);
      return;
    }
    m_portal = std::make_unique<PickerPortal>(
        *bus(), [this](std::uint64_t id, const PickerPortal::Request& request) { openPicker(id, request); },
        [this](std::uint64_t id) { closePicker(id); }
    );
    m_chooserPortal = std::make_unique<AppChooserPortal>(*bus(), AppChooserPortal::Handlers{
        .choose = [this](std::uint64_t id, const AppChooserPortal::ChooseRequest& r) { openChooser(id, r); },
        .updateChoices =
            [this](std::uint64_t id, const std::vector<std::string>& choices) {
              for (auto& [window, dialog] : m_dialogs) {
                if (dialog.id == id && dialog.chooser != nullptr) {
                  dialog.chooser->updateChoices(choices);
                }
              }
            },
        .access = [this](std::uint64_t id, const AppChooserPortal::AccessRequest& r) { openAccess(id, r); },
        .closed =
            [this](std::uint64_t id) {
              for (auto& [window, dialog] : m_dialogs) {
                if (dialog.id == id) {
                  dialog.answered = true;
                  closeWindow(*window);
                  return;
                }
              }
            },
    });
    m_systemPortals = std::make_unique<SystemPortals>(*bus(), SystemPortals::Handlers{
        .ask = [this](std::uint64_t id, const SystemPortals::Request& r) { openPortalSheet(id, r); },
        .closed =
            [this](std::uint64_t id) {
              for (auto& [window, dialog] : m_dialogs) {
                if (dialog.id == id && dialog.portal != nullptr) {
                  dialog.answered = true;
                  closeWindow(*window);
                  return;
                }
              }
            },
    });
    m_emailPortal = std::make_unique<EmailPortal>(*bus());
    m_printPortal = std::make_unique<PrintPortal>(
        *bus(), *m_notifier,
        PrintPortal::Handlers{
            .open = [this](std::uint64_t id, const PrintPortal::PrintRequest& r) { openPrint(id, r); },
            .closed =
                [this](std::uint64_t id) {
                  for (auto& [window, dialog] : m_dialogs) {
                    if (dialog.id == id && dialog.print != nullptr) {
                      dialog.answered = true;
                      closePrintSavePicker(dialog);
                      closeWindow(*window);
                      return;
                    }
                  }
                },
        },
        std::filesystem::path(g_get_user_state_dir()) / "andromeda" / "print.ini");
    m_portal->claim();
    m_openFoldersOfFiles = std::make_unique<open_folders::Client>(*bus(), kAppId, [this] { foldersChanged(); });
    // xdg-desktop-portal starts every backend at login only to read its properties.
    scheduleIdleQuit(std::chrono::seconds(10));
    return;
  }
  if (bus() != nullptr) {
    m_linkShare = std::make_unique<LinkShare>(*bus());
    m_linkShare->setChanged([this] { refreshPlaces(); });
    m_fileManager = std::make_unique<FileManager1>(
        *bus(), [this](FileManager1::Show show, const std::vector<std::string>& uris, const std::string& startupId) {
          SingleInstance::requireLiveOwner(quitting());
          showFromFileManager(show, uris, startupId);
        });
  }
}

void FilesApp::scheduleIdleQuit(std::chrono::seconds wait) {
  // D-Bus activation starts the picker again for the next request.
  m_idleQuit.start(wait, [this] {
    if (windows().empty() && m_portal->idle() && m_chooserPortal->idle() && m_systemPortals->idle() && m_emailPortal->idle()
        && m_printPortal->idle()
        && m_pendingTags.empty()) {
      quitWhenIdle();
    } else {
      scheduleIdleQuit(kIdleAfterDialog);
    }
  });
}

void FilesApp::openPicker(std::uint64_t id, const PickerPortal::Request& request) {
  using Kind = PickerPortal::Request::Kind;
  const std::string title = !request.title.empty() ? request.title
      : request.kind == Kind::Open                    ? (request.directory ? i18n::tr("files.picker.select-folder") : i18n::tr("files.picker.open-file"))
                                                      : i18n::tr("files.picker.save-file");
  AppWindow& window = addWindow({
      .appId = info().id,
      .title = title,
      .stateKey = "picker",
      .width = static_cast<std::uint32_t>(Tokens::componentFilesPickerOpenWidth),
      .height = static_cast<std::uint32_t>(Tokens::componentFilesPickerOpenHeight),
      .minWidth = 480,
      .minHeight = 320,
      .navigation = true,
      .sidebarWidth = 200.0F,
      .parentWindow = request.parentWindow,
      .contentFollowsSize = true,
      .stripInset = 2.0F,
  });
  // setPicker opens the start folder once it was looked at.
  auto& files = m_windows[&window] = std::make_unique<FilesWindow>(*this, window, fs::path{}, FilesWindow::Mode::Picker);
  files->setPicker(id, request);
  window.setCloseRequestedCallback([] {});
  window.setParentLostCallback([this, &window] {
    if (const auto found = m_windows.find(&window); found != m_windows.end())
      found->second->pickerCancel();
  });
  if (!window.open()) {
    pickerAnswered(id, {.response = 2, .uris = {}, .filter = {}});
    closeWindow(window);
    return;
  }
  if (files->pickerId())
    window.activate({});
}

void FilesApp::openPrint(std::uint64_t id, const PrintPortal::PrintRequest& request) {
  AppWindow& window = addWindow({.appId = info().id, .title = i18n::tr("files.window.print"), .stateKey = "print", .width = kPrintWidth,
                                 .height = kPrintHeight, .minWidth = kPrintMinWidth, .minHeight = kPrintMinHeight,
                                 .parentWindow = request.parentWindow});
  Dialog& dialog = m_dialogs[&window];
  dialog.id = id;
  const auto answered = [this, &window] {
    const auto it = m_dialogs.find(&window);
    if (it == m_dialogs.end() || it->second.answered || it->second.savingPdf)
      return false;
    it->second.answered = true;
    closePrintSavePicker(it->second);
    return true;
  };
  dialog.print = std::make_unique<PrintSheet>(
      loop(), request,
      PrintSheet::Callbacks{
          .print =
              [this, &window, answered, id](const PrintOptions& options, const std::string& printerLabel,
                                             int pages) {
                if (!answered())
                  return;
                m_printPortal->print(id, options, printerLabel, pages);
                closeWindow(window);
              },
          .savePdf =
              [this, &window, title = request.title] {
                std::string name = title.empty() ? i18n::tr("files.picker.document") : title;
                if (!name.ends_with(".pdf"))
                  name = fs::path(name).stem().string() + ".pdf";
                openPrintSavePicker(window, std::move(name));
              },
          .cancel =
              [this, &window] { closeWindow(window); },
          .rebuild = [&window] { window.requestRebuild(); },
      });
  window.setContentBuilder([sheet = dialog.print.get(), &window](Renderer& renderer, float width, float height) {
    return sheet->build(renderer, window.uiScale(), width, height);
  });
  window.setFirstKeyHandler([sheet = dialog.print.get(), &window](const KeyboardEvent& e) {
    return sheet->firstKey(e, window.input().focusedArea());
  });
  window.setKeyHandler([sheet = dialog.print.get()](const KeyboardEvent& e) { return sheet->key(e); });
  window.setCloseRequestedCallback([this, &window, id] {
    if (auto it = m_dialogs.find(&window); it != m_dialogs.end() && !it->second.answered) {
      it->second.answered = true;
      closePrintSavePicker(it->second);
      m_printPortal->cancel(id);
    }
  });
  window.setParentLostCallback([this, &window] { closeWindow(window); });
  if (!window.open()) {
    m_printPortal->cancel(id);
    m_dialogs.erase(&window);
    closeWindow(window);
    return;
  }
  window.activate({});
}

void FilesApp::openChooser(std::uint64_t id, const AppChooserPortal::ChooseRequest& request) {
  AppWindow& window = addWindow({.appId = info().id, .title = i18n::tr("files.window.open-with"), .stateKey = "open-with", .width = chooserWidth(),
                                 .height = kChooserHeight, .minWidth = chooserWidth(), .minHeight = kDialogMinHeight,
                                 .parentWindow = request.parentWindow});
  Dialog& dialog = m_dialogs[&window];
  dialog.id = id;
  dialog.chooser = std::make_unique<AppChooserSheet>(
      request,
      [this, &window](std::uint32_t response, const std::string& choice) {
        if (const auto it = m_dialogs.find(&window); it != m_dialogs.end() && !it->second.answered) {
          it->second.answered = true;
          m_chooserPortal->answerChoose(it->second.id, response, choice);
          closeWindow(window);
        }
      },
      [&window] { window.requestRebuild(); },
      [&window](Input& input) { window.input().setFocus(input.inputArea()); });
  window.setContentBuilder([chooser = dialog.chooser.get(), &window](Renderer&, float, float) {
    return chooser->build(window.uiScale());
  });
  if (!window.open()) {
    m_chooserPortal->answerChoose(id, 2, {});
    m_dialogs.erase(&window);
    closeWindow(window);
    return;
  }
  window.activate({});
}

void FilesApp::openPortalSheet(std::uint64_t id, const SystemPortals::Request& request) {
  const bool wide = request.kind == SystemPortals::Kind::Wallpaper;
  AppWindow& window = addWindow({.appId = info().id, .title = PortalSheet::titleFor(request), .stateKey = "portal",
                                 .width = wide ? kWallpaperWidth : kAccessWidth,
                                 .height = wide ? kWallpaperHeight : kPortalHeight,
                                 .minWidth = wide ? kWallpaperWidth : kAccessWidth, .minHeight = kDialogMinHeight,
                                 .parentWindow = request.parentWindow});
  Dialog& dialog = m_dialogs[&window];
  dialog.id = id;
  dialog.portal = std::make_unique<PortalSheet>(request, [this, &window](std::uint32_t response, const std::string& name) {
    if (const auto it = m_dialogs.find(&window); it != m_dialogs.end() && !it->second.answered) {
      it->second.answered = true;
      m_systemPortals->answer(it->second.id, response, name);
      closeWindow(window);
    }
  });
  window.setContentBuilder([portal = dialog.portal.get(), &window](Renderer&, float, float) {
    return portal->build(window.uiScale());
  });
  if (!window.open()) {
    m_systemPortals->answer(id, 2);
    m_dialogs.erase(&window);
    closeWindow(window);
    return;
  }
  window.activate({});
}

void FilesApp::openAccess(std::uint64_t id, const AppChooserPortal::AccessRequest& request) {
  AppWindow& window = addWindow({.appId = info().id, .title = request.title, .stateKey = "access", .width = kAccessWidth,
                                 .height = kAccessHeight, .minWidth = kAccessWidth, .minHeight = kDialogMinHeight,
                                 .parentWindow = request.parentWindow});
  Dialog& dialog = m_dialogs[&window];
  dialog.id = id;
  dialog.access = std::make_unique<AccessSheet>(
      request, [this, &window](std::uint32_t response, const std::vector<AppChooserPortal::AccessChoice>& choices) {
        if (const auto it = m_dialogs.find(&window); it != m_dialogs.end() && !it->second.answered) {
          it->second.answered = true;
          m_chooserPortal->answerAccess(it->second.id, response, choices);
          closeWindow(window);
        }
      });
  window.setContentBuilder([access = dialog.access.get(), &window](Renderer&, float, float) {
    return access->build(window.uiScale());
  });
  if (!window.open()) {
    m_chooserPortal->answerAccess(id, 2, {});
    m_dialogs.erase(&window);
    closeWindow(window);
    return;
  }
  window.activate({});
}

void FilesApp::closePicker(std::uint64_t id) {
  for (auto& [appWindow, window] : m_windows) {
    if (window->pickerId() == id) {
      window->retirePicker();
      closeWindow(*appWindow);
      return;
    }
  }
}

void FilesApp::pickFiles(std::string title, std::string acceptLabel,
                         std::function<void(std::vector<fs::path>)> done, bool directory, fs::path start) {
  const std::uint64_t id = m_nextLocalPick++;
  m_localPicks.emplace(id, std::move(done));
  PickerPortal::Request request;
  request.title = std::move(title);
  request.acceptLabel = std::move(acceptLabel);
  request.multiple = !directory;
  request.directory = directory;
  request.currentFolder = std::move(start);
  openPicker(id, request);
}

void FilesApp::openPrintSavePicker(AppWindow& parent, std::string currentName) {
  const auto found = m_dialogs.find(&parent);
  if (quitting() || parent.closeRequested() || found == m_dialogs.end() || found->second.answered ||
      found->second.savingPdf || found->second.savePicker)
    return;
  const std::uint64_t id = m_nextLocalPick++;
  const std::uint64_t printId = found->second.id;
  found->second.savePicker = id;
  m_localSavePicks.emplace(id, [this, parent = &parent, printId, id](std::optional<pdfSave::Target> target) {
    const auto current = m_dialogs.find(parent);
    if (current == m_dialogs.end() || current->second.id != printId || current->second.savePicker != id)
      return;
    current->second.savePicker.reset();
    if (!target || quitting() || parent->closeRequested() || current->second.answered)
      return;
    const auto chosen = target->path;
    current->second.savingPdf = m_printPortal->savePdf(printId, std::move(*target),
        [this, parent, printId, chosen](pdfSave::Result result) {
          const auto dialog = m_dialogs.find(parent);
          if (dialog == m_dialogs.end() || dialog->second.id != printId)
            return;
          dialog->second.savingPdf = false;
          if (quitting() || parent->closeRequested() || dialog->second.answered)
            return;
          if (result == pdfSave::Result::Changed) {
            dialog->second.retrySave = chosen;
            openPrintSavePicker(*parent, chosen.filename().string());
            return;
          }
          dialog->second.answered = true;
          closeWindow(*parent);
        });
  });
  PickerPortal::Request request;
  request.kind = PickerPortal::Request::Kind::Save;
  request.title = i18n::tr("files.picker.save-pdf");
  request.acceptLabel = i18n::tr("files.picker.save");
  request.printCopyOnly = true;
  request.printRetry = !found->second.retrySave.empty();
  request.currentName = request.printRetry ? found->second.retrySave.filename().string() : std::move(currentName);
  if (request.printRetry)
    request.currentFolder = found->second.retrySave.parent_path();
  openPicker(id, request);
}

void FilesApp::closePrintSavePicker(Dialog& dialog) {
  if (const auto child = std::exchange(dialog.savePicker, std::nullopt)) {
    m_localSavePicks.erase(*child);
    closePicker(*child);
  }
}

bool FilesApp::pickerAnswered(std::uint64_t id, const PickerPortal::Answer& answer) {
  if (auto it = m_localSavePicks.find(id); it != m_localSavePicks.end()) {
    auto done = std::move(it->second);
    m_localSavePicks.erase(it);
    done(answer.response == 0 ? answer.saveTarget : std::nullopt);
    return true;
  }
  if (auto it = m_localPicks.find(id); it != m_localPicks.end()) {
    auto done = std::move(it->second);
    m_localPicks.erase(it);
    std::vector<fs::path> files;
    for (const std::string& uri : answer.response == 0 ? answer.uris : std::vector<std::string>{}) {
      if (auto path = uri::pathFromFileUri(uri)) {
        files.emplace_back(*path);
      }
    }
    done(std::move(files));
    return true;
  }
  return m_portal != nullptr && m_portal->answer(id, answer);
}

namespace {
  struct FileStamp {
    bool exists = false;
    std::uint64_t inode = 0;
    std::int64_t mtimeNs = 0;
  };
  FileStamp stampOf(const fs::path& file) {
    struct stat st {};
    if (::stat(file.c_str(), &st) != 0) {
      return {};
    }
    return {.exists = true, .inode = static_cast<std::uint64_t>(st.st_ino),
            .mtimeNs = static_cast<std::int64_t>(st.st_mtim.tv_sec) * 1'000'000'000 + st.st_mtim.tv_nsec};
  }
} // namespace

void FilesApp::tagWhenWritten(const fs::path& file, std::vector<std::string> tags) {
  const FileStamp before = stampOf(file);
  m_pendingTags.push_back({.file = file, .tags = std::move(tags), .deadline = std::chrono::steady_clock::now() + kTagWaitTime,
                           .existed = before.exists, .inode = before.inode, .mtimeNs = before.mtimeNs});
  if (m_tagPoll.active()) {
    return;
  }
  m_tagPoll.startRepeating(std::chrono::milliseconds(500), [this] {
    const auto now = std::chrono::steady_clock::now();
    std::erase_if(m_pendingTags, [&](const PendingTags& p) {
      const FileStamp stamp = stampOf(p.file);
      const bool written = stamp.exists && (!p.existed || stamp.inode != p.inode || stamp.mtimeNs != p.mtimeNs);
      if (written && m_fileOps != nullptr) {
        // No window started this: a refused start shows as a notification.
        m_fileOps->reportStartFailures(
            [this](const std::string& reason, std::function<void()>) {
              if (m_notifier != nullptr) {
                m_notifier->notify({.body = i18n::tr("files.job.start-failed", "error", reason)}, {},
                                   [this](const std::string& token, int) { activate(token); });
              }
            },
            [&] { m_fileOps->setTags({p.file}, p.tags, "add"); });
        return true;
      }
      return now > p.deadline;
    });
    if (m_pendingTags.empty()) {
      m_tagPoll.stop();
    }
  });
}

std::vector<fs::path> FilesApp::openFolders() const {
  if (m_openFoldersOfFiles != nullptr) {
    return m_openFoldersOfFiles->folders();
  }
  std::vector<fs::path> open;
  for (const auto& [window, files] : m_windows) {
    if (!files->isPicker() && !files->isPhotos() && window->isOpen()) {
      open.append_range(files->folders());
    }
  }
  // A tab in a vault that was locked from elsewhere still shows its folder, which is an empty one outside the vault now.
  std::erase_if(open, [this](const fs::path& folder) {
    return std::ranges::any_of(m_vaults.list(), [&](const Vaults::Vault& vault) {
      return std::ranges::mismatch(vault.mount, folder).in1 == vault.mount.end() && !Vaults::unlocked(vault);
    });
  });
  return m_folderUse.order(std::move(open));
}

void FilesApp::folderUsed(const fs::path& folder) {
  m_folderUse.used(folder);
  foldersChanged();
}

void FilesApp::foldersChanged() {
  if (m_openFolders != nullptr) {
    m_openFolders->check();
  }
  for (auto& [window, files] : m_windows) {
    if (files->isPicker()) {
      files->openFoldersChanged();
    }
  }
}

void FilesApp::refreshPlaces() {
  for (auto& [window, files] : m_windows) {
    files->refreshPlaces();
  }
  if (!m_picker) {
    foldersChanged(); // a vault was locked, a drive is gone
  }
}

void FilesApp::readPlaceFacts() {
  readVolumes();
  readPins();
  readAndroidPlaces();
}

void FilesApp::readAndroidPlaces() {
  if (std::exchange(m_androidRead.busy, true)) {
    m_androidRead.again = true;
    return;
  }
  const fs::path folder = androidPlacesFolder();
  BlockingPool::instance().run<std::vector<AndroidPlace>>(
      folder, m_alive, [folder] { return ::readAndroidPlaces(folder); },
      [this](std::vector<AndroidPlace> places) {
        m_androidRead.busy = false;
        for (AndroidPlace& place : places) {
          place.icon = m_appIcons.resolve(place.desktopId(), kAppIconPixels);
        }
        if (places != m_androidPlaces) {
          m_androidPlaces = std::move(places);
          placeFactsChanged();
        }
        if (std::exchange(m_androidRead.again, false)) {
          readAndroidPlaces();
        }
      }
  );
}

void FilesApp::readVolumes() {
  if (std::exchange(m_volumeRead.busy, true)) {
    m_volumeRead.again = true;
    return;
  }
  BlockingPool::instance().run<std::vector<Volume>>(
      m_alive, [] { return listVolumes(); },
      [this](const std::vector<Volume>& volumes) {
        m_volumeRead.busy = false;
        // Only what shows counts: free bytes move all the time on a busy drive.
        const bool changed = !std::ranges::equal(m_volumes, volumes, [](const Volume& a, const Volume& b) {
          return a.mountPoint == b.mountPoint && a.name == b.name && a.removable == b.removable &&
                 formatFileSize(a.totalBytes) == formatFileSize(b.totalBytes) &&
                 formatFileSize(a.freeBytes) == formatFileSize(b.freeBytes);
        });
        m_volumes = volumes;
        if (changed) {
          placeFactsChanged();
        }
        if (std::exchange(m_volumeRead.again, false)) {
          readVolumes();
        }
      }
  );
}

void FilesApp::readPins() {
  if (std::exchange(m_pinRead.busy, true)) {
    m_pinRead.again = true;
    return;
  }
  const std::vector<fs::path> pins = m_pins.paths();
  BlockingPool::instance().run<std::set<fs::path>>(
      pins, m_alive,
      [pins] {
        std::set<fs::path> gone;
        for (const fs::path& pin : pins) {
          std::error_code ec;
          if (!fs::is_directory(pin, ec)) {
            gone.insert(pin);
          }
        }
        return gone;
      },
      [this](const std::set<fs::path>& gone) {
        m_pinRead.busy = false;
        if (gone != m_gonePins) {
          m_gonePins = gone;
          placeFactsChanged();
        }
        if (std::exchange(m_pinRead.again, false)) {
          readPins();
        }
      }
  );
}

void FilesApp::placeFactsChanged() {
  for (auto& [window, files] : m_windows) {
    files->placeFactsChanged();
  }
}

void FilesApp::ejecting(const std::filesystem::path& mount) {
  if (FilesWindow* active = activeFilesWindow()) {
    active->ejecting(mount);
  }
}

void FilesApp::unmounted(const std::filesystem::path& mount, const std::string& error, bool unplug) {
  const FilesWindow* active = activeFilesWindow();
  for (auto& [window, files] : m_windows) {
    files->unmounted(mount, error, unplug, files.get() == active);
  }
}

void FilesApp::setCopiedEdit(CopiedEdit edit) {
  m_copiedEdit = std::move(edit);
  for (const auto& [surface, window] : m_windows) {
    window->copiedEditChanged();
  }
}

photo_copy::Want FilesApp::sendAs() {
  return {.smaller = state().get<bool>("/photos/send_smaller", false), .place = state().get<bool>("/photos/send_place", true)};
}

void FilesApp::setSendAs(photo_copy::Want want) {
  state().set("/photos/send_smaller", want.smaller);
  state().set("/photos/send_place", want.place);
}

AppWindow& FilesApp::createWindow() {
  // Photos shares this process but is its own app: its own dock icon and window, nothing saved into Files.
  const bool photos = std::exchange(m_nextPhotos, false);
  AppWindow& window = addWindow({
      .appId = photos ? std::string("dev.andromeda.Photos") : info().id,
      .title = photos ? i18n::tr("files.window.photos") : info().name,
      .stateKey = photos ? std::string("photos") : std::string("main"),
      .navigation = !photos,
      .sidebarWidth = 240.0F,
      .moreMenu = !photos,
      .moreTop = {"file.new-tab", "view.split", std::string(AppWindow::kFindCommand), "window.shortcuts", "app.settings"},
      .sidebarToggle = !photos,
      .sidebarResizable = !photos,
      .contentFollowsSize = true,
      .firstWidth = {.fraction = photos ? 0.0F : Tokens::componentFilesFirstWidthFraction,
                     .minimum = static_cast<std::uint32_t>(Tokens::componentFilesFirstMinWidth),
                     .maximum = static_cast<std::uint32_t>(Tokens::componentFilesFirstMaxWidth)},
      .firstHeight = {.fraction = photos ? 0.0F : Tokens::componentFilesFirstHeightFraction,
                      .minimum = static_cast<std::uint32_t>(Tokens::componentFilesFirstMinHeight),
                      .maximum = static_cast<std::uint32_t>(Tokens::componentFilesFirstMaxHeight)},
      .stripInset = 2.0F,
  });
  const bool plainLaunch = m_nextLocation.empty() && !m_picker;
  const bool reopen = plainLaunch && (photos || settings().start == FilesSettings::Start::Last);
  std::string last = plainLaunch && !photos && settings().start == FilesSettings::Start::Folder ? settings().startFolder
      : reopen ? state().get<std::string>("/files/last_place", "") : "";
  // The folder is not looked at here (its mount may not answer): the browser gives way to home if it is not there.
  const bool lastFolder = last.starts_with('/');
  fs::path location = !m_nextLocation.empty() ? m_nextLocation : lastFolder ? fs::path(last) : fs::path(g_get_home_dir());
  m_nextLocation.clear();
  // Read before the window exists: its first navigation saves its single tab over the saved ones.
  const nlohmann::json savedTabs = reopen && settings().restoreTabs ? state().get<nlohmann::json>("/files/tabs", nlohmann::json{}) : nlohmann::json{};
  auto& files = m_windows[&window] = std::make_unique<FilesWindow>(
      *this, window, std::move(location), photos ? FilesWindow::Mode::Photos : FilesWindow::Mode::Files);
  if (lastFolder) {
    files->fallBackTo(g_get_home_dir());
  } else if (!last.empty()) {
    files->reopenPlace(last);
  }
  if (plainLaunch) {
    files->restoreTabs(savedTabs);
  }
  if (!m_picker) {
    // Once the window is open: the jobs that the last one left behind show in it.
    DeferredCall::callLaterIfAlive(m_alive, [this] {
      if (const std::set<std::string> jobs = m_unattended.take(); !jobs.empty()) {
        handOverJobs(jobs);
      }
    });
  }
  return window;
}

void FilesApp::gpuLost() {
  m_thumbnails.abandonGpuResources();
  for (auto& [window, dialog] : m_dialogs) {
    if (dialog.print) {
      dialog.print->abandonGpuResources();
    }
  }
}

void FilesApp::windowClosed(AppWindow& window) {
  if (m_picker) {
    scheduleIdleQuit(kIdleAfterDialog);
  }
  if (&window == m_settingsAppWindow) {
    m_settingsWindow.reset();
    m_settingsAppWindow = nullptr;
    return;
  }
  if (const auto it = m_dialogs.find(&window); it != m_dialogs.end()) {
    closePrintSavePicker(it->second);
    // Closed from the frame: the request ends as cancelled.
    if (!it->second.answered && it->second.print != nullptr) {
      m_printPortal->cancel(it->second.id);
    } else if (!it->second.answered && it->second.portal != nullptr) {
      m_systemPortals->answer(it->second.id, 1);
    } else if (!it->second.answered && m_chooserPortal != nullptr) {
      if (it->second.chooser != nullptr) {
        m_chooserPortal->answerChoose(it->second.id, 1, {});
      } else {
        m_chooserPortal->answerAccess(it->second.id, 1, {});
      }
    }
    m_dialogs.erase(it);
    return;
  }
  if (const auto it = m_windows.find(&window); it != m_windows.end()) {
    if (const auto id = it->second->pickerId()) {
      // Closed from the window frame or Ctrl+W: the request ends as cancelled.
      pickerAnswered(*id, {.response = 1, .uris = {}, .filter = {}});
    }
    // The picker service opens no Files window: its windows cancel their own jobs.
    const std::set<std::string> jobs = m_picker ? std::set<std::string>() : it->second->takeJobs();
    m_windows.erase(it);
    foldersChanged();
    handOverJobs(jobs);
  }
}

void FilesApp::rememberImport(std::vector<fs::path> files, fs::path dest) {
  // A conflict the user skipped copied nothing: only a photo that is now in the destination counts as imported (same
  // name and size), so a skipped one is offered again next time.
  std::vector<fs::path> paths = files;
  paths.push_back(dest);
  BlockingPool::instance().run(paths, [this, files = std::move(files), dest = std::move(dest),
                                       alive = std::weak_ptr<bool>(m_alive)] {
    std::vector<fs::path> done;
    for (const fs::path& f : files) {
      std::error_code a;
      std::error_code b;
      const auto size = fs::file_size(f, a);
      if (!a && fs::file_size(dest / f.filename(), b) == size && !b) {
        done.push_back(f);
      }
    }
    DeferredCall::callLaterIfAlive(alive, [this, done = std::move(done), dest] {
      m_imports.remember(done);
      kLog.debug("imported {} files to {}", done.size(), dest.string());
    });
  });
}

bool FilesApp::handOverJobs(const std::set<std::string>& jobs) {
  for (auto& [window, files] : m_windows) {
    if (window->isOpen() && !files->isPicker()) {
      files->adoptJobs(jobs); // replay current state, including an already waiting conflict
      return true;
    }
  }
  if (m_picker || m_fileOps == nullptr) {
    return false;
  }
  for (const std::string& path : jobs) {
    const FileOpsClient::Job* job = m_fileOps->job(path);
    m_unattended.leave(path, job, [this](const std::string& waiting) { m_fileOps->cancel(waiting); });
    if (job != nullptr && job->finished()) {
      onJobChanged(FileOpsClient::Job(*job)); // it ended while the window closed: no change follows
    }
  }
  return true;
}

bool FilesApp::adoptLateDropJob(const std::string& path) { return handOverJobs({path}); }

FilesWindow& FilesApp::openWindow(const fs::path& location) {
  m_nextLocation = location;
  // GVolumeMonitor starts the gvfs monitors over D-Bus: after the first frame, never in the picker.
  if (!m_picker && m_drives == nullptr) {
    m_drivesStart.start(std::chrono::milliseconds(300), [this] {
      if (m_drives == nullptr) {
        m_drives = std::make_unique<Drives>([this] { refreshPlaces(); });
        refreshPlaces();
      }
    });
  }
  AppWindow& window = createWindow();
  if (!window.open()) {
    // Keep the reference valid for this dispatch, but never retain a failed toplevel as a usable window.
    closeWindow(window);
  }
  return *m_windows.at(&window);
}

FilesWindow* FilesApp::activeFilesWindow() const {
  AppWindow* window = activeWindow();
  if (window == nullptr) {
    return nullptr;
  }
  const auto it = m_windows.find(window);
  return it != m_windows.end() ? it->second.get() : nullptr;
}

void FilesApp::activate(const std::string& activationToken) {
  if (m_picker) {
    return;
  }
  // Photos windows share this process but are another app: activating Files raises a Files window or opens one.
  const AppWindow* active = activeWindow();
  AppWindow* target = nullptr;
  for (const auto& [window, files] : m_windows) {
    if (!window->acceptsLaunch() || files->isPicker() || files->isPhotos()) {
      continue;
    }
    if (window == active) {
      target = window;
      break;
    }
    if (target == nullptr || window->focusOrder() > target->focusOrder()) {
      target = window;
    }
  }
  if (target == nullptr) {
    openWindow({});
    target = windows().back().get();
  }
  if (target->isOpen()) {
    target->activate(activationToken);
  }
}

void FilesApp::open(const std::vector<std::string>& uris, const std::string& activationToken) {
  if (m_picker) {
    return;
  }
  std::vector<fs::path> targets; // an empty one is Recents
  std::vector<fs::path> paths;
  for (const std::string& uri : uris) {
    if (uri == "recent:///") {
      targets.emplace_back();
      continue;
    }
    fs::path path = pathFromUri(uri);
    if (path.empty()) {
      kLog.warn("cannot open {}", uri);
      continue;
    }
    targets.push_back(path);
    paths.push_back(std::move(path));
  }
  askFolders(std::move(paths), [this, targets = std::move(targets), activationToken](const std::vector<bool>& folders) {
    std::size_t looked = 0;
    for (const fs::path& path : targets) {
      if (path.empty()) {
        auto& recent = openWindow({});
        recent.goRecents();
        if (auto* window = windows().back().get(); window->isOpen()) window->activate(activationToken);
        continue;
      }
      const bool folder = folders[looked++];
      const fs::path dir = folder ? path : path.parent_path();
      // A window that already shows the folder comes to the front instead of a second one.
      const auto shown = std::ranges::find_if(m_windows, [&dir](const auto& entry) {
        return entry.first->acceptsLaunch() && !entry.second->isPicker() && !entry.second->isPhotos()
            && entry.second->location() == dir;
      });
      AppWindow* window = shown != m_windows.end() ? shown->first : nullptr;
      FilesWindow& w = window != nullptr ? *shown->second : openWindow(dir);
      if (window == nullptr) {
        window = windows().back().get();
      }
      if (!folder) {
        // A file opens its folder; selecting it there is the reveal behaviour.
        w.selectNames({path.filename().string()});
      }
      if (window->isOpen()) {
        window->activate(activationToken);
      }
    }
    if (windows().empty()) {
      activate(activationToken);
    }
  });
}

void FilesApp::askFolders(std::vector<fs::path> paths, std::function<void(const std::vector<bool>&)> then) {
  if (paths.empty()) {
    then({});
    return;
  }
  // The lease keeps the app for the window that comes with the answer.
  BlockingPool::instance().run<std::vector<bool>>(
      paths, m_alive,
      [paths] {
        std::vector<bool> folders;
        folders.reserve(paths.size());
        for (const fs::path& path : paths) {
          std::error_code ec;
          folders.push_back(fs::is_directory(path, ec));
        }
        return folders;
      },
      [this, then = std::move(then), hold = std::make_shared<Lease>(lease())](const std::vector<bool>& folders) {
        if (!quitting()) {
          then(folders);
        }
      }
  );
}

void FilesApp::action(const std::string& name, const std::vector<std::string>& parameter, const std::string& activationToken) {
  // These answer sheets and dialogs or type into a terminal for E2E scripts; any session client can call
  // ActivateAction, so they need the test environment.
  static const bool testHooks = std::getenv("DESK_FILES_TEST") != nullptr;
  static constexpr std::array<std::string_view, 7> kTestOnly{"sheet.password", "drive.erase", "terminal.type",
                                                             "terminal.dump", "chooser.", "portal.", "access."};
  if (!testHooks && std::ranges::any_of(kTestOnly, [&](std::string_view p) {
        return p.ends_with('.') ? name.starts_with(p) : name == p;
      })) {
    kLog.warn("action {} is for tests only (DESK_FILES_TEST)", name);
    return;
  }
  if (name == "new-window") { // the desktop entry's New Window and Super+E: a window at home beside any open ones
    openWindow(fs::path(g_get_home_dir()));
    if (!windows().empty() && windows().back()->isOpen()) {
      windows().back()->activate(activationToken);
    }
    return;
  }
  if (name == "gallery") { // Photos (dev.andromeda.Photos.desktop): a photo in the Gallery, else Pictures as a Gallery
    const fs::path photo = parameter.empty() ? fs::path() : pathFromUri(parameter.front());
    std::vector<fs::path> asked;
    if (!photo.empty()) {
      asked.push_back(photo);
    }
    askFolders(std::move(asked), [this, photo, activationToken](const std::vector<bool>& folder) {
      m_nextPhotos = true;
      if (photo.empty()) {
        // Photos opened on its own: the whole photo library, not the few files at the top of Pictures.
        const char* pictures = g_get_user_special_dir(G_USER_DIRECTORY_PICTURES);
        FilesWindow& w = openWindow(pictures != nullptr ? fs::path(pictures) : fs::path(g_get_home_dir()) / "Pictures");
        w.showPhotos();
      } else if (folder.front()) {
        FilesWindow& w = openWindow(photo);
        w.setView(FileBrowser::View::Gallery);
      } else {
        FilesWindow& w = openWindow(photo.parent_path());
        w.showInGallery(photo.filename().string());
      }
      if (!windows().empty() && windows().back()->isOpen()) {
        windows().back()->activate(activationToken);
      }
    });
    return;
  }
  FilesWindow* window = activeFilesWindow();
  if (name == "go" && window != nullptr && !parameter.empty()) {
    window->go(pathFromUri(parameter.front()));
  } else if (name == "trash") { // the dock's Trash: shown in a plain Files window, brought to the front
    FilesWindow* target = window != nullptr && !window->isPicker() && !window->isPhotos() ? window : nullptr;
    if (target == nullptr) {
      target = &openWindow(fs::path(g_get_home_dir()));
    }
    target->goTrash();
    const auto it = std::ranges::find_if(m_windows, [&](const auto& entry) { return entry.second.get() == target; });
    if (it != m_windows.end() && it->first->isOpen()) {
      it->first->activate(activationToken);
    }
  } else if (name == "storage" && window != nullptr && !window->isPicker()) {
    window->showStorage();
  } else if (name == "vault.new" && window != nullptr && !window->isPicker() && !parameter.empty()) {
    window->askNewVault(parameter.front());
  } else if (name == "sheet.password" && window != nullptr && !parameter.empty()) {
    window->submitSheetPassword(parameter.front());
  } else if (name == "drive.erase" && window != nullptr) {
    window->eraseDrive();
  } else if (name == "phone.open" && window != nullptr && !window->isPicker() && !parameter.empty()) {
    window->showPhone(parameter.front());
  } else if (name == "phone.import-view" && window != nullptr) {
    window->showPhoneImport();
  } else if (name == "phone.pick" && window != nullptr && !parameter.empty()) {
    std::size_t index = 0;
    if (std::from_chars(parameter.front().data(), parameter.front().data() + parameter.front().size(), index).ec ==
        std::errc{}) {
      window->phonePick(index);
    }
  } else if (name == "phone.import" && window != nullptr) {
    window->phoneImport(!parameter.empty() && parameter.front() == "all");
  } else if (name == "drive.mount" && window != nullptr && !window->isPicker() && !parameter.empty()) {
    window->mountDrive(parameter.front());
  } else if (name == "vault.unlock" && window != nullptr && !window->isPicker() && !parameter.empty()) {
    window->askUnlockVault(parameter.front());
  } else if (name == "vault.lock" && window != nullptr && !parameter.empty()) {
    window->lockVault(parameter.front());
  } else if (name.starts_with("pattern.") && window != nullptr && window->patternSheet() != nullptr) {
    SelectPatternSheet* sheet = window->patternSheet();
    if (name == "pattern.text" && !parameter.empty()) {
      sheet->setPattern(parameter.front(), true);
    } else if (name == "pattern.mode" && !parameter.empty()) {
      sheet->setMode(parameter.front() == "regex" ? SelectPatternSheet::Mode::Regex : SelectPatternSheet::Mode::Wildcard);
    } else if (name == "pattern.select" || name == "pattern.deselect") {
      sheet->apply(name == "pattern.select");
    }
  } else if (name == "compress.set" && window != nullptr && window->compressSheet() != nullptr && parameter.size() >= 2) {
    window->compressSheet()->set(parameter[0], parameter[1]);
  } else if (name == "compress.submit" && window != nullptr && window->compressSheet() != nullptr) {
    window->compressSheet()->submit();
  } else if (name == "extract.password" && window != nullptr && window->extractSheet() != nullptr && !parameter.empty()) {
    window->extractSheet()->setPassword(parameter.front());
  } else if (name == "extract.submit" && window != nullptr && window->extractSheet() != nullptr) {
    window->extractSheet()->submit();
  } else if (name == "rename.set" && window != nullptr && window->batchRenameSheet() != nullptr && parameter.size() >= 2) {
    window->batchRenameSheet()->set(parameter[0], parameter[1]);
  } else if (name == "rename.submit" && window != nullptr && window->batchRenameSheet() != nullptr) {
    window->batchRenameSheet()->submit();
  } else if (name == "smart.set" && window != nullptr && window->smartSheet() != nullptr && parameter.size() >= 2) {
    window->smartSheet()->set(parameter[0], parameter[1]);
  } else if (name == "smart.save" && window != nullptr && window->smartSheet() != nullptr) {
    window->smartSheet()->submit();
  } else if (name == "smart.go" && window != nullptr && !parameter.empty()) {
    window->goSmart(parameter.front());
  } else if (name == "pane.activate" && window != nullptr && !parameter.empty()) {
    window->activatePane(parameter.front() == "1" ? 1 : 0);
  } else if (name == "terminal.type" && window != nullptr && window->terminal() != nullptr && !parameter.empty()) {
    window->terminal()->sendText(parameter.front());
  } else if (name == "terminal.dump" && window != nullptr && window->terminal() != nullptr) {
    kLog.info("terminal screen:\n{}", window->terminal()->screenText());
  } else if (name.starts_with("tags.") && window != nullptr) {
    tagAction(*window, name, parameter);
  } else if (name == "select" && window != nullptr) {
    window->selectNames(parameter);
  } else if (name == "picker.name" && window != nullptr && !parameter.empty()) {
    window->setPickerName(parameter.front());
  } else if (name.starts_with("chooser.") || name.starts_with("access.") || name.starts_with("portal.")) {
    dialogAction(name, parameter);
    return;
  } else {
    DeskApp::action(name, parameter, activationToken);
    return;
  }
  if (AppWindow* w = activeWindow()) {
    w->activate(activationToken);
  }
}

void FilesApp::tagAction(FilesWindow& window, const std::string& name, const std::vector<std::string>& parameter) {
  // E2E: tags.<edit> with [tag, value] on the open Tags sheet.
  TagManagerSheet* sheet = window.tagManager();
  if (sheet == nullptr) {
    return;
  }
  const std::string tag = parameter.empty() ? std::string() : parameter[0];
  const std::string value = parameter.size() > 1 ? parameter[1] : std::string();
  if (name == "tags.select") {
    sheet->select(tag);
  } else if (name == "tags.rename") {
    sheet->rename(tag, value);
  } else if (name == "tags.move") {
    sheet->move(tag, value == "up" ? -1 : 1);
  } else if (name == "tags.sidebar") {
    sheet->setSidebar(tag, value == "on");
  } else if (name == "tags.color" && value.size() == 7 && value[0] == '#') {
    sheet->setColor(tag, static_cast<std::uint32_t>(std::stoul(value.substr(1), nullptr, 16)));
  } else if (name == "tags.delete") {
    sheet->remove(tag);
  } else if (name == "tags.new") {
    sheet->addTag();
  } else if (name == "tags.done") {
    sheet->done();
  }
}

void FilesApp::dialogAction(const std::string& name, const std::vector<std::string>& parameter) {
  // The active dialog, else the newest: a headless test has no keyboard focus.
  Dialog* dialog = nullptr;
  if (const auto it = m_dialogs.find(activeWindow()); it != m_dialogs.end()) {
    dialog = &it->second;
  } else if (!m_dialogs.empty()) {
    dialog = &std::ranges::max_element(m_dialogs, {}, [](const auto& d) { return d.second.id; })->second;
  }
  FilesWindow* files = activeFilesWindow();
  AppChooserSheet* sheet = files != nullptr ? files->openWithSheet() : nullptr;
  if (dialog == nullptr && sheet == nullptr) {
    return;
  }
  if (AppChooserSheet* chooser = dialog != nullptr ? dialog->chooser.get() : sheet) {
    if (name == "chooser.select" && !parameter.empty()) {
      chooser->select(parameter.front());
    } else if (name == "chooser.accept") {
      chooser->accept();
    } else if (name == "chooser.cancel") {
      chooser->cancel();
    }
  } else if (PortalSheet* portal = dialog != nullptr ? dialog->portal.get() : nullptr) {
    if (name == "portal.accept") {
      portal->accept();
    } else if (name == "portal.cancel") {
      portal->cancel();
    } else if (name == "portal.name" && !parameter.empty()) {
      portal->setName(parameter.front());
    }
  } else if (AccessSheet* access = dialog != nullptr ? dialog->access.get() : nullptr) {
    if (name == "access.grant" || name == "access.deny") {
      access->answer(name == "access.grant");
    }
  }
}

void FilesApp::onJobChanged(const FileOpsClient::Job& job) {
  // Every rename and move (inline, batch, drag, cut and paste, undo) moves the starred and pinned paths with it.
  // Once per job: the finished state can arrive again with later property changes.
  if (job.finished() && !job.moves.empty() && m_movesApplied.insert(job.path).second) {
    starred().moved(job.moves);
    pins().moved(job.moves);
  }
  const auto unattended =
      m_unattended.changed(job, [this](const std::string& path) { m_fileOps->cancel(path); });
  if (unattended == UnattendedJobs::Change::Ended) {
    m_history.ended(job);
  } else if (unattended == UnattendedJobs::Change::Stopped && m_notifier != nullptr) {
    const std::string name = job.conflict.has_value() ? job.conflict->second.filename().string() : std::string();
    m_notifier->notify({.body = i18n::tr("files.job.stopped-conflict", "name", name)}, {},
                       [this](const std::string& token, int /*button*/) { activate(token); });
  }
  if (!job.finished()) {
    if (!m_jobLeases.contains(job.path)) {
      m_jobLeases.emplace(job.path, lease());
    }
  } else if (const auto held = m_jobLeases.find(job.path); held != m_jobLeases.end()) {
    // With no window open, the toast cannot show: the result goes to a desktop notification.
    if ((windows().empty() || unattended == UnattendedJobs::Change::Ended) && job.state != "cancelled" &&
        m_notifier != nullptr) {
      m_notifier->notify({.body = jobResultText(job)}, {}, [this](const std::string& token, int /*button*/) { activate(token); });
    }
    m_jobLeases.erase(held);
  }
  for (auto& [appWindow, window] : m_windows) {
    window->onJobChanged(job);
  }
}

void FilesApp::addCommands() {
  commands().setGroupTitle("Conflict", i18n::tr("files.menu.conflict"));
  commands().setGroupTitle("Picker", i18n::tr("files.menu.picker"));
  const auto chord = [](std::uint32_t sym, std::uint32_t mods) { return KeyChord{.sym = sym, .modifiers = mods}; };
  struct Spec {
    const char* id;
    std::string label;
    const char* group;
    std::optional<KeyChord> shortcut;
    bool (*enabled)(const FilesWindow&);
    void (*run)(FilesWindow&);
    std::optional<KeyChord> alternate{};
  };
  const auto always = [](const FilesWindow&) { return true; };
  const auto selection = [](const FilesWindow& w) { return w.hasSelection(); };
  const auto canSend = [](const FilesWindow& w) { return w.hasSelection() && !w.isPicker() && !w.inTrash() && !w.inAdmin(); };
  const auto conflict = [](const FilesWindow& w) { return w.hasConflict(); };
  const Spec specs[] = {
      {"go.back", i18n::tr("files.commands.go-back"), "Go", chord(XKB_KEY_Left, KeyMod::Alt), [](const FilesWindow& w) { return w.canBack(); },
       [](FilesWindow& w) { w.back(); }},
      {"go.forward", i18n::tr("files.commands.go-forward"), "Go", chord(XKB_KEY_Right, KeyMod::Alt),
       [](const FilesWindow& w) { return w.canForward(); }, [](FilesWindow& w) { w.forward(); }},
      {"go.up", i18n::tr("files.commands.go-up"), "Go", chord(XKB_KEY_Up, KeyMod::Alt), [](const FilesWindow& w) { return !w.inTrash(); },
       [](FilesWindow& w) { w.up(); }},
      {"go.home", i18n::tr("files.commands.go-home"), "Go", chord(XKB_KEY_Home, KeyMod::Alt), always,
       [](FilesWindow& w) { w.go(g_get_home_dir()); }},
      {"go.trash", i18n::tr("files.commands.go-trash"), "Go", std::nullopt, always, [](FilesWindow& w) { w.goTrash(); }},
      {"file.open", i18n::tr("files.commands.file-open"), "File", chord(XKB_KEY_Return, 0), selection, [](FilesWindow& w) { w.openSelection(); }},
      {"file.open-with", i18n::tr("files.commands.file-open-with"), "File", std::nullopt, [](const FilesWindow& w) { return w.canOpenWith(); },
       [](FilesWindow& w) { w.openWith(); }},
      {"file.import", i18n::tr("files.commands.file-import"), "File", std::nullopt,
       [](const FilesWindow& w) { return !w.isPicker() && !w.importSource().empty(); },
       [](FilesWindow& w) { w.importPhotos(); }},
      {"drive.format", i18n::tr("files.commands.drive-format"), "File", std::nullopt,
       [](const FilesWindow& w) { return !w.isPicker() && !w.formatTarget().empty(); },
       [](FilesWindow& w) { w.askFormat(); }},
      {"file.new-vault", i18n::tr("files.commands.file-new-vault"), "File", std::nullopt,
       [](const FilesWindow& w) { return !w.isPicker() && Vaults::available(); },
       [](FilesWindow& w) { w.askNewVault(); }},
      {"file.pin", i18n::tr("files.commands.file-pin"), "File", std::nullopt,
       [](const FilesWindow& w) { return !w.isPicker() && !w.inTrash() && w.selectionIsFolders(); },
       [](FilesWindow& w) { w.togglePin(); }},
      {"file.star", i18n::tr("files.commands.file-star"), "File", chord(XKB_KEY_d, KeyMod::Ctrl),
       [](const FilesWindow& w) { return !w.isPicker() && !w.inTrash() && w.hasSelection(); },
       [](FilesWindow& w) { w.toggleStar(); }},
      {"edit.copy-location", i18n::tr("files.commands.edit-copy-location"), "Edit", chord(XKB_KEY_c, KeyMod::Ctrl | KeyMod::Alt),
       always, [](FilesWindow& w) { w.copyLocation(); }},
      {"edit.select-pattern", i18n::tr("files.commands.edit-select-pattern"), "Edit", chord(XKB_KEY_s, KeyMod::Ctrl),
       [](const FilesWindow& w) { return !w.inTrash() || w.trashHasItems(); }, [](FilesWindow& w) { w.selectByPattern(); }},
      {"file.new-smart-folder", i18n::tr("files.commands.file-new-smart-folder"), "File", std::nullopt, [](const FilesWindow& w) { return !w.isPicker(); },
       [](FilesWindow& w) { w.newSmartFolder(false); }},
      {"edit.save-search", i18n::tr("files.commands.edit-save-search"), "Edit", std::nullopt, [](const FilesWindow& w) { return w.canSaveSearch(); },
       [](FilesWindow& w) { w.newSmartFolder(true); }},
      {"file.edit-smart-folder", i18n::tr("files.commands.file-edit-smart-folder"), "File", std::nullopt,
       [](const FilesWindow& w) { return w.inSmartFolder(); }, [](FilesWindow& w) { w.editSmartFolder(); }},
      {"file.remove-smart-folder", i18n::tr("files.commands.file-remove-smart-folder"), "File", std::nullopt,
       [](const FilesWindow& w) { return w.inSmartFolder(); }, [](FilesWindow& w) { w.removeSmartFolder(); }},
      {"view.toggle-sidebar", i18n::tr("files.commands.view-sidebar"), "View", chord(XKB_KEY_F9, 0),
       [](const FilesWindow& w) { return !w.isPicker() && !w.isPhotos(); }, [](FilesWindow& w) { w.toggleSidebar(); }},
      {"view.icons", i18n::tr("files.commands.view-icons"), "View", chord(XKB_KEY_1, KeyMod::Ctrl), always,
       [](FilesWindow& w) { w.setView(FileBrowser::View::Icons); }},
      {"view.list", i18n::tr("files.commands.view-list"), "View", chord(XKB_KEY_2, KeyMod::Ctrl), always,
       [](FilesWindow& w) { w.setView(FileBrowser::View::List); }},
      {"view.columns", i18n::tr("files.commands.view-columns"), "View", chord(XKB_KEY_3, KeyMod::Ctrl), always,
       [](FilesWindow& w) { w.setView(FileBrowser::View::Columns); }},
      {"view.gallery", i18n::tr("files.commands.view-gallery"), "View", chord(XKB_KEY_4, KeyMod::Ctrl), always,
       [](FilesWindow& w) { w.setView(FileBrowser::View::Gallery); }},
      {"view.split", i18n::tr("files.commands.view-split"), "View", chord(XKB_KEY_F3, 0), [](const FilesWindow& w) { return !w.isPicker(); },
       [](FilesWindow& w) { w.toggleSplitView(); }},
      {"view.compare", i18n::tr("files.commands.view-compare"), "View", std::nullopt, [](const FilesWindow& w) { return w.canCompare(); },
       [](FilesWindow& w) { w.toggleCompare(); }},
      {"view.sync", i18n::tr("files.commands.view-sync"), "View", std::nullopt, [](const FilesWindow& w) { return w.comparing(); },
       [](FilesWindow& w) { w.syncCompare(); }},
      {"view.terminal", i18n::tr("files.commands.view-terminal"), "View", chord(XKB_KEY_F4, 0), [](const FilesWindow& w) { return !w.isPicker(); },
       [](FilesWindow& w) { w.toggleTerminal(); }},
      {"view.terminal-split", i18n::tr("files.commands.view-terminal-split"), "View", std::nullopt,
       [](const FilesWindow& w) { return w.terminalShown(); }, [](FilesWindow& w) { w.terminal()->split(); }},
      {"view.terminal-close", i18n::tr("files.commands.view-terminal-close"), "View", std::nullopt,
       [](const FilesWindow& w) { return w.terminalShown(); }, [](FilesWindow& w) { w.terminal()->closeActive(); }},
      {"file.open-terminal", i18n::tr("files.commands.file-open-terminal"), "File", chord(XKB_KEY_F4, KeyMod::Shift),
       [](const FilesWindow& w) { return !w.inTrash(); }, [](FilesWindow& w) { w.openTerminalHere(); }},
      {"file.open-admin", i18n::tr("files.commands.file-open-admin"), "File", std::nullopt,
       [](const FilesWindow& w) { return !w.inTrash() && !w.isPicker(); }, [](FilesWindow& w) { w.openAsAdmin(); }},
      {"file.restore", i18n::tr("files.commands.file-restore"), "File", std::nullopt,
       [](const FilesWindow& w) { return w.inTrash() && w.hasSelection(); }, [](FilesWindow& w) { w.restoreSelection(); }},
      {"file.new-folder", i18n::tr("files.commands.file-new-folder"), "File", chord(XKB_KEY_N, KeyMod::Ctrl | KeyMod::Shift),
       [](const FilesWindow& w) { return w.isPicker() ? w.canCreatePickerFolder() : w.canAddHere(); },
       [](FilesWindow& w) { w.newFolder(); }},
      {"file.new-file", i18n::tr("files.commands.file-new-file"), "File", std::nullopt,
       [](const FilesWindow& w) { return !w.isPicker() && w.inFolder(); }, [](FilesWindow& w) { w.newEmptyFile(); }},
      {"file.duplicate", i18n::tr("files.commands.file-duplicate"), "File", chord(XKB_KEY_D, KeyMod::Ctrl | KeyMod::Shift), canSend,
       [](FilesWindow& w) { w.duplicateSelection(); }},
      {"file.copy-text", i18n::tr("files.commands.file-copy-text"), "File", std::nullopt,
       [](const FilesWindow& w) { return w.canCopyText(); }, [](FilesWindow& w) { w.copyText(); }},
      {"photo.copy-edit", i18n::tr("files.commands.photo-copy-edit"), "Edit", chord(XKB_KEY_C, KeyMod::Ctrl | KeyMod::Shift),
       [](const FilesWindow& w) { return w.canCopyEdit(); }, [](FilesWindow& w) { w.copyEdit(); }},
      {"photo.paste-edit", i18n::tr("files.commands.photo-paste-edit"), "Edit", chord(XKB_KEY_V, KeyMod::Ctrl | KeyMod::Shift),
       [](const FilesWindow& w) { return w.canPasteEdit(); }, [](FilesWindow& w) { w.pasteEdit(); }},
      {"file.copy-to", i18n::tr("files.commands.file-copy-to"), "File", std::nullopt, canSend, [](FilesWindow& w) { w.sendToFolder(false); }},
      {"file.move-to", i18n::tr("files.commands.file-move-to"), "File", std::nullopt, canSend, [](FilesWindow& w) { w.sendToFolder(true); }},
      {"edit.find", i18n::tr("files.commands.edit-find"), "Edit", chord(XKB_KEY_f, KeyMod::Ctrl), [](const FilesWindow&) { return true; },
       [](FilesWindow& w) { w.focusSearch(); }},
      {"go.scripts", i18n::tr("files.commands.go-scripts"), "Go", std::nullopt, [](const FilesWindow& w) { return !w.isPicker(); },
       [](FilesWindow& w) { w.openScripts(); }},
      {"go.connect", i18n::tr("files.commands.go-connect"), "Go", chord(XKB_KEY_k, KeyMod::Ctrl), [](const FilesWindow&) { return true; },
       [](FilesWindow& w) { w.openConnect(""); }},
      {"go.path", i18n::tr("files.commands.go-path"), "Go", chord(XKB_KEY_l, KeyMod::Ctrl), always, [](FilesWindow& w) { w.openPathField(""); }},
      {"file.info", i18n::tr("files.commands.file-info"), "File", chord(XKB_KEY_i, KeyMod::Ctrl), [](const FilesWindow& w) { return !w.inTrash() && w.hasSelection(); },
       [](FilesWindow& w) { w.getInfo(); }},
      {"trash.empty", i18n::tr("files.commands.trash-empty"), "File", chord(XKB_KEY_Delete, KeyMod::Ctrl | KeyMod::Shift),
       [](const FilesWindow& w) { return w.trashHasItems(); }, [](FilesWindow& w) { w.askEmptyTrash(); }},
      {"file.tags", i18n::tr("files.commands.file-tags"), "File", std::nullopt, [](const FilesWindow& w) { return !w.isPicker(); },
       [](FilesWindow& w) { w.openTagManager(); }},
      {"file.make-link", i18n::tr("files.commands.file-make-link"), "File", std::nullopt, [](const FilesWindow& w) { return w.inFolder() && w.hasSelection(); },
       [](FilesWindow& w) { w.makeLink(); }},
      {"file.compress", i18n::tr("files.commands.file-compress"), "File", std::nullopt, [](const FilesWindow& w) { return !w.inTrash() && w.hasSelection(); },
       [](FilesWindow& w) { w.compressSelection(); }},
      {"file.extract-here", i18n::tr("files.commands.file-extract-here"), "File", std::nullopt, [](const FilesWindow& w) { return w.canExtract(); },
       [](FilesWindow& w) { w.extractSelection(true); }},
      {"file.extract-to", i18n::tr("files.commands.file-extract-to"), "File", std::nullopt, [](const FilesWindow& w) { return w.canExtract(); },
       [](FilesWindow& w) { w.extractSelection(false); }},
      {"file.rename", i18n::tr("files.commands.file-rename"), "File", chord(XKB_KEY_F2, 0),
       [](const FilesWindow& w) { return !w.inTrash() && w.hasSelection(); }, [](FilesWindow& w) { w.renameSelection(); }},
      {"edit.copy", i18n::tr("desk.edit.copy"), "Edit", chord(XKB_KEY_c, KeyMod::Ctrl), selection, [](FilesWindow& w) { w.copySelection(false); }},
      {"edit.cut", i18n::tr("desk.edit.cut"), "Edit", chord(XKB_KEY_x, KeyMod::Ctrl), [](const FilesWindow& w) { return w.hasSelection() && !w.inAdmin(); },
       [](FilesWindow& w) { w.copySelection(true); }},
      {"edit.paste", i18n::tr("desk.edit.paste"), "Edit", chord(XKB_KEY_v, KeyMod::Ctrl), [](const FilesWindow& w) { return w.canAddHere(); },
       [](FilesWindow& w) { w.paste(); }},
      {"edit.trash", i18n::tr("files.commands.edit-trash"), "Edit", chord(XKB_KEY_Delete, 0),
       [](const FilesWindow& w) { return !w.inTrash() && w.hasSelection(); }, [](FilesWindow& w) { w.trashSelection(); }},
      {"edit.delete", i18n::tr("files.commands.edit-delete"), "Edit", chord(XKB_KEY_Delete, KeyMod::Shift),
       [](const FilesWindow& w) { return !w.inTrash() && w.hasSelection(); }, [](FilesWindow& w) { w.deleteSelection(); }},
      {"edit.undo", i18n::tr("files.commands.edit-undo"), "Edit", chord(XKB_KEY_z, KeyMod::Ctrl), [](const FilesWindow& w) { return w.canUndo(); },
       [](FilesWindow& w) { w.undo(); }},
      {"edit.redo", i18n::tr("files.commands.edit-redo"), "Edit", chord(XKB_KEY_Z, KeyMod::Ctrl | KeyMod::Shift),
       [](const FilesWindow& w) { return w.canRedo(); }, [](FilesWindow& w) { w.redo(); }, chord(XKB_KEY_y, KeyMod::Ctrl)},
      {"edit.select-all", i18n::tr("desk.edit.select-all"), "Edit", chord(XKB_KEY_a, KeyMod::Ctrl), always, [](FilesWindow& w) { w.selectAll(); }},
      {"edit.invert-selection", i18n::tr("files.commands.edit-invert-selection"), "Edit", chord(XKB_KEY_I, KeyMod::Ctrl | KeyMod::Shift), always,
       [](FilesWindow& w) { w.invertSelection(); }},
      {"view.hidden", i18n::tr("files.commands.view-hidden"), "View", chord(XKB_KEY_h, KeyMod::Ctrl), always,
       [](FilesWindow& w) { w.toggleHidden(); }},
      {"edit.copy-other-pane", i18n::tr("files.commands.edit-copy-other-pane"), "Edit", chord(XKB_KEY_F5, 0),
       [](const FilesWindow& w) { return w.canCompare() && w.hasSelection(); },
       [](FilesWindow& w) { w.sendToOtherPane(false); }},
      {"edit.move-other-pane", i18n::tr("files.commands.edit-move-other-pane"), "Edit", chord(XKB_KEY_F6, 0),
       [](const FilesWindow& w) { return w.canCompare() && w.hasSelection(); },
       [](FilesWindow& w) { w.sendToOtherPane(true); }},
      // F5 reloads only while Copy to Other Pane is off: the first enabled match wins.
      {"view.reload", i18n::tr("files.commands.view-reload"), "View", chord(XKB_KEY_r, KeyMod::Ctrl), always, [](FilesWindow& w) { w.reload(); },
       chord(XKB_KEY_F5, 0)},
      {"view.extensions", i18n::tr("files.commands.view-extensions"), "View", std::nullopt, always,
       [](FilesWindow& w) { w.browser().setShowExtensions(!w.browser().showExtensions()); }},
      {"view.group-none", i18n::tr("files.commands.view-group-none"), "View", std::nullopt, always,
       [](FilesWindow& w) { w.groupBy(FileGroupBy::None); }},
      {"view.group-kind", i18n::tr("files.commands.view-group-kind"), "View", std::nullopt, always,
       [](FilesWindow& w) { w.groupBy(FileGroupBy::Kind); }},
      {"view.group-date", i18n::tr("files.commands.view-group-date"), "View", std::nullopt, always,
       [](FilesWindow& w) { w.groupBy(FileGroupBy::Date); }},
      {"view.group-size", i18n::tr("files.commands.view-group-size"), "View", std::nullopt, always,
       [](FilesWindow& w) { w.groupBy(FileGroupBy::Size); }},
      {"view.group-tags", i18n::tr("files.commands.view-group-tags"), "View", std::nullopt, always,
       [](FilesWindow& w) { w.groupBy(FileGroupBy::Tags); }},
      {"view.options", i18n::tr("files.commands.view-options"), "View", chord(XKB_KEY_j, KeyMod::Ctrl),
       [](const FilesWindow& w) { return !w.isPicker(); }, [](FilesWindow& w) { w.openViewOptions(); }},
      {"view.zoom-in", i18n::tr("files.commands.view-zoom-in"), "View", chord(XKB_KEY_plus, KeyMod::Ctrl), always,
       [](FilesWindow& w) { w.stepIconSize(1); }, chord(XKB_KEY_equal, KeyMod::Ctrl)},
      {"view.zoom-out", i18n::tr("files.commands.view-zoom-out"), "View", chord(XKB_KEY_minus, KeyMod::Ctrl), always,
       [](FilesWindow& w) { w.stepIconSize(-1); }},
      {"view.zoom-reset", i18n::tr("files.commands.view-zoom-reset"), "View", chord(XKB_KEY_0, KeyMod::Ctrl), always,
       [](FilesWindow& w) { w.stepIconSize(0); }},
      {"view.details", i18n::tr("files.commands.view-details"), "View", chord(XKB_KEY_p, KeyMod::Alt), [](const FilesWindow& w) { return w.canShowDetails(); },
       [](FilesWindow& w) { w.toggleDetails(); }},
      // FileBrowser::onKey has the tab and view keys too: a picker has no commands.
      {"file.new-tab", i18n::tr("files.commands.file-new-tab"), "File", chord(XKB_KEY_t, KeyMod::Ctrl), [](const FilesWindow& w) { return !w.isPicker(); },
       [](FilesWindow& w) { w.newTab(); }},
      {"file.reopen-tab", i18n::tr("files.commands.file-reopen-tab"), "File", chord(XKB_KEY_T, KeyMod::Ctrl | KeyMod::Shift),
       [](const FilesWindow& w) { return !w.isPicker() && w.canReopenTab(); }, [](FilesWindow& w) { w.reopenTab(); }},
      {"view.next-tab", i18n::tr("files.commands.view-next-tab"), "View", chord(XKB_KEY_Tab, KeyMod::Ctrl), [](const FilesWindow& w) { return w.tabCount() > 1; },
       [](FilesWindow& w) { w.stepTab(1); }},
      {"view.previous-tab", i18n::tr("files.commands.view-previous-tab"), "View", chord(XKB_KEY_Tab, KeyMod::Ctrl | KeyMod::Shift),
       [](const FilesWindow& w) { return w.tabCount() > 1; }, [](FilesWindow& w) { w.stepTab(-1); }},
      {"picker.accept", i18n::tr("files.commands.picker-accept"), "Picker", std::nullopt, [](const FilesWindow& w) { return w.isPicker(); },
       [](FilesWindow& w) { w.pickerAccept(); }},
      {"picker.cancel", i18n::tr("common.actions.cancel"), "Picker", chord(XKB_KEY_Escape, 0), [](const FilesWindow& w) { return w.isPicker(); },
       [](FilesWindow& w) { w.pickerCancel(); }},
      {"conflict.replace", i18n::tr("files.commands.conflict-replace"), "Conflict", std::nullopt, conflict,
       [](FilesWindow& w) { w.resolveConflict(FileOpsClient::Resolution::Replace); }},
      {"conflict.skip", i18n::tr("files.commands.conflict-skip"), "Conflict", std::nullopt, conflict,
       [](FilesWindow& w) { w.resolveConflict(FileOpsClient::Resolution::Skip); }},
      {"conflict.keep-both", i18n::tr("files.commands.conflict-keep-both"), "Conflict", std::nullopt, conflict,
       [](FilesWindow& w) { w.resolveConflict(FileOpsClient::Resolution::KeepBoth); }},
      {"conflict.apply-all", i18n::tr("files.commands.conflict-apply-all"), "Conflict", std::nullopt, conflict,
       [](FilesWindow& w) { w.toggleApplyToAll(); }},
  };
  for (const Spec& spec : specs) {
    commands().add({
        .id = spec.id,
        .label = spec.label,
        .group = spec.group,
        .shortcut = spec.shortcut,
        .enabled = [this, enabled = spec.enabled, chooser = allowedInPicker(spec.id),
                    edit = std::string_view(spec.group) == "Edit",
                    id = std::string(spec.id)] {
          const FilesWindow* w = activeFilesWindow();
          const AppCommand* command = commands().find(id); // the user can change the shortcut
          const bool ctrlKey = command != nullptr && command->shortcut.has_value() &&
                               (command->shortcut->modifiers & (KeyMod::Ctrl | KeyMod::Alt)) == KeyMod::Ctrl;
          // The inline rename field keeps Ctrl+A/C/X/V/Z for its text; the terminal pane keeps every Ctrl key
          // (Ctrl+C is SIGINT there).
          return w != nullptr && (chooser || !w->isPicker()) && !(edit && w->renaming()) &&
                 !(ctrlKey && w->terminalFocused()) && enabled(*w);
        },
        .run = [this, run = spec.run] {
          if (FilesWindow* w = activeFilesWindow()) {
            run(*w);
          }
        },
        .alternate = spec.alternate,
    });
  }
  // The header × closes the window with all its tabs; Ctrl+W closes the current tab first, the window only with one
  // tab left (Finder, Dolphin). Close Window gives up Ctrl+W first: a held shortcut cannot be taken.
  commands().add({
      .id = "window.close",
      .label = i18n::tr("desk.window.close"),
      .group = "Window",
      .run = [this] {
        if (AppWindow* window = activeWindow()) {
          closeWindow(*window);
        }
      },
  });
  commands().add({
      .id = "window.close-tab",
      .label = i18n::tr("files.commands.window-close-tab"),
      .group = "Window",
      .shortcut = KeyChord{.sym = XKB_KEY_w, .modifiers = KeyMod::Ctrl},
      .run = [this] {
        FilesWindow* w = activeFilesWindow();
        if (w != nullptr && w->closeTab()) {
          return;
        }
        if (AppWindow* window = activeWindow()) {
          closeWindow(*window);
        }
      },
  });

  commands().add({
      .id = std::string(AppWindow::kFindCommand),
      .label = i18n::tr("files.commands.window-find-command"),
      .group = "Window",
      .shortcut = chord(XKB_KEY_P, KeyMod::Ctrl | KeyMod::Shift),
      .enabled = [this] { return !m_picker; },
      .run = [this] {
        if (FilesWindow* w = activeFilesWindow()) {
          w->findCommand();
        }
      },
  });
  commands().add({
      .id = "window.shortcuts",
      .label = i18n::tr("files.commands.window-shortcuts"),
      .group = "Window",
      .shortcut = chord(XKB_KEY_F1, 0),
      .enabled = [this] { return !m_picker; },
      .run = [this] {
        if (FilesWindow* w = activeFilesWindow()) {
          w->showShortcuts();
        }
      },
  });

  commands().add({
      .id = "app.settings",
      .label = i18n::tr("files.commands.app-settings"),
      .group = "File",
      .shortcut = chord(XKB_KEY_comma, KeyMod::Ctrl),
      .enabled = [this] { return !m_picker; },
      .run = [this] {
        AppWindow* window = activeWindow();
        openSettings(window != nullptr ? window->activationToken() : std::string());
      },
  });

  commands().add({
      .id = "file.new-window",
      .label = i18n::tr("files.commands.file-new-window"),
      .group = "File",
      .shortcut = chord(XKB_KEY_n, KeyMod::Ctrl),
      .enabled = [this] { return !m_picker; },
      .run = [this] {
        const FilesWindow* w = activeFilesWindow();
        openWindow(w != nullptr && !w->inTrash() ? w->location() : fs::path(g_get_home_dir()));
      },
  });
}

void FilesApp::changeSettings(const std::function<void(FilesSettings&)>& edit) {
  FilesSettings next = settings();
  edit(next);
  if (next != settings()) {
    m_settings->update(next);
  }
}

void FilesApp::applySettings() {
  kLog.debug("settings applied");
  // The picker service keeps the built-in keys.
  if (!m_picker) {
    applyKeys();
  }
  for (auto& [window, files] : m_windows) {
    files->applySettings();
  }
  if (m_settingsWindow != nullptr) {
    m_settingsWindow->refresh();
  }
}

ListColumnLayout FilesApp::listLayout() {
  ListColumnLayout layout;
  const auto saved = state().get<nlohmann::json>("/files/list_columns", nlohmann::json{});
  if (!saved.is_array()) {
    return layout;
  }
  // Each column once, in its order; a list that is not one of ours keeps the columns' own.
  std::set<std::size_t> seen;
  std::size_t at = 0;
  ListColumnLayout read;
  for (const auto& entry : saved) {
    const auto name = entry.is_object() ? entry.value("column", std::string()) : std::string();
    const auto it = std::ranges::find(kListColumnNames, name);
    if (it == kListColumnNames.end() || !seen.insert(static_cast<std::size_t>(it - kListColumnNames.begin())).second) {
      return layout;
    }
    const auto column = static_cast<std::uint8_t>(it - kListColumnNames.begin());
    read.order[at++] = column;
    read.width[column] = std::clamp(entry.value("width", 0.0F), 0.0F, 2000.0F);
  }
  return at == ListColumnLayout::kCount ? read : layout;
}

void FilesApp::setListLayout(const ListColumnLayout& layout) {
  nlohmann::json saved = nlohmann::json::array();
  for (const std::uint8_t column : layout.order) {
    saved.push_back({{"column", kListColumnNames[column]}, {"width", layout.width[column]}});
  }
  state().set("/files/list_columns", saved);
  for (auto& [window, files] : m_windows) {
    files->applyListLayout(layout);
  }
}

void FilesApp::applyKeys() {
  CommandTable& table = commands();
  // Free every changed command first, so two of them can swap their keys.
  for (const std::string& id : m_keyed) {
    table.setShortcut(id, std::nullopt);
  }
  for (const std::string& id : m_keyed) {
    table.resetShortcut(id);
  }
  m_keyed.clear();
  m_freedKeys.clear();
  for (const auto& [id, chord] : settings().keys) {
    if (const AppCommand* command = table.find(id)) {
      for (const auto& key : {command->shortcut, command->alternate}) {
        if (key) {
          m_freedKeys.push_back(*key);
        }
      }
    }
    table.setShortcut(id, std::nullopt);
    m_keyed.insert(id);
  }
  for (const auto& [id, chord] : settings().keys) {
    if (chord && !table.setShortcut(id, chord)) {
      kLog.warn("{}: {} is taken by another command", id, keyChordDisplayLabel(*chord));
    }
  }
}

bool FilesApp::keyFreed(std::uint32_t sym, std::uint32_t modifiers) const {
  constexpr std::uint32_t kMods = KeyMod::Ctrl | KeyMod::Shift | KeyMod::Alt | KeyMod::Super;
  const auto lower = [](std::uint32_t key) { return xkb_keysym_to_lower(key == XKB_KEY_ISO_Left_Tab ? static_cast<std::uint32_t>(XKB_KEY_Tab) : key); };
  return std::ranges::any_of(m_freedKeys, [&](const KeyChord& chord) {
    return lower(chord.sym) == lower(sym) && chord.modifiers == (modifiers & kMods);
  });
}

void FilesApp::openSettingsFile() {
  const auto show = [this] {
    GError* error = nullptr;
    const auto mint = [this](const std::string& appId) {
      return m_settingsAppWindow != nullptr ? m_settingsAppWindow->activationToken(appId) : std::string();
    };
    if (!app_launch::openUri(uri::fileUri(m_settings->path().string()), mint, &error)) {
      kLog.warn("open {}: {}", m_settings->path().string(), error != nullptr ? error->message : "?");
      g_clear_error(&error);
    }
  };
  if (!std::holds_alternative<FilesSettingsFile::Missing>(m_settings->state())) {
    show();
    return;
  }
  andromeda::writeFileAsync(m_settings->path(), files_settings::write(settings(), ""), {},
                            [show, alive = std::weak_ptr<bool>(m_alive)](bool ok) {
                              if (ok && !alive.expired()) {
                                show();
                              }
                            });
}

void FilesApp::openSettings(const std::string& activationToken) {
  if (m_settingsAppWindow == nullptr) {
    m_settingsAppWindow = &addWindow({.appId = info().id, .title = i18n::tr("files.settings.window"), .stateKey = "settings", .width = 1040,
                                      .height = 680, .minWidth = 560, .minHeight = 400});
    m_settingsWindow = std::make_unique<SettingsWindow>(
        *m_settingsAppWindow,
        SettingsWindow::Host{
            .settings = [this]() -> const FilesSettings& { return settings(); },
            .change = [this](const auto& edit) { changeSettings(edit); },
            .error = [this]() -> const SettingsFileError* {
              const auto* invalid = std::get_if<FilesSettingsFile::Invalid>(&m_settings->state());
              return invalid != nullptr ? &invalid->error : nullptr;
            },
            .newView = [] {
              const std::string saved = view_store::readDefault();
              return saved.empty() ? FileBrowserViewState{} : view_store::decode(saved);
            },
            .setNewView =
                [this](const FileBrowserViewState& view) {
                  view_store::writeDefault(view_store::encode(view));
                  kLog.debug("view default {}", view_store::encode(view));
                  for (auto& [window, files] : m_windows) {
                    files->newViewChanged();
                  }
                },
            .changeable =
                [this](const std::string& id) {
                  const AppCommand* command = commands().find(id);
                  return command != nullptr && command->run && !command->label.empty() && command->group != "Picker" &&
                         command->group != "Conflict";
                },
            .commands = &commands(),
            .file = m_settings->path(),
            .openFile = [this] { openSettingsFile(); },
            .pickFolder =
                [this](std::function<void(fs::path)> picked) {
                  pickFiles(i18n::tr("files.settings.pick-folder"), i18n::tr("files.settings.pick"),
                            [picked = std::move(picked)](const std::vector<fs::path>& chosen) {
                              if (!chosen.empty()) {
                                picked(chosen.front());
                              }
                            },
                            true);
                },
        });
    if (!m_settingsAppWindow->open()) {
      closeWindow(*m_settingsAppWindow);
      return;
    }
    kLog.debug("settings open");
  }
  m_settingsAppWindow->activate(activationToken);
}
