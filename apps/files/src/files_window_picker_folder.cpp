#include "files_window.h"

#include "core/blocking_pool.h"
#include "core/log.h"
#include "design_tokens.h"
#include "files_app.h"
#include "picker_name.h"
#include "render/scene/input_area.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <cerrno>
#include <fcntl.h>
#include <glib.h>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {
  constexpr Logger kLog("picker");

  struct Destination {
    std::uint64_t device = 0;
    std::uint64_t inode = 0;
    int error = 0;

    [[nodiscard]] bool matches(const struct stat& info) const {
      return info.st_dev == device && info.st_ino == inode;
    }
  };

  Destination checkDirectory(const fs::path& path, bool row) {
    struct stat info {};
    if (::fstatat(AT_FDCWD, path.c_str(), &info, row ? AT_SYMLINK_NOFOLLOW : 0) < 0) {
      return {.error = errno};
    }
    if (!S_ISDIR(info.st_mode)) {
      return {.error = ENOTDIR};
    }
    return {info.st_dev, info.st_ino, ::access(path.c_str(), W_OK | X_OK) == 0 ? 0 : errno};
  }
} // namespace

struct FilesWindow::PickerDirectory {
  std::uint64_t request;
  fs::path path;
  std::optional<Destination> access;
};

struct FilesWindow::FolderSheet {
  fs::path path;
  std::optional<Destination> target;
  std::string name;
  std::string error;
  bool pending = false;
};

void FilesWindow::syncPickerDirectory() {
  const bool real = inFolder() && location().is_absolute() && !m_browser->searchState();
  if (m_pickerDirectory && real && m_pickerDirectory->request == pickerId() && m_pickerDirectory->path == location()) {
    return;
  }
  if (m_folderSheet) {
    cancelPickerFolder();
  }
  m_pickerDirectory.reset();
  if (real) {
    auto here = std::make_shared<PickerDirectory>(PickerDirectory{m_picker->id, location(), {}});
    m_pickerDirectory = here;
    BlockingPool::instance().run<Destination>(
        m_alive, [path = here->path] { return checkDirectory(path, false); },
        [this, here](Destination result) {
          if (here == m_pickerDirectory && here->request == pickerId()) {
            here->access = result;
            updateFolderButton();
            kLog.debug("new folder access {}", result.error);
          }
        });
  }
  updateFolderButton();
}

bool FilesWindow::canCreatePickerFolder() const {
  return m_pickerDirectory && m_pickerDirectory->request == pickerId() && m_pickerDirectory->path == location() &&
         inFolder() && !m_browser->searchState() && m_pickerDirectory->access && !m_pickerDirectory->access->error &&
         m_app.fileOps() && !m_window.hasSheet();
}

void FilesWindow::updateFolderButton() {
  if (m_folderButton == nullptr) {
    return;
  }
  const auto& here = m_pickerDirectory;
  const bool writable = here && here->access && !here->access->error;
  const std::string reason = !here ? i18n::tr("files.picker.folder-needed")
                             : !here->access ? i18n::tr("files.picker.folder-checking")
                             : !writable ? std::generic_category().message(here->access->error)
                             : !m_app.fileOps() ? i18n::tr("files.window.no-file-ops-dot")
                                                : "Ctrl+Shift+N";
  m_folderButton->setEnabled(writable && m_app.fileOps());
  const bool readOnly = here && here->access && (here->access->error == EACCES || here->access->error == EROFS);
  m_folderButton->setText(i18n::tr(readOnly ? "files.picker.folder-read-only" : "files.picker.new-folder"));
  m_folderButton->setTooltip(reason);
  m_window.invalidate();
}

void FilesWindow::askPickerFolder(const fs::path& destination) {
  const auto& here = m_pickerDirectory;
  if (!here || here->request != pickerId() || !m_window.isOpen() || m_window.hasSheet() || !inFolder() ||
      location() != here->path || m_browser->searchState() || !destination.is_absolute() || !m_app.fileOps()) {
    return;
  }
  const bool row = destination != location();
  if (row && destination.parent_path() != location()) {
    return;
  }
  auto sheet = std::make_shared<FolderSheet>();
  sheet->path = destination;
  m_folderSheet = sheet;
  if (!row) {
    sheet->target = here->access;
  } else {
    BlockingPool::instance().run<Destination>(
        m_alive, [destination] { return checkDirectory(destination, true); },
        [this, sheet](Destination result) {
          if (sheet != m_folderSheet || !isPicker() || !m_window.isOpen()) {
            return;
          }
          sheet->target = result;
          if (result.error) {
            sheet->error = std::generic_category().message(result.error);
          }
          rebuild();
        });
  }
  m_window.presentSheet([this, sheet](float s) { return buildPickerFolderSheet(sheet, s); },
                        [this] { cancelPickerFolder(); });
  kLog.debug("new folder sheet");
}

void FilesWindow::cancelPickerFolder() {
  m_folderSheet.reset();
  m_window.dismissSheet();
}

void FilesWindow::submitPickerFolder(const std::shared_ptr<FolderSheet>& sheet) {
  const auto here = m_pickerDirectory;
  if (sheet != m_folderSheet || !here || here->request != pickerId() || here->path != location() ||
      !m_window.isOpen() || !inFolder() || m_browser->searchState() || !sheet->target || sheet->target->error ||
      sheet->pending || !m_app.fileOps()) {
    return;
  }
  sheet->error = picker::nameError(sheet->name);
  if (!sheet->error.empty()) {
    rebuild();
    return;
  }
  sheet->pending = true;
  rebuild();
  const auto current = [this, alive = std::weak_ptr<bool>(m_alive), here, sheet] {
    return !alive.expired() && m_window.isOpen() && sheet == m_folderSheet && here == m_pickerDirectory &&
           here->request == pickerId() && here->path == location() && inFolder() && !m_browser->searchState();
  };
  const auto fail = [this, sheet](const std::string& error) {
    sheet->pending = false;
    sheet->error = error;
    kLog.debug("new folder failed");
    rebuild();
  };
  const fs::path created = sheet->path / sheet->name;
  m_app.fileOps()->newFolderExact(sheet->path, sheet->name, sheet->target->device, sheet->target->inode,
      [this, sheet, current, fail, created](const std::string& error) {
        if (!current()) {
          return;
        }
        if (!error.empty()) {
          fail(error);
          return;
        }
        BlockingPool::instance().run<bool>(
            m_alive,
            [parent = sheet->path, expected = *sheet->target, created] {
              struct stat info {};
              return ::stat(parent.c_str(), &info) == 0 && expected.matches(info) &&
                     ::lstat(created.c_str(), &info) == 0 && S_ISDIR(info.st_mode);
            },
            [this, current, fail, created](bool same) {
              if (!current()) {
                return;
              }
              if (!same) {
                fail(i18n::tr("files.picker.folder-changed"));
                return;
              }
              cancelPickerFolder();
              go(created);
            });
      });
}

std::unique_ptr<Node> FilesWindow::buildPickerFolderSheet(const std::shared_ptr<FolderSheet>& sheet, float s) {
  auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s, .padding = Tokens::spaceP16 * s,
                         .width = Tokens::componentSheetWidth * s});
  box->addChild(ui::label({.text = i18n::tr("files.commands.file-new-folder"), .fontSize = Tokens::typeTitle3.size * s,
                           .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(ColorRole::Label1)}));
  char* display = g_filename_display_basename(sheet->path.c_str());
  box->addChild(ui::label({.text = i18n::tr("files.picker.create-in", "folder", display),
                           .fontSize = Style::fontSizeBody * s, .color = colorSpecFromRole(ColorRole::Label2),
                           .maxLines = 1, .ellipsize = TextEllipsize::Middle}));
  g_free(display);
  const bool enabled = sheet->target && !sheet->target->error && !sheet->pending;
  const auto submit = [this, sheet] { submitPickerFolder(sheet); };
  box->addChild(ui::input({
      .value = sheet->name,
      .placeholder = i18n::tr("files.picker.name"),
      .fontSize = Style::fontSizeBody * s,
      .invalid = !sheet->error.empty(),
      .enabled = enabled,
      .onChange = [this, sheet](const std::string& value) {
        if (sheet == m_folderSheet && !sheet->pending) {
          sheet->name = value;
          if (!sheet->error.empty()) {
            sheet->error.clear();
            rebuild();
          }
        }
      },
      .onSubmit = [submit](const std::string&) { submit(); },
      .configure = [this, enabled](Input& input) {
        if (enabled) {
          input.selectRange(input.value().size(), input.value().size());
          m_window.input().setFocus(input.inputArea());
        }
      },
  }));
  if (!sheet->error.empty() || !sheet->target) {
    box->addChild(ui::label({.text = sheet->target ? sheet->error : i18n::tr("files.picker.folder-checking"),
                             .fontSize = Style::fontSizeCaption * s,
                             .color = colorSpecFromRole(sheet->target ? ColorRole::DangerText : ColorRole::Label2),
                             .maxLines = 2, .ellipsize = TextEllipsize::Middle}));
  }
  auto buttons = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .gap = Tokens::spaceP8 * s});
  buttons->addChild(ui::button({.text = i18n::tr("common.actions.cancel"), .fontSize = Style::fontSizeBody * s,
                                .variant = ButtonVariant::Default,
                                .onClick = [this, sheet] { if (sheet == m_folderSheet) cancelPickerFolder(); }}));
  buttons->addChild(ui::button({.text = i18n::tr("files.picker.create-folder"), .fontSize = Style::fontSizeBody * s,
                                .enabled = enabled, .variant = ButtonVariant::Primary, .onClick = submit}));
  box->addChild(std::move(buttons));
  return box;
}
