#include "app/app_window.h"
#include "i18n/i18n.h"
#include "state_file.h"
#include "render/scene/input_area.h"
#include "core/log.h"
#include "files_app.h"
#include "files_window.h"
#include "core/blocking_pool.h"
#include "core/files/file_info.h"
#include "pdf_save.h"
#include "picker_name.h"
#include "picker_targets.h"
#include "tags.h"
#include "ui/builders.h"
#include "ui/files/file_browser.h"
#include "render/core/color.h"
#include "ui/controls/button.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/flex.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/select.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "design_tokens.h"
#include "protocols/uri.h"
#include "wayland/wayland_connection.h"
#include "tokens/files.h"
#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <cerrno>
#include <format>
#include <sys/stat.h>
#include <unistd.h>
#include <gio/gdesktopappinfo.h>
#include <glib.h>
#include <nlohmann/json.hpp>

namespace fs = std::filesystem;
using picker::nameError;

namespace {
  bool isDir(const fs::path& path) {
    std::error_code ec;
    return fs::is_directory(path, ec);
  }
} // namespace

namespace {
  constexpr Logger kLog("picker");

  constexpr auto kPickerStartAnswer = std::chrono::seconds(3);

  // The last folder each app saved to or opened from (mockup §6: "the last folder is remembered per app").
  fs::path pickerStatePath() { return fs::path(g_get_user_state_dir()) / "andromeda" / "files" / "picker.json"; }

  nlohmann::json loadPickerState() {
    const auto text = readStateFile(pickerStatePath());
    nlohmann::json state = text ? nlohmann::json::parse(*text, nullptr, false) : nlohmann::json();
    return state.is_object() ? state : nlohmann::json::object();
  }

  // Per app: {"last": folder, "recent": [newest first, at most kRecentFolders]}.
  constexpr std::size_t kRecentFolders = 5;

  std::vector<fs::path> recentFoldersFor(const std::string& appId) {
    std::vector<fs::path> out;
    if (appId.empty()) {
      return out;
    }
    const nlohmann::json state = loadPickerState();
    const auto it = state.find(appId);
    if (it == state.end()) {
      return out;
    }
    if (it->is_string()) {
      out.emplace_back(it->get<std::string>());
    } else if (it->is_object() && it->contains("recent") && (*it)["recent"].is_array()) {
      for (const auto& folder : (*it)["recent"]) {
        if (folder.is_string()) {
          out.emplace_back(folder.get<std::string>());
        }
      }
    }
    return out;
  }

  fs::path lastFolderFor(const std::string& appId) {
    const auto recent = recentFoldersFor(appId);
    return recent.empty() ? fs::path() : recent.front();
  }


  // "Choose a Folder for “Steam”" (mockup §13): the asking app's own name from its desktop file.
  std::string appName(const std::string& appId) {
    if (appId.empty()) {
      return {};
    }
    GDesktopAppInfo* info = g_desktop_app_info_new((appId + ".desktop").c_str());
    if (info == nullptr) {
      return {};
    }
    std::string name = g_app_info_get_display_name(G_APP_INFO(info));
    g_object_unref(info);
    return name;
  }

  std::string uriFor(const fs::path& path) {
    return path.is_absolute() ? uri::fileUri(path.string()) : std::string{};
  }
} // namespace

struct FilesWindow::PickerLooked {
  struct Place {
    bool directory = false;
    bool hidden = false; // pickerTargets::hiddenPlace
  };
  std::map<fs::path, Place> places;
  std::optional<pdfSave::Target> target; // Save: what is at the chosen name
  int folderError = 0;                   // why the destination cannot be written; 0 when it can

  [[nodiscard]] Place place(const fs::path& path) const {
    const auto it = places.find(path);
    return it != places.end() ? it->second : Place{};
  }

  // On a worker.
  static PickerLooked at(const PickerPress& press, PickerPortal::Request::Kind kind, bool directory) {
    using Kind = PickerPortal::Request::Kind;
    const bool files = kind == Kind::Open && !directory;
    PickerLooked looked;
    const auto see = [&looked, files](const fs::path& path) {
      looked.places.try_emplace(path, Place{isDir(path), !files && pickerTargets::hiddenPlace(path)});
    };
    if (kind == Kind::Open) {
      std::ranges::for_each(press.selected, see);
      if (directory && !press.location.empty()) {
        see(press.location);
      }
      return looked;
    }
    const fs::path& folder = press.destination;
    if (press.location.empty() || !folder.is_absolute()) {
      return looked;
    }
    see(folder);
    looked.folderError = ::access(folder.c_str(), W_OK | X_OK) != 0 ? errno : 0;
    if (kind == Kind::Save && nameError(press.name).empty()) {
      const fs::path target = folder / press.name;
      see(target);
      looked.target = pdfSave::inspectTarget(target);
    }
    return looked;
  }
};

void FilesWindow::setPicker(std::uint64_t id, PickerPortal::Request request) {
  Picker picker{.id = id, .request = std::move(request), .name = {}, .filter = {}, .confirmReplace = {}};
  picker.name = picker.request.currentName;
  picker.printConflict = picker.request.printRetry;
  picker.choices = picker.request.choices;
  if (!picker.request.filters.empty()) {
    picker.filter = picker.request.currentFilter.value_or(0);
  }
  if (picker.request.title.empty() && picker.request.directory) {
    const std::string app = appName(picker.request.appId);
    m_window.setTitle(app.empty() ? i18n::tr("files.picker.choose-folder") : i18n::tr("files.picker.choose-folder-for", "app", app));
  }
  m_picker = std::move(picker);
  buildPlaces();
  m_browser->setEmptyDropHintVisible(false);
  applyPickerFilter();
  openPickerStart();
  rebuild();
}

// The folders to start in can be on a mount that does not answer: a worker looks first, then the browser opens one.
void FilesWindow::openPickerStart() {
  struct Start {
    fs::path folder; // empty: neither folder is there
    bool callers = false;
  };
  const auto& request = m_picker->request;
  const fs::path caller = request.currentFolder.is_absolute() ? request.currentFolder : fs::path{};
  const fs::path last = lastFolderFor(request.appId);
  const std::vector<fs::path> paths{caller, last};
  m_browser->awaitLocation();
  // A folder that has not answered by then counts as missing, and so does the last one.
  m_pickerStartTimer.start(kPickerStartAnswer, [this] { openPickerAt({}, false); });
  BlockingPool::instance().run<Start>(
      paths, m_alive,
      [caller, last] {
        if (!caller.empty() && isDir(caller)) {
          return Start{.folder = caller, .callers = true};
        }
        return Start{.folder = !last.empty() && isDir(last) ? last : fs::path{}};
      },
      [this, id = m_picker->id](const Start& start) {
        if (pickerId() != id || !m_pickerStartTimer.active()) {
          return; // the request is gone, or the wait for it ran out
        }
        m_pickerStartTimer.stop();
        openPickerAt(start.folder, start.callers);
      });
}

// The caller's folder, else where this app was last, else Recents for Open (mockup §6), else home.
void FilesWindow::openPickerAt(const fs::path& folder, bool callers) {
  // A place the user went to in the meantime stays.
  if (!m_picker.has_value() || !location().empty() || !m_browser->listingId().empty()) {
    return;
  }
  if (callers) {
    m_browser->jump(folder);
    return;
  }
  m_browser->jump(g_get_home_dir());
  if (!folder.empty()) {
    go(folder);
  } else if (m_picker->request.kind == PickerPortal::Request::Kind::Open && !m_picker->request.directory) {
    goRecents();
  }
}

void FilesWindow::rememberPickerFolder() const {
  if (!m_picker.has_value() || m_picker->request.appId.empty() || m_picker->destination.empty()) {
    return;
  }
  nlohmann::json state = loadPickerState();
  std::vector<fs::path> recent = recentFoldersFor(m_picker->request.appId);
  std::erase(recent, m_picker->destination);
  recent.insert(recent.begin(), m_picker->destination);
  recent.resize(std::min(recent.size(), kRecentFolders));
  nlohmann::json list = nlohmann::json::array();
  for (const fs::path& folder : recent) {
    list.push_back(folder.string());
  }
  state[m_picker->request.appId] = {{"last", m_picker->destination.string()}, {"recent", list}};
  saveStateFile(pickerStatePath(), state.dump(2));
}

std::string FilesWindow::pickerPrimaryLabel() const {
  const auto& request = m_picker->request;
  using Kind = PickerPortal::Request::Kind;
  if (m_picker->proposedCopy)
    return i18n::tr("files.picker.save-copy");
  if (!request.acceptLabel.empty()) {
    return request.acceptLabel;
  }
  if (request.kind != Kind::Open) {
    return i18n::tr("files.picker.save");
  }
  if (request.directory) {
    return i18n::tr("files.picker.select");
  }
  std::size_t files = 0;
  for (const auto& row : m_browser->selectedRows()) {
    files += row->isDir ? 0 : 1;
  }
  return files > 1 ? i18n::tr("files.picker.open-n", "count", files) : i18n::tr("files.picker.open");
}

std::optional<std::uint64_t> FilesWindow::pickerId() const noexcept {
  return m_picker && !m_picker->retiring ? std::optional{m_picker->id} : std::nullopt;
}

void FilesWindow::applyPickerFilter() {
  if (!m_picker.has_value()) {
    return;
  }
  const bool directory = m_picker->request.directory;
  if (directory || !m_picker->filter.has_value() || *m_picker->filter >= m_picker->request.filters.size()) {
    m_browser->setEnabledPredicate(directory ? [](const FileInfo& info) { return info.isDir; } : std::function<bool(const FileInfo&)>{});
    return;
  }
  m_browser->setEnabledPredicate([filter = m_picker->request.filters[*m_picker->filter]](const FileInfo& info) {
    return info.isDir || PickerPortal::matches(filter, info.name, info.contentType);
  });
}

void FilesWindow::setPickerName(std::string name) {
  if (m_picker.has_value()) {
    m_picker->name = std::move(name);
    m_picker->nameFocused = false;
    m_picker->saveError.clear();
    m_picker->confirmReplace.reset();
    m_picker->confirmHidden.reset();
    m_picker->printConflict = false;
    m_picker->proposedCopy.reset();
    rebuild();
  }
}

void FilesWindow::setPickerFilter(std::size_t index) {
  if (m_picker.has_value() && index < m_picker->request.filters.size()) {
    m_picker->confirmReplace.reset();
    m_picker->filter = index;
    applyPickerFilter();
  }
}

void FilesWindow::pickerCancel() { pickerAnswer({.response = 1, .uris = {}, .filter = {}}); }

void FilesWindow::retirePicker() {
  if (m_picker)
    m_picker->retiring = true;
}

FilesWindow::PickerPress FilesWindow::pickerPress(bool confirmCopy) const {
  return {.destination = pickerDestination(),
          .location = inFolder() ? location() : fs::path{},
          .name = m_picker->name,
          .selected = selectedPaths(),
          .filter = m_picker->filter,
          .confirmCopy = confirmCopy};
}

// Its files can be on a mount that does not answer: they are looked at on a worker, and then the press is answered.
void FilesWindow::pickerAccept(bool confirmCopy) {
  const auto id = pickerId();
  if (!id || m_app.pickerQuitting() || m_window.closeRequested() || !m_window.isOpen() ||
      m_picker->batchPlanning || m_window.hasSheet() || inTrash()) {
    return;
  }
  // The asking app picks when the dialog opens: a key or click meant for what was there before answers nothing.
  if (!m_pickerPause.takesYes(m_window.focusedAt())) {
    return;
  }
  PickerPress press = pickerPress(confirmCopy);
  if (m_picker->looking == press) {
    return;
  }
  const auto kind = m_picker->request.kind;
  const bool directory = m_picker->request.directory;
  using Kind = PickerPortal::Request::Kind;
  if (kind == Kind::Save) {
    // Holding Return must never re-submit a changed or just-confirmed target.
    m_app.loop().wayland().stopKeyRepeat();
  }
  m_picker->looking = press;
  std::vector<fs::path> paths = press.selected;
  paths.push_back(press.destination);
  paths.push_back(press.location);
  BlockingPool::instance().run<PickerLooked>(
      paths, m_alive, [press, kind, directory] { return PickerLooked::at(press, kind, directory); },
      [this, id = *id, look = ++m_picker->looks, press](PickerLooked looked) {
        if (pickerId() != id || look != m_picker->looks) {
          return;
        }
        m_picker->looking.reset();
        if (m_app.pickerQuitting() || m_window.closeRequested() || !m_window.isOpen() || m_picker->batchPlanning ||
            m_window.hasSheet() || inTrash() || pickerPress(press.confirmCopy) != press) {
          return;
        }
        pickerDecide(press, std::move(looked));
      });
}

void FilesWindow::pickerDecide(const PickerPress& press, PickerLooked looked) {
  const auto id = pickerId();
  const bool confirmCopy = press.confirmCopy;
  const auto& request = m_picker->request;
  const auto& selected = press.selected;
  const auto isDir = [&looked](const fs::path& path) { return looked.place(path).directory; };
  const auto hiddenPlace = [&looked](const fs::path& path) { return looked.place(path).hidden; };
  const auto reject = [this](std::string message) {
    m_picker->saveError = std::move(message);
    m_picker->confirmReplace.reset();
    updatePickerFooter();
  };
  PickerPortal::Answer answer{.response = 0, .uris = {}, .filter = m_picker->filter};
  using Kind = PickerPortal::Request::Kind;
  if (request.kind == Kind::Open && !request.directory) {
    if (selected.size() == 1 && isDir(selected.front())) {
      go(selected.front());
      return;
    }
    for (const fs::path& path : selected) {
      if (!isDir(path)) {
        answer.uris.push_back(uriFor(path));
      }
    }
    if (answer.uris.empty()) {
      return;
    }
    if (!request.multiple) {
      answer.uris.resize(1);
    }
  } else if (request.kind == Kind::Open) {
    if (const auto hidden = std::ranges::find_if(selected, hiddenPlace);
        hidden != selected.end() && asksForHidden(*hidden, true)) {
      return;
    }
    for (const fs::path& path : selected) {
      if (!path.is_absolute() || !isDir(path)) {
        return;
      }
      answer.uris.push_back(uriFor(path));
    }
    if (answer.uris.empty()) {
      if (!press.location.is_absolute() || !isDir(press.location)) {
        return;
      }
      if (asksForHidden(press.location, hiddenPlace(press.location))) {
        return;
      }
      answer.uris.push_back(uriFor(press.location));
    }
    if (!request.multiple && answer.uris.size() > 1)
      answer.uris.resize(1);
  } else {
    const bool save = request.kind == Kind::Save;
    const fs::path folder = press.destination;
    if (press.location.empty() || !folder.is_absolute() || !isDir(folder)) {
      reject(i18n::tr("files.picker.choose-folder"));
      return;
    }
    if (!save) {
      for (const fs::path& file : request.files) {
        if (!nameError(file.filename().string()).empty()) {
          reject(nameError(file.filename().string()));
          return;
        }
      }
      if (request.files.empty()) {
        return;
      }
      if (looked.folderError != 0) {
        reject(std::error_code(looked.folderError, std::generic_category()).message());
        return;
      }
      if (asksForHidden(folder, hiddenPlace(folder))) {
        return;
      }
      m_picker->batchPlanning = true;
      updatePickerFooter();
      using Plan = std::optional<std::vector<fs::path>>;
      BlockingPool::instance().run<Plan>(
          folder, m_alive, [folder, names = request.files] { return pickerTargets::forBatch(folder, names); },
          [this, id = *id, folder, reject](Plan plan) {
            if (pickerId() != id || m_app.pickerQuitting() || m_window.closeRequested() || !m_window.isOpen())
              return;
            m_picker->batchPlanning = false;
            if (pickerDestination() != folder) {
              updatePickerFooter();
              return;
            }
            if (!plan) {
              reject(i18n::tr("files.picker.batch-unavailable"));
              return;
            }
            PickerPortal::Answer batch{.response = 0, .choices = m_picker->choices};
            for (const auto& path : *plan)
              batch.uris.push_back(uriFor(path));
            pickerAnswer(std::move(batch));
          });
      return;
    } else {
      const std::string& name = m_picker->name;
      if (const auto error = nameError(name); !error.empty()) {
        reject(error);
        return;
      }
      const fs::path target = folder / name;
      const bool confirmingCopy = request.printCopyOnly && m_picker->proposedCopy &&
          m_picker->proposedCopy->target == target;
      if (!confirmingCopy && isDir(target)) {
        // A stale Replace must report a changed target, not turn into navigation.
        if (m_picker->confirmReplace) {
          reject(i18n::tr("files.picker.target-changed"));
        } else {
          go(target);
        }
        return;
      }
      if (asksForHidden(target, hiddenPlace(target))) {
        return;
      }
      auto snapshot = std::move(looked.target);
      if (!snapshot && !confirmingCopy) {
        reject(i18n::tr("files.picker.destination-unavailable"));
        return;
      }
      if (request.printCopyOnly) {
        if (!snapshot || snapshot->replace) {
          // Regenerate from the original basename if the offered sibling is now
          // occupied. There is still no write until the newly visible offer is accepted.
          const auto originalName = confirmingCopy ? m_picker->proposedCopy->originalName : target.filename();
          m_picker->batchPlanning = true;
          m_picker->printConflict = false;
          updatePickerFooter();
          BlockingPool::instance().run<std::optional<fs::path>>(
              target, m_alive,
              [target, originalName] { return pickerTargets::forCopy(target.parent_path(), originalName); },
              [this, id = *id, folder, target, originalName, reject](std::optional<fs::path> plan) {
                if (pickerId() != id || m_app.pickerQuitting() || m_window.closeRequested() || !m_window.isOpen())
                  return;
                m_picker->batchPlanning = false;
                if (pickerDestination() != folder || folder / m_picker->name != target) {
                  updatePickerFooter();
                  return;
                }
                if (!plan) {
                  reject(i18n::tr("files.picker.destination-unavailable"));
                  return;
                }
                m_picker->proposedCopy = Picker::CopyOffer{*plan, originalName};
                m_picker->name = plan->filename().string();
                m_picker->nameFocused = false;
                rebuild();
              });
          return;
        }
        // Enter in the name field does not approve a generated name. The changed
        // primary control is still reachable by keyboard or accessibility.
        if (confirmingCopy && !confirmCopy)
          return;
        m_picker->printConflict = false;
      } else {
        if (m_picker->confirmReplace && *m_picker->confirmReplace != *snapshot) {
          reject(i18n::tr("files.picker.target-changed"));
          return;
        }
        if (snapshot->replace && !m_picker->confirmReplace) {
          m_picker->confirmReplace = std::move(snapshot);
          m_picker->saveError.clear();
          updatePickerFooter();
          return;
        }
      }
      answer.saveTarget = std::move(snapshot);
      answer.uris.push_back(uriFor(target));
    }
    if (looked.folderError != 0) {
      reject(std::error_code(looked.folderError, std::generic_category()).message());
      return;
    }
  }
  std::erase(answer.uris, std::string());
  if (answer.uris.empty())
    return;
  answer.choices = m_picker->choices;
  pickerAnswer(std::move(answer));
}

bool FilesWindow::asksForHidden(const fs::path& path, bool hidden) {
  if (!hidden || m_picker->confirmHidden == path) {
    return false;
  }
  m_picker->confirmHidden = path;
  m_picker->saveError.clear();
  m_pickerPause.restart();
  m_app.loop().wayland().stopKeyRepeat();
  updatePickerFooter();
  return true;
}

void FilesWindow::pickerAnswer(PickerPortal::Answer answer) {
  const auto id = pickerId();
  if (!id)
    return;
  retirePicker();
  kLog.debug("answer {} with {} uris", answer.response, answer.uris.size());
  if (m_app.pickerAnswered(*id, answer) && answer.response == 0) {
    if (answer.saveTarget && !m_picker->request.printCopyOnly && !m_picker->tags.empty())
      m_app.tagWhenWritten(answer.saveTarget->path, m_picker->tags);
    rememberPickerFolder();
  }
  m_app.closeWindow(m_window);
}

fs::path FilesWindow::pickerDestination() const {
  if (m_picker->request.directory && m_browser->selectionCount() > 0) {
    const auto paths = selectedPaths();
    if (!paths.empty() && (m_picker->request.kind != PickerPortal::Request::Kind::SaveFiles || paths.size() == 1)) {
      return paths.front();
    }
  }
  return inFolder() ? location() : fs::path{};
}

void FilesWindow::updatePickerFooter() {
  if (!m_picker) {
    return;
  }
  const auto& request = m_picker->request;
  using Kind = PickerPortal::Request::Kind;
  if (const auto destination = pickerDestination(); m_picker->destination != destination) {
    m_picker->destination = destination;
    m_picker->confirmReplace.reset();
    m_picker->confirmHidden.reset();
    m_picker->saveError.clear();
    if (m_picker->proposedCopy && m_picker->proposedCopy->target.parent_path() != destination) {
      m_picker->proposedCopy.reset();
      m_picker->printConflict = false;
    }
  }
  if (!m_pickerPrimary) {
    return;
  }
  const auto& folder = m_picker->destination;
  const bool replacing = m_picker->confirmReplace.has_value();
  const bool hidden = !replacing && m_picker->confirmHidden.has_value();
  const bool save = request.kind == Kind::Save;
  const auto error = save ? nameError(m_picker->name) : std::string{};
  if (m_pickerDestination) {
    const auto text = request.directory && request.multiple && m_browser->selectionCount() > 1 ?
        i18n::tr("files.picker.folders", "count", m_browser->selectionCount()) :
        folder.empty() ? i18n::tr("files.picker.choose-folder") :
        request.directory ? folder.string() :
        i18n::tr("files.picker.save-to", "folder",
                 folder.filename().empty() || pickerTargets::hiddenPlace(folder) ? folder.string() : folder.filename().string());
    m_pickerDestination->setText(text);
  }
  if (m_pickerNote) {
    auto note = m_picker->saveError;
    bool informational = false;
    if (replacing) {
      note = i18n::tr("files.picker.replace-confirm", "name", m_picker->name);
      informational = true;
    } else if (note.empty() && hidden) {
      note = i18n::tr("files.picker.hidden-confirm", "path", m_picker->confirmHidden->string());
      informational = true;
    } else if (note.empty() && m_picker->printConflict) {
      note = i18n::tr("files.picker.print-retry");
    } else if (note.empty() && m_picker->proposedCopy) {
      note = i18n::tr("files.picker.print-copy-note", "name", m_picker->name);
      informational = true;
    } else if (note.empty() && (!m_picker->name.empty() || !request.currentName.empty())) {
      note = error;
    }
    m_pickerNote->setVisible(!note.empty());
    m_pickerNote->setParticipatesInLayout(!note.empty());
    m_pickerNote->setText(note);
    m_pickerNote->setColor(colorSpecFromRole(informational ? ColorRole::Label2 : ColorRole::DangerText));
    if (m_pickerName) {
      m_pickerName->setInvalid(!informational && !note.empty());
    }
  }
  const auto text = replacing ? i18n::tr("files.picker.replace")
      : hidden               ? i18n::tr("files.picker.hidden-use")
                             : pickerPrimaryLabel();
  if (m_pickerPrimary->label() == nullptr || m_pickerPrimary->label()->text() != text) {
    kLog.debug("picker primary [{}]", Private{text});
    m_pickerPrimary->setText(text);
  }
  m_pickerPrimary->setVariant(replacing ? ButtonVariant::Destructive : ButtonVariant::Primary);
  m_pickerPrimary->setEnabled(!m_picker->batchPlanning && error.empty() && (request.kind == Kind::Open ? !request.directory || !folder.empty() : inFolder()));
  m_window.invalidate();
}

void FilesWindow::openPickerOptions(const Node* anchor, bool tags) {
  if (!m_picker || m_window.hasSheet()) {
    return;
  }
  std::vector<ContextMenuControlEntry> entries;
  std::vector<std::function<void(Picker&)>> actions;
  if (tags) {
    for (const TagDef& tag : loadTagConfig()) {
      if (!tag.sidebar) {
        continue;
      }
      actions.emplace_back([name = tag.name](Picker& picker) {
        if (std::erase(picker.tags, name) == 0) {
          picker.tags.push_back(name);
        }
      });
      entries.push_back({.id = static_cast<std::int32_t>(actions.size()), .label = tag.name, .checkmark = true,
                         .toggleState = std::ranges::contains(m_picker->tags, tag.name) ? 1 : 0,
                         .indicatorColor = ColorSpec{.role = std::nullopt, .fixed = rgbHex(tag.rgb), .alpha = 1.0F}});
    }
  } else {
    for (std::size_t i = 0; i < m_picker->choices.size(); ++i) {
      const auto& choice = m_picker->choices[i];
      if (choice.options.empty()) {
        actions.emplace_back([i](Picker& picker) {
          auto& value = picker.choices[i].value;
          value = value == "true" ? "false" : "true";
        });
        entries.push_back({.id = static_cast<std::int32_t>(actions.size()), .label = choice.label,
                           .checkmark = true, .toggleState = choice.value == "true" ? 1 : 0});
      } else {
        ContextMenuControlEntry group{.label = choice.label, .hasSubmenu = true};
        for (const auto& [value, label] : choice.options) {
          actions.emplace_back([i, option = value](Picker& picker) { picker.choices[i].value = option; });
          group.children.push_back({.id = static_cast<std::int32_t>(actions.size()), .label = label,
                                    .radio = true, .toggleState = value == choice.value ? 1 : 0});
        }
        entries.push_back(std::move(group));
      }
    }
  }
  if (entries.empty()) {
    return;
  }
  float x = 0.0F, y = 0.0F;
  Node::mapToScene(anchor, 0.0F, 0.0F, x, y);
  m_window.openContextMenu(std::move(entries), x, y,
                           [this, alive = std::weak_ptr<bool>(m_alive), actions = std::move(actions)](std::int32_t id) {
                             if (!alive.expired() && m_picker && id > 0 && static_cast<std::size_t>(id) <= actions.size()) {
                               actions[id - 1](*m_picker);
                               rebuild();
                             }
                           }, AppWindow::ContextMenuOrigin::Button);
}

std::unique_ptr<Node> FilesWindow::buildPickerFooter(Renderer& renderer, float s, float width) {
  const auto& request = m_picker->request;
  using Kind = PickerPortal::Request::Kind;
  auto column = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s, .paddingV = Tokens::spaceP12 * s,
                            .paddingH = Tokens::spaceP12 * s});
  const bool save = request.kind == Kind::Save;
  const bool narrow = width < Tokens::componentFilesPickerNarrowWidth * s;
  const auto options = [this, s](bool tags) {
    auto button = ui::button({.text = i18n::tr(tags ? "files.picker.tags" : "files.picker.options"),
                              .glyph = std::string(tags ? "tag" : "adjustments-horizontal"),
                              .fontSize = Style::fontSizeBody * s, .glyphSize = Tokens::sizeSymbolInline * s,
                              .variant = ButtonVariant::Default});
    if (tags && !m_picker->tags.empty()) {
      button->setBadge(std::to_string(m_picker->tags.size()));
    }
    button->setOnClick([this, anchor = button.get(), tags] { openPickerOptions(anchor, tags); });
    return button;
  };
  if (save) {
    auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s});
    row->addChild(ui::label({.text = i18n::tr("files.picker.save-as"), .fontSize = Style::fontSizeBody * s,
                             .color = colorSpecFromRole(ColorRole::Label2), .width = Tokens::componentFilesFieldLabel * s}));
    const std::size_t dot = m_picker->name.rfind('.');
    const std::size_t stem = dot == std::string::npos || dot == 0 ? m_picker->name.size() : dot;
    const bool focusName = !m_picker->nameFocused;
    m_picker->nameFocused = true;
    row->addChild(ui::input({
        .out = &m_pickerName,
        .value = m_picker->name,
        .placeholder = i18n::tr("files.picker.name"),
        .fontSize = Style::fontSizeBody * s,
        .minLayoutWidth = Tokens::sizeControlM * s,
        .flexGrow = 1.0F,
        .onChange =
            [this](const std::string& text) {
              if (m_picker.has_value()) {
                m_picker->name = text;
                m_picker->confirmReplace.reset();
                m_picker->confirmHidden.reset();
                m_picker->saveError.clear();
                m_picker->printConflict = false;
                m_picker->proposedCopy.reset();
                updatePickerFooter();
              }
            },
        .onSubmit = [this](const std::string&) { pickerAccept(); },
        .onKeyEvent = [this](std::uint32_t key, std::uint32_t mods) {
          if (key != XKB_KEY_Escape || mods || !m_pickerName || m_pickerName->composing()) {
            return false;
          }
          pickerCancel();
          return true;
        },
        .configure =
            [this, focusName, stem](Input& input) {
              input.setOnFocusLoss([this, field = &input] {
                if (m_picker && m_picker->nameFocused && m_picker->name == field->value()) {
                  m_picker->anchor = field->selectionAnchor();
                  m_picker->caret = field->caret();
                }
              });
              input.inputArea()->setTabFocusKey("picker.name");
              if (focusName) {
                input.selectRange(0, stem); // the name without its extension, ready to type over
                m_window.input().setFocus(input.inputArea());
              } else {
                input.selectRange(m_picker->anchor, m_picker->caret);
              }
            },
    }));
    if (!request.printCopyOnly) {
      row->addChild(options(true));
    }
    column->addChild(std::move(row));
  }
  if (request.kind != Kind::Open || request.directory) {
    column->addChild(ui::label({.out = &m_pickerNote, .fontSize = Style::fontSizeCaption * s,
                                .maxLines = 2, .ellipsize = TextEllipsize::Middle}));
  }
  const float gap = Tokens::spaceP8 * s;
  const float available = width - 2.0F * Tokens::spaceP12 * s;
  const float nameMin = Tokens::componentFilesNameMin * s;
  std::unique_ptr<Label> destination;
  if (request.kind != Kind::Open || request.directory) {
    destination = ui::label({
        .out = &m_pickerDestination, .fontSize = Style::fontSizeCaption * s, .fontWeight = FontWeight::Medium,
        .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1, .ellipsize = TextEllipsize::Middle,
    });
  }
  auto footer = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .gap = gap});
  if (!m_picker->choices.empty()) {
    auto choices = options(false);
    choices->setMaxWidth(nameMin);
    footer->addChild(std::move(choices));
  }
  if (!request.directory && request.filters.size() > 1) {
    std::vector<std::string> names;
    for (const auto& filter : request.filters) {
      names.push_back(filter.name);
    }
    footer->addChild(ui::select({
        .options = std::move(names),
        .selectedIndex = m_picker->filter,
        .fontSize = Style::fontSizeBody * s,
        .width = (narrow ? Tokens::componentFilesNameMin : Tokens::componentFilesSearchWidthMin) * s,
        .onSelectionChanged = [this](std::size_t index, std::string_view) { setPickerFilter(index); },
    }));
  }
  auto cancel = ui::button({.text = std::string(i18n::tr("common.actions.cancel")), .fontSize = Style::fontSizeBody * s,
                            .variant = ButtonVariant::Default, .maxWidth = nameMin, .onClick = [this] { pickerCancel(); }});
  const float cancelSpace = cancel->measure(renderer, {}).width + gap;
  const float primaryLimit = std::max(nameMin, available - cancelSpace);
  auto primary = ui::button({.out = &m_pickerPrimary, .fontSize = Style::fontSizeBody * s, .variant = ButtonVariant::Primary,
                             .maxWidth = primaryLimit, .onClick = [this] { pickerAccept(true); }});
  updatePickerFooter();

  // A caller's label can be much wider than Save. Keep Cancel + the action together
  // and move the pair below the options before they crowd the destination out.
  const float primarySpace = m_picker->confirmReplace ? primaryLimit : std::max(nameMin, primary->measure(renderer, {}).width);
  const float actions = cancelSpace + primarySpace;
  const bool hasOptions = !footer->children().empty();
  const float extras = hasOptions ? footer->measure(renderer, {}).width + gap : 0.0F;
  const bool wrap = hasOptions && extras + actions + (destination ? nameMin + gap : 0.0F) > available;
  if (destination && (wrap ? extras : actions + extras) + nameMin + gap > available) {
    column->addChild(std::move(destination));
  }
  if (!wrap) {
    // Changing to Replace or Open N must also respect this row's allocation.
    primary->setMaxWidth(primaryLimit - extras - (destination ? nameMin + gap : 0.0F));
  }
  if (destination) {
    destination->setFlexGrow(1.0F);
    footer->insertChildAt(0, std::move(destination));
  }
  if (wrap) {
    column->addChild(std::move(footer));
    footer = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .gap = gap});
  }
  footer->addChild(std::move(cancel));
  footer->addChild(std::move(primary));
  column->addChild(std::move(footer));
  return column;
}
