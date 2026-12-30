#include "ui/dialogs/file_dialog_sheet.h"

#include "core/deferred_call.h"
#include "core/files/directory_watcher.h"
#include "core/input/key_modifiers.h"
#include "core/input/keybind_matcher.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "render/core/render_styles.h"
#include "render/core/renderer.h"
#include "render/scene/input_area.h"
#include "tokens/files.h"
#include "tokens/sidebar.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/files/file_browser.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <glib.h>

namespace fs = std::filesystem;

namespace {
  const float& kSidebar = Tokens::componentSidebarWidth;
  const float& kHeader = Tokens::sizeControlXl; // rulebook 9.12 app header 48
  const float& kFooter = Tokens::spaceP64;

  fs::path startDirectory(const fs::path& preferred) {
    std::error_code ec;
    fs::path p = preferred;
    if (!p.empty() && !fs::is_directory(p, ec)) {
      p = p.parent_path();
    }
    if (!p.empty() && fs::is_directory(p, ec)) {
      return p;
    }
    return g_get_home_dir();
  }

  std::string lower(std::string s) {
    std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
  }

  // The title keeps its width while the header's tools fold for it, down to the view switch and the search circle.
  class HeaderRow final : public Flex {
  public:
    Label* title = nullptr;
    Node* accessory = nullptr;
    float accessoryMin = 0.0F;

  protected:
    void doLayout(Renderer& renderer) override {
      fit(renderer, width());
      Flex::doLayout(renderer);
    }
    void doArrange(Renderer& renderer, const LayoutRect& rect) override {
      fit(renderer, rect.width);
      Flex::doArrange(renderer, rect);
    }

  private:
    void fit(Renderer& renderer, float width) {
      if (title == nullptr || accessory == nullptr || width <= 0.0F) {
        return;
      }
      float room = width
          - paddingLeft()
          - paddingRight()
          - gap() * static_cast<float>(std::max<std::size_t>(1, children().size()) - 1);
      for (const auto& child : children()) {
        if (child.get() != title && child.get() != accessory) {
          room -= child->measure(renderer, {}).width;
        }
      }
      title->setMaxWidth(std::max(1.0F, room - accessoryMin));
    }
  };
} // namespace

DirectoryWatcher& FileDialogSheet::watcher() {
  static DirectoryWatcher watcher;
  return watcher;
}

FileDialogSheet::FileDialogSheet(ThumbnailService* thumbnails) : m_thumbnails(thumbnails) {}

FileDialogSheet::~FileDialogSheet() { *m_alive = false; }

std::unique_ptr<Node> FileDialogSheet::releaseRoot() {
  m_rootPtr = m_root.get();
  return std::move(m_root);
}

void FileDialogSheet::create() {
  m_options = FileDialog::currentOptions();
  const float s = m_scale;
  FileBrowser::Host host{
      .invalidate =
          [this] {
            if (m_host != nullptr) {
              m_host->requestLayout();
            }
          },
      .rebuild = {},
      .openFile = [this](const fs::path& path) { openFile(path); },
      .changed = [this] { updateControls(); },
      .modifiers = {},
      .menu = {},
  };
  FileBrowser::Options options{
      .scale = s,
      .view = m_options.defaultViewMode == FileDialogViewMode::Grid ? FileBrowser::View::Icons : FileBrowser::View::List,
      .showHidden = m_options.showHiddenFiles,
      .extraPlaces = {},
      .enabled = {},
      .thumbnails = m_thumbnails,
  };
  if (m_options.mode == FileDialogMode::SelectFolder) {
    options.enabled = [](const FileInfo& info) { return info.isDir; };
  } else if (!m_options.extensions.empty()) {
    std::vector<std::string> exts;
    for (const std::string& e : m_options.extensions) {
      exts.push_back(lower(e.starts_with('.') ? e : "." + e));
    }
    options.enabled = [exts](const FileInfo& info) {
      const std::string ext = lower(fs::path(info.displayName()).extension().string());
      return std::ranges::contains(exts, ext);
    };
  }
  m_browser = std::make_unique<FileBrowser>(watcher(), *m_animations, std::move(host), std::move(options));

  auto root = ui::row({.align = FlexAlign::Stretch});
  auto sidebar = ui::column({.align = FlexAlign::Stretch, .fill = colorSpecFromRole(ColorRole::SolidThin),
                             .clipChildren = true, .width = kSidebar * s});
  sidebar->setRadii(Radii(m_cardRadius, 0.0F, 0.0F, m_cardRadius));
  sidebar->addChild(m_browser->buildSidebar(kSidebar * s));
  root->addChild(std::move(sidebar));
  root->addChild(ui::separator({.orientation = SeparatorOrientation::VerticalRule}));

  auto main = ui::column({.align = FlexAlign::Stretch, .flexGrow = 1.0F});
  auto header = std::make_unique<HeaderRow>();
  header->setDirection(FlexDirection::Horizontal);
  header->setAlign(FlexAlign::Center);
  header->setGap(Tokens::spaceP12 * s);
  header->setPadding(0.0F, Tokens::spaceP8 * s);
  header->setSize(0.0F, kHeader * s);
  std::size_t slot = 0;
  for (const auto& [glyph, back] : {std::pair{"chevron-left", true}, std::pair{"chevron-right", false}}) {
    header->addChild(ui::button({
        .out = &m_nav[slot++],
        .glyph = std::string(glyph),
        .name = i18n::tr(back ? "common.actions.back" : "common.actions.forward"),
        .glyphSize = Tokens::sizeSymbol * s,
        .variant = ButtonVariant::Ghost,
        .radius = Style::scaledRadiusSm(s),
        .width = Tokens::sizeControlM * s,
        .height = Tokens::sizeControlM * s,
        .onClick = [this, back] { back ? m_browser->back() : m_browser->forward(); },
    }));
  }
  header->addChild(ui::label({
      .out = &m_title,
      .fontSize = Tokens::typeTitle2.size * s,
      .fontWeight = FontWeight::SemiBold,
      .color = colorSpecFromRole(ColorRole::Label1),
      .maxLines = 1,
      .ellipsize = TextEllipsize::Middle,
  }));
  auto accessory = m_browser->buildHeaderAccessory();
  accessory->setFlexGrow(1.0F);
  header->title = m_title;
  header->accessory = accessory.get();
  if (const auto* tools = dynamic_cast<const Flex*>(accessory.get()); tools != nullptr) {
    header->accessoryMin = tools->minWidth();
  }
  header->addChild(std::move(accessory));
  main->addChild(std::move(header));
  main->addChild(m_browser->buildContent());

  auto footer = ui::row({.align = FlexAlign::Center, .gap = Style::spaceSm * s, .paddingH = Style::spaceMd * s,
                         .height = kFooter * s});
  if (m_options.mode == FileDialogMode::Save) {
    footer->addChild(ui::label({.text = i18n::tr("ui.dialogs.file.save-as"), .fontSize = Style::fontSizeBody * s,
                                .color = colorSpecFromRole(ColorRole::Label2)}));
    footer->addChild(ui::input({
        .out = &m_name,
        .value = m_options.defaultFilename,
        .placeholder = i18n::tr("ui.dialogs.file.filename-placeholder"),
        .fontSize = Style::fontSizeBody * s,
        .controlHeight = Style::controlHeight * s,
        .width = Tokens::componentFilesNameField * s,
        .onChange = [this](const std::string&) { updateControls(); },
        .onSubmit = [this](const std::string&) { submit(); },
    }));
  }
  if (m_options.mode == FileDialogMode::Open && !m_options.chooseFolderLabel.empty()) {
    footer->addChild(ui::button({
        .text = m_options.chooseFolderLabel,
        .fontSize = Style::fontSizeBody * s,
        .controlHeight = Style::controlHeight * s,
        .variant = ButtonVariant::Secondary,
        .onClick = [this] {
          DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive)] {
            if (!alive.expired()) {
              chooseFolder();
            }
          });
        },
    }));
  }
  footer->addChild(ui::spacer());
  footer->addChild(ui::button({
      .text = i18n::tr("common.actions.cancel"),
      .fontSize = Style::fontSizeBody * s,
      .controlHeight = Style::controlHeight * s,
      .variant = ButtonVariant::Secondary,
      .minWidth = 92.0F * s,
      .onClick =
          [this] {
            DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive)] {
              if (!alive.expired() && m_host != nullptr) {
                m_host->cancel();
              }
            });
          },
  }));
  const std::string okText = m_options.mode == FileDialogMode::Save           ? i18n::tr("ui.dialogs.file.actions.save")
      : m_options.mode == FileDialogMode::SelectFolder                         ? i18n::tr("ui.dialogs.file.actions.choose")
                                                                               : i18n::tr("ui.dialogs.file.actions.open");
  footer->addChild(ui::button({
      .out = &m_ok,
      .text = okText,
      .fontSize = Style::fontSizeBody * s,
      .controlHeight = Style::controlHeight * s,
      .variant = ButtonVariant::Primary,
      .minWidth = 92.0F * s,
      .onClick =
          [this] {
            DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive)] {
              if (!alive.expired()) {
                submit();
              }
            });
          },
  }));
  main->addChild(ui::separator({}));
  // Its own line: the footer has no room for it beside the name field.
  if (m_options.confirmReplace) {
    auto notice = ui::row({.out = &m_notice, .align = FlexAlign::Center, .paddingH = Style::spaceMd * s,
                           .visible = false});
    notice->addChild(ui::label({
        .out = &m_noticeText,
        .fontSize = Style::fontSizeBody * s,
        .color = colorSpecFromRole(ColorRole::Label1),
        .maxLines = 2,
        .textAlign = TextAlign::End,
        .ellipsize = TextEllipsize::Middle,
        .flexGrow = 1.0F,
    }));
    notice->setMinHeight(Style::controlHeight * s);
    main->addChild(std::move(notice));
  }
  main->addChild(std::move(footer));
  root->addChild(std::move(main));

  m_root = std::move(root);
  if (m_animations != nullptr) {
    m_root->setAnimationManager(m_animations);
  }
}

void FileDialogSheet::onOpen(std::string_view /*context*/) {
  m_browser->jump(startDirectory(m_options.startDirectory));
  updateControls();
}

void FileDialogSheet::onClose() {
  if (m_browser != nullptr && !m_browser->location().empty()) {
    FileDialog::setLastBrowsedDirectory(m_browser->location());
  }
  m_title = nullptr;
  m_name = nullptr;
  m_ok = nullptr;
  m_notice = nullptr;
  m_noticeText = nullptr;
  m_askedToReplace.clear();
  m_nav = {};
  m_rootPtr = nullptr;
}

void FileDialogSheet::layout(Renderer& renderer, float width, float height) {
  Node* r = root();
  if (r == nullptr) {
    return;
  }
  r->setSize(width, height);
  r->layout(renderer);
}

void FileDialogSheet::update(Renderer& /*renderer*/) {}

InputArea* FileDialogSheet::initialFocusArea() const {
  if (m_name != nullptr) {
    return m_name->inputArea();
  }
  return m_browser != nullptr ? m_browser->focusArea() : nullptr;
}

bool FileDialogSheet::nameFocused() const {
  return m_name != nullptr && m_host != nullptr && m_host->focusedArea() == m_name->inputArea();
}

bool FileDialogSheet::handleKey(const KeyboardEvent& event) {
  if (!event.pressed || event.preedit || m_browser == nullptr) {
    return false;
  }
  if (KeybindMatcher::matches(KeybindAction::Cancel, event.sym, event.modifiers) && m_browser->selectionCount() == 0) {
    if (m_host != nullptr) {
      m_host->cancel();
    }
    return true;
  }
  if (nameFocused()) {
    return false; // the name field takes its keys; Enter submits through onSubmit
  }
  if (KeybindMatcher::matches(KeybindAction::Validate, event.sym, event.modifiers) && m_browser->selectionCount() == 0) {
    submit();
    return true;
  }
  return m_browser->onKey(event);
}

void FileDialogSheet::openFile(const fs::path& path) {
  if (m_options.mode == FileDialogMode::Save) {
    if (m_name != nullptr) {
      m_name->setValue(path.filename().string());
    }
    return;
  }
  if (m_options.mode == FileDialogMode::Open && m_host != nullptr) {
    FileDialog::setLastBrowsedDirectory(m_browser->location());
    m_host->accept(path);
  }
}

void FileDialogSheet::submit() {
  if (m_host == nullptr || m_browser == nullptr) {
    return;
  }
  const auto selected = m_browser->selectedPaths();
  std::error_code ec;
  switch (m_options.mode) {
  case FileDialogMode::Open:
    if (selected.size() == 1) {
      if (fs::is_directory(selected.front(), ec)) {
        m_browser->go(selected.front());
        return;
      }
      FileDialog::setLastBrowsedDirectory(m_browser->location());
      m_host->accept(selected.front());
    }
    return;
  case FileDialogMode::Save: {
    const std::string name = m_name != nullptr ? m_name->value() : std::string();
    if (name.empty() || name.find('/') != std::string::npos || name == "." || name == "..") {
      return;
    }
    const fs::path target = saveTarget();
    if (m_options.confirmReplace && target != m_askedToReplace && fs::exists(target, ec)) {
      m_askedToReplace = target;
      updateControls();
      return;
    }
    FileDialog::setLastBrowsedDirectory(m_browser->location());
    m_host->accept(target);
    return;
  }
  case FileDialogMode::SelectFolder:
    FileDialog::setLastBrowsedDirectory(m_browser->location());
    m_host->accept(selected.size() == 1 && fs::is_directory(selected.front(), ec) ? selected.front()
                                                                                    : m_browser->location());
    return;
  }
}

fs::path FileDialogSheet::saveTarget() const {
  fs::path target = m_browser->location() / (m_name != nullptr ? m_name->value() : std::string());
  if (m_options.confirmReplace && !m_options.extensions.empty()) {
    const std::string& wanted = m_options.extensions.front();
    if (lower(target.extension().string()) != lower(wanted)) {
      target += wanted;
    }
  }
  return target;
}

void FileDialogSheet::chooseFolder() {
  if (m_host == nullptr || m_browser == nullptr) {
    return;
  }
  std::error_code ec;
  const auto selected = m_browser->selectedPaths();
  FileDialog::setLastBrowsedDirectory(m_browser->location());
  m_host->accept(
      selected.size() == 1 && fs::is_directory(selected.front(), ec) ? selected.front() : m_browser->location()
  );
}

void FileDialogSheet::updateControls() {
  if (m_browser == nullptr) {
    return;
  }
  if (m_title != nullptr) {
    m_title->setText(m_options.title.empty() ? m_browser->title() : m_options.title);
  }
  if (m_nav[0] != nullptr) {
    m_nav[0]->setEnabled(m_browser->canBack());
    m_nav[1]->setEnabled(m_browser->canForward());
  }
  if (m_ok != nullptr) {
    std::error_code ec;
    const auto selected = m_browser->selectedPaths();
    bool ok = true;
    if (m_options.mode == FileDialogMode::Open) {
      ok = selected.size() == 1;
    } else if (m_options.mode == FileDialogMode::Save) {
      ok = m_name != nullptr && !m_name->value().empty();
    }
    m_ok->setEnabled(ok);
  }
  if (m_options.mode == FileDialogMode::Save && m_name != nullptr) {
    const auto rows = m_browser->selectedRows();
    if (rows.size() == 1 && !rows.front()->isDir) {
      m_name->setValue(rows.front()->displayName());
    }
  }
  if (m_notice != nullptr && m_ok != nullptr && m_name != nullptr) {
    const bool asking = !m_askedToReplace.empty() && m_askedToReplace == saveTarget();
    m_notice->setVisible(asking);
    m_noticeText->setText(
        asking ? i18n::tr("ui.dialogs.file.exists", "name", m_askedToReplace.filename().string()) : std::string{}
    );
    m_ok->setText(asking ? i18n::tr("ui.dialogs.file.actions.replace") : std::string("Save"));
  }
  if (m_host != nullptr) {
    m_host->requestLayout();
    m_host->requestRedraw();
  }
}
