#include "settings_window.h"

#include "app/app_window.h"
#include "core/input/key_modifiers.h"
#include "core/log.h"
#include "design_tokens.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "ui/builders.h"
#include "ui/controls/label.h"
#include "ui/files/file_icon.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <glib.h>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace fs = std::filesystem;

namespace {
  constexpr Logger kLog("files-settings");

  std::string tildePath(const std::string& path) {
    const std::string home = g_get_home_dir();
    return path == home || path.starts_with(home + "/") ? "~" + path.substr(home.size()) : path;
  }

  std::unique_ptr<Node> ghostButton(std::string text, float s, std::function<void()> onClick) {
    return ui::button({.text = std::move(text),
                       .fontSize = Tokens::typeFootnote.size * s,
                       .variant = ButtonVariant::Ghost,
                       .radius = Style::scaledRadiusSm(s),
                       .height = Tokens::sizeControlS * s,
                       .onClick = std::move(onClick)});
  }

  std::unique_ptr<Node> keycaps(const KeyChord& chord, float s) {
    auto caps = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s});
    for (std::string& key : AppWindow::keycapTexts(chord)) {
      caps->addChild(ui::keycap({.text = std::move(key), .scale = s}));
    }
    return caps;
  }

  std::unique_ptr<Label> text(std::string words, float size, ColorRole role, FontWeight weight = FontWeight::Medium) {
    return ui::label({.text = std::move(words), .fontSize = size, .fontWeight = weight, .color = colorSpecFromRole(role), .maxLines = 1,
                      .ellipsize = TextEllipsize::End});
  }

  // A sidebar row as the preview and the Sidebar page name it: its id in files.toml, its art and its words.
  struct SidebarRow {
    std::string id;
    std::string art;
    std::string label;
  };

  std::vector<SidebarRow> sidebarRows() {
    const auto user = [](const char* id, GUserDirectory dir) {
      const char* path = g_get_user_special_dir(dir);
      return SidebarRow{id, id, path == nullptr ? std::string() : fs::path(path).filename().string()};
    };
    std::vector<SidebarRow> rows{
        {"recents", "recents", i18n::tr("files.listing.recents")},
        {"starred", "starred", i18n::tr("files.listing.starred")},
        {"home", "home", fs::path(g_get_home_dir()).filename().string()},
        user("desktop", G_USER_DIRECTORY_DESKTOP),
        user("documents", G_USER_DIRECTORY_DOCUMENTS),
        user("downloads", G_USER_DIRECTORY_DOWNLOAD),
        user("pictures", G_USER_DIRECTORY_PICTURES),
        user("music", G_USER_DIRECTORY_MUSIC),
        user("videos", G_USER_DIRECTORY_VIDEOS),
        {"this-pc", "computer", i18n::tr("files.listing.this-pc")},
        {"network", "network", i18n::tr("files.listing.network")},
        {"tags", "", i18n::tr("files.settings.tags")},
        {"trash", "trash", i18n::tr("files.listing.trash")},
    };
    // As in the sidebar: a user folder that is not set up falls back to home, or has no path, and has no row.
    std::erase_if(rows, [&](const SidebarRow& row) {
      return row.label.empty() || (row.id != "home" && row.label == fs::path(g_get_home_dir()).filename().string());
    });
    return rows;
  }
} // namespace

SettingsWindow::SettingsWindow(AppWindow& window, Host host)
    : m_host(std::move(host)),
      m_inspector(window, {.title = i18n::tr("files.settings.title"),
                           .searchPlaceholder = i18n::tr("files.settings.search"),
                           .noResults = [](const std::string& query) { return i18n::tr("files.settings.no-match", "query", query); },
                           .groups = [this] { return groups(); },
                           .notices =
                               [this] {
                                 std::vector<PrefsInspector::Notice> out;
                                 if (const SettingsFileError* error = m_host.error()) {
                                   const std::string where =
                                       error->line > 0 ? i18n::tr("files.settings.line", "line", std::to_string(error->line)) + " " : std::string();
                                   out.push_back({.title = i18n::tr("files.settings.error", "file", m_host.file.filename().string()),
                                                  .detail = where + error->message + ". " + i18n::tr("files.settings.error-kept"),
                                                  .action = i18n::tr("files.settings.open-file"),
                                                  .onAction = m_host.openFile});
                                 }
                                 return out;
                               },
                           .pages =
                               [] {
                                 return std::vector<PrefsInspector::Page>{
                                     {.id = kSidebarPane, .title = i18n::tr("files.settings.sidebar"), .hint = i18n::tr("files.settings.sidebar-hint")},
                                     {.id = kKeyboardPane, .title = i18n::tr("files.settings.keyboard"), .hint = i18n::tr("files.settings.keyboard-hint")}};
                               },
                           .preview = [this](Renderer& renderer, float s, float width, float height) { return preview(renderer, s, width, height); },
                           .previewKey = [] { return std::string(); },
                           .firstKey = [this](const KeyboardEvent& event) { return captureKey(event); },
                           .paneChanged = [this] { m_capture = Idle{}; }}) {}

void SettingsWindow::setCapture(Capture next) {
  m_capture = std::move(next);
  m_inspector.scheduleRefill();
}

bool SettingsWindow::captureKey(const KeyboardEvent& event) {
  if (std::holds_alternative<Idle>(m_capture)) {
    return false;
  }
  if (!event.pressed || event.repeat) {
    return true;
  }
  const auto* replacing = std::get_if<Replacing>(&m_capture);
  const std::string command = replacing != nullptr ? replacing->command : std::get<Recording>(m_capture).command;
  constexpr std::uint32_t kMods = KeyMod::Ctrl | KeyMod::Shift | KeyMod::Alt | KeyMod::Super;
  const std::uint32_t mods = event.modifiers & kMods;
  if (mods == 0 && event.sym == XKB_KEY_Escape) {
    setCapture(Idle{});
    return true;
  }
  if (mods == 0 && event.sym == XKB_KEY_BackSpace) {
    setCapture(Idle{});
    change([command](FilesSettings& x) { x.keys[command] = std::nullopt; });
    return true;
  }
  const bool modifierKey = (event.sym >= XKB_KEY_Shift_L && event.sym <= XKB_KEY_Hyper_R) || event.sym == XKB_KEY_ISO_Level3_Shift ||
                           event.sym == XKB_KEY_ISO_Level5_Shift;
  // Without Ctrl or Alt a key must type nothing: letters jump to a name, and Enter, arrows and Tab move in the list.
  const bool plainKey = (event.sym >= XKB_KEY_F1 && event.sym <= XKB_KEY_F24) || event.sym == XKB_KEY_Delete || event.sym == XKB_KEY_Insert;
  if (modifierKey || (mods & KeyMod::Super) != 0 || ((mods & (KeyMod::Ctrl | KeyMod::Alt)) == 0 && !plainKey)) {
    return true;
  }
  KeyChord chord{event.sym, mods};
  if (chord.sym >= 'A' && chord.sym <= 'Z') {
    chord.sym += 'a' - 'A';
  }
  if (chord.sym == XKB_KEY_ISO_Left_Tab) {
    chord.sym = XKB_KEY_Tab;
  }
  if (isPrintableKey(chord.sym) && !(chord.sym >= 'a' && chord.sym <= 'z')) {
    chord.modifiers &= ~KeyMod::Shift; // Ctrl+plus, not Ctrl+Shift+plus
  }
  const AppCommand* owner = m_host.commands->holder(chord);
  const bool taken = owner != nullptr && owner->id != command;
  if (taken && (replacing == nullptr || replacing->chord != chord)) {
    setCapture(Replacing{command, chord, owner->id});
    return true;
  }
  const std::string other = taken ? owner->id : std::string();
  setCapture(Idle{});
  change([command, chord, other](FilesSettings& x) {
    if (!other.empty()) {
      x.keys[other] = std::nullopt;
    }
    x.keys[command] = chord;
  });
  return true;
}

SettingsWindow::Row SettingsWindow::link(const char* label, std::string detail, const char* pane, const char* keywords) {
  return {.label = i18n::tr(label),
          .detail = std::move(detail),
          .control = [](float s, float) -> std::unique_ptr<Node> {
            auto end = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .width = Tokens::sizeControlM * s,
                                .height = Tokens::sizeControlS * s});
            end->addChild(ui::glyph({.glyph = "chevron-right", .glyphSize = Tokens::sizeSymbolInline * s,
                                     .color = colorSpecFromRole(ColorRole::Label3)}));
            return end;
          },
          .onClick = [this, pane] { m_inspector.showPane(pane); },
          .keywords = i18n::tr(keywords)};
}

std::vector<SettingsWindow::Group> SettingsWindow::groups() {
  const FilesSettings now = m_host.settings();
  const FileBrowserViewState view = m_host.newView();
  const auto toggle = [this](bool value, bool FilesSettings::* field) {
    return PrefsInspector::toggle(value, [this, field](bool on) { change([&](FilesSettings& x) { x.*field = on; }); });
  };
  // Two words side by side, and every word is searched.
  const auto pick = [this](std::vector<const char*> keys, std::size_t selected, std::function<void(FilesSettings&, std::size_t)> set) {
    std::vector<std::string> words;
    for (const char* key : keys) {
      words.push_back(i18n::tr(key));
    }
    return PrefsInspector::segmented(std::move(words), selected,
                                     [this, set = std::move(set)](std::size_t i) { change([&](FilesSettings& x) { set(x, i); }); });
  };
  const auto words = [](std::initializer_list<const char*> keys) {
    std::string out;
    for (const char* key : keys) {
      out += i18n::tr(key) + " ";
    }
    return out;
  };
  const auto newView = [this](std::function<void(FileBrowserViewState&)> edit) {
    FileBrowserViewState next = m_host.newView();
    edit(next);
    m_host.setNewView(next);
    refresh();
  };

  std::vector<Group> out;
  Group opening{.pane = PrefsInspector::kMain, .title = i18n::tr("files.settings.opening"), .rows = {}};
  opening.rows.push_back({.label = i18n::tr("files.settings.click"),
                          .detail = now.singleClick ? i18n::tr("files.settings.click-single-detail") : std::string(),
                          .control = pick({"files.settings.click-double", "files.settings.click-single"}, now.singleClick ? 1 : 0,
                                          [](FilesSettings& x, std::size_t i) { x.singleClick = i == 1; }),
                          .keywords = words({"files.settings.click-double", "files.settings.click-single"})});
  opening.rows.push_back(
      {.label = i18n::tr("files.settings.start"),
       .detail = now.start == FilesSettings::Start::Folder ? tildePath(now.startFolder) : std::string(),
       .control = PrefsInspector::select(
           {i18n::tr("files.settings.start-last"), i18n::tr("files.settings.start-home"), i18n::tr("files.settings.start-folder")},
           static_cast<std::size_t>(now.start),
           [this](std::size_t i) {
             if (static_cast<FilesSettings::Start>(i) != FilesSettings::Start::Folder) {
               change([i](FilesSettings& x) { x.start = static_cast<FilesSettings::Start>(i); });
               return;
             }
             refresh(); // the list shows the old choice until a folder is picked
             m_host.pickFolder([this](const fs::path& folder) {
               change([&](FilesSettings& x) {
                 x.start = FilesSettings::Start::Folder;
                 x.startFolder = folder.string();
               });
             });
           }),
       .keywords = words({"files.settings.start-last", "files.settings.start-home", "files.settings.start-folder"})});
  if (now.start == FilesSettings::Start::Last) {
    opening.rows.push_back({.label = i18n::tr("files.settings.restore-tabs"),
                            .detail = i18n::tr("files.settings.restore-tabs-detail"),
                            .control = toggle(now.restoreTabs, &FilesSettings::restoreTabs)});
  }
  out.push_back(std::move(opening));

  out.push_back({PrefsInspector::kMain,
                 i18n::tr("files.settings.tabs"),
                 {{.label = i18n::tr("files.settings.tab-bar"),
                   .control = pick({"files.settings.tab-bar-always", "files.settings.tab-bar-two"}, static_cast<std::size_t>(now.tabBar),
                                   [](FilesSettings& x, std::size_t i) { x.tabBar = static_cast<FilesSettings::TabBar>(i); }),
                   .keywords = words({"files.settings.tab-bar-always", "files.settings.tab-bar-two"})},
                  {.label = i18n::tr("files.settings.new-tab"),
                   .control = pick({"files.settings.new-tab-next", "files.settings.new-tab-end"}, static_cast<std::size_t>(now.newTab),
                                   [](FilesSettings& x, std::size_t i) { x.newTab = static_cast<FilesSettings::NewTab>(i); }),
                   .keywords = words({"files.settings.new-tab-next", "files.settings.new-tab-end"})},
                  {.label = i18n::tr("files.settings.full-path"),
                   .detail = i18n::tr("files.settings.full-path-detail"),
                   .control = toggle(now.fullPath, &FilesSettings::fullPath)}}});

  out.push_back(
      {.pane = PrefsInspector::kMain,
       .title = i18n::tr("files.settings.view"),
       .rows = {{.label = i18n::tr("files.settings.new-view"),
                 .control = PrefsInspector::select({i18n::tr("files.view.icons"), i18n::tr("files.view.list"), i18n::tr("files.view.columns"),
                                                    i18n::tr("files.view.gallery")},
                                                   view.view,
                                                   [newView](std::size_t i) {
                                                     newView([i](FileBrowserViewState& v) { v.view = static_cast<std::uint8_t>(i); });
                                                   }),
                 .keywords = words({"files.view.icons", "files.view.list", "files.view.columns", "files.view.gallery"})},
                {.label = i18n::tr("files.commands.view-hidden"),
                 .control = PrefsInspector::toggle(view.showHidden,
                                                   [newView](bool on) { newView([on](FileBrowserViewState& v) { v.showHidden = on; }); })},
                {.label = i18n::tr("files.commands.view-extensions"),
                 .control = PrefsInspector::toggle(view.extensions,
                                                   [newView](bool on) { newView([on](FileBrowserViewState& v) { v.extensions = on; }); })},
                {.label = i18n::tr("files.settings.folders-first"), .control = toggle(now.foldersFirst, &FilesSettings::foldersFirst)},
                {.label = i18n::tr("files.settings.folder-sizes"),
                 .detail = i18n::tr("files.settings.folder-sizes-detail"),
                 .control = toggle(now.folderSizes, &FilesSettings::folderSizes)},
                {.label = i18n::tr("files.settings.git-marks"),
                 .detail = i18n::tr("files.settings.git-marks-detail"),
                 .control = toggle(now.gitMarks, &FilesSettings::gitMarks)},
                {.label = i18n::tr("files.settings.typing"),
                 .control = pick({"files.settings.typing-jump", "files.settings.typing-search"}, static_cast<std::size_t>(now.typing),
                                 [](FilesSettings& x, std::size_t i) { x.typing = static_cast<FilesSettings::Typing>(i); }),
                 .keywords = words({"files.settings.typing-jump", "files.settings.typing-search"})}},
       .footer = i18n::tr("files.settings.view-footer")});

  out.push_back({PrefsInspector::kMain,
                 i18n::tr("files.settings.ask"),
                 {{.label = i18n::tr("files.settings.ask-trash"),
                   .detail = i18n::tr("files.settings.ask-trash-detail"),
                   .control = toggle(now.askTrash, &FilesSettings::askTrash)},
                  {.label = i18n::tr("files.settings.ask-delete"),
                   .detail = i18n::tr(now.askDelete ? "files.settings.ask-delete-detail" : "files.settings.ask-delete-off"),
                   .control = toggle(now.askDelete, &FilesSettings::askDelete),
                   .detailTone = now.askDelete ? Row::Tone::Plain : Row::Tone::Warning}}});

  const std::size_t hidden = static_cast<std::size_t>(
      std::ranges::count_if(sidebarRows(), [&](const SidebarRow& row) { return now.hidden.contains(row.id); }));
  out.push_back({PrefsInspector::kMain,
                 "",
                 {link("files.settings.sidebar",
                       hidden == 0 ? i18n::tr("files.settings.sidebar-all") : i18n::trp("files.settings.sidebar-hidden", static_cast<long>(hidden)),
                       kSidebarPane, "files.settings.sidebar-words"),
                  link("files.settings.keyboard",
                       now.keys.empty() ? std::string() : i18n::trp("files.settings.keyboard-changed", static_cast<long>(now.keys.size())),
                       kKeyboardPane, "files.settings.keyboard-words"),
                  {.label = i18n::tr("files.settings.file"),
                   .detail = tildePath(m_host.file.string()),
                   .control = [this](float s, float) { return ghostButton(i18n::tr("files.settings.open-file"), s, m_host.openFile); }}}});
  out.push_back(sidebarGroup());
  std::ranges::move(keyboardGroups(), std::back_inserter(out));
  return out;
}

SettingsWindow::Group SettingsWindow::sidebarGroup() {
  Group group{.pane = kSidebarPane, .title = "", .rows = {}};
  for (const SidebarRow& row : sidebarRows()) {
    group.rows.push_back({.label = row.label,
                          .control = PrefsInspector::toggle(!m_host.settings().hidden.contains(row.id), [this, id = row.id](bool on) {
                            change([&](FilesSettings& x) {
                              if (on) {
                                x.hidden.erase(id);
                              } else {
                                x.hidden.insert(id);
                              }
                            });
                          })});
  }
  return group;
}

std::vector<SettingsWindow::Group> SettingsWindow::keyboardGroups() {
  const FilesSettings& now = m_host.settings();
  const CommandTable& table = *m_host.commands;
  std::vector<std::string> order;
  for (const AppCommand& command : table.commands()) {
    if (m_host.changeable(command.id) && std::ranges::find(order, command.group) == order.end()) {
      order.push_back(command.group);
    }
  }
  std::vector<Group> out;
  for (const std::string& group : order) {
    Group page{.pane = kKeyboardPane, .title = table.groupTitle(group), .rows = {}};
    for (const AppCommand& command : table.commands()) {
      if (command.group != group || !m_host.changeable(command.id)) {
        continue;
      }
      const std::string id = command.id;
      std::string prompt;
      if (const auto* recording = std::get_if<Recording>(&m_capture); recording != nullptr && recording->command == id) {
        prompt = i18n::tr("files.settings.type-key");
      } else if (const auto* replacing = std::get_if<Replacing>(&m_capture); replacing != nullptr && replacing->command == id) {
        const AppCommand* other = table.find(replacing->other);
        prompt = i18n::tr("files.settings.key-used", "command", other != nullptr ? other->label : replacing->other);
      }
      const bool active = !prompt.empty();
      const auto chord = command.shortcut;
      const bool changed = now.keys.contains(id);
      if (!active && !chord) {
        prompt = i18n::tr("files.settings.no-key");
      }
      page.rows.push_back(
          {.label = command.label,
           .control = [this, id, chord, prompt, active, changed](float s, float w) -> std::unique_ptr<Node> {
             auto box = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
             if (changed && !active) {
               box->addChild(ghostButton(i18n::tr("files.settings.reset-key"), s, [this, id] {
                 m_capture = Idle{};
                 change([&](FilesSettings& x) { x.keys.erase(id); });
               }));
             }
             if (prompt.empty()) {
               box->addChild(keycaps(*chord, s));
             } else {
               auto words = text(prompt, Tokens::typeBody.size * s, active ? ColorRole::AccentText : ColorRole::Label2);
               words->setMaxWidth(w * 0.6F);
               box->addChild(std::move(words));
             }
             return box;
           },
           .onClick = [this, id] {
             kLog.debug("record {}", id);
             setCapture(Recording{id});
           },
           .keywords = chord ? keyChordDisplayLabel(*chord) : std::string()});
    }
    out.push_back(std::move(page));
  }
  return out;
}

// The Files window as these settings make it, with made-up files.
std::unique_ptr<Node> SettingsWindow::preview(Renderer& renderer, float s, float width, float height) const {
  const FilesSettings& now = m_host.settings();
  const FileBrowserViewState view = m_host.newView();
  const float body = Style::fontSizeBody * s;
  const float radius = Style::scaledRadius(Tokens::radiusR16, s);
  const float sideWidth = std::min(168.0F * s, width * 0.36F);
  const float inner = std::max(0.0F, width - sideWidth);
  auto card = ui::row({.align = FlexAlign::Stretch, .fill = colorSpecFromRole(ColorRole::View), .radius = radius, .clipChildren = true,
                       .width = width, .height = height});
  card->setClipRadii(Radii{radius, radius, radius, radius});

  auto side = ui::column({.align = FlexAlign::Stretch, .padding = Tokens::spaceP8 * s, .fill = colorSpecFromRole(ColorRole::Fill1),
                          .clipChildren = true, .width = sideWidth, .height = height});
  for (const SidebarRow& row : sidebarRows()) {
    if (now.hidden.contains(row.id)) {
      continue;
    }
    auto line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .paddingH = Tokens::spaceP8 * s,
                         .radius = Style::scaledRadius(Tokens::radiusR8, s), .minHeight = Tokens::sizeControlS * s,
                         .maxHeight = Tokens::sizeControlS * s});
    if (row.id == "documents") {
      line->setFill(colorSpecFromRole(ColorRole::Fill2));
    }
    if (row.art.empty()) {
      line->addChild(ui::glyph({.glyph = "tag", .glyphSize = Tokens::sizeSymbol * s, .color = colorSpecFromRole(ColorRole::AccentText)}));
    } else {
      line->addChild(std::make_unique<PlaceIcon>(row.art, Tokens::sizeSymbol * s));
    }
    line->addChild(text(row.label, body, ColorRole::Label1));
    side->addChild(std::move(line));
  }
  card->addChild(std::move(side));

  auto main = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s, .padding = Tokens::spaceP12 * s, .clipChildren = true,
                          .width = inner, .height = height});
  const std::string home = fs::path(g_get_home_dir()).filename().string();
  const std::string documents = "Documents";
  std::vector<std::string> parts;
  if (now.fullPath) {
    parts = {"/", "home"};
  }
  parts.push_back(home);
  parts.push_back(documents);
  auto path = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s, .paddingH = Tokens::spaceP12 * s,
                       .fill = colorSpecFromRole(ColorRole::Fill1), .radius = Style::scaledRadius(Tokens::radiusR8, s),
                       .minHeight = Tokens::sizeControlM * s, .maxHeight = Tokens::sizeControlM * s, .clipChildren = true});
  for (std::size_t i = 0; i < parts.size(); ++i) {
    const bool last = i + 1 == parts.size();
    if (i > 0) {
      path->addChild(ui::glyph({.glyph = "chevron-right", .glyphSize = Tokens::sizeSymbolInline * s, .color = colorSpecFromRole(ColorRole::Label3)}));
    }
    path->addChild(text(parts[i], body, last ? ColorRole::Label1 : ColorRole::Label2, last ? FontWeight::SemiBold : FontWeight::Medium));
  }
  main->addChild(std::move(path));
  if (now.tabBar == FilesSettings::TabBar::Always) {
    auto strip = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
    auto tab = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .paddingH = Tokens::spaceP12 * s,
                        .fill = colorSpecFromRole(ColorRole::Fill1), .radius = Style::scaledRadius(Tokens::radiusR8, s),
                        .minHeight = Tokens::sizeControlS * s, .maxHeight = Tokens::sizeControlS * s, .flexGrow = 1.0F});
    tab->addChild(text(documents, Tokens::typeFootnote.size * s, ColorRole::Label2));
    strip->addChild(std::move(tab));
    strip->addChild(ui::glyph({.glyph = "plus", .glyphSize = Tokens::sizeSymbolInline * s, .color = colorSpecFromRole(ColorRole::Label2)}));
    main->addChild(std::move(strip));
  }

  struct Item {
    const char* name;
    bool folder;
    const char* type;
  };
  // In name order; Folders First moves the folders up.
  std::vector<Item> items{{".notes-draft", false, "text/plain"},
                          {"Budget.ods", false, "application/vnd.oasis.opendocument.spreadsheet"},
                          {"Holiday photos", true, "inode/directory"},
                          {"Lease.pdf", false, "application/pdf"},
                          {"Projects", true, "inode/directory"},
                          {"To do.txt", false, "text/plain"}};
  if (!view.showHidden) {
    items.erase(items.begin());
  }
  if (now.foldersFirst) {
    std::ranges::stable_partition(items, &Item::folder);
  }
  const bool icons = view.view == 0 || view.view == 3;
  const float iconSize = (icons ? Tokens::spaceP48 : Tokens::spaceP20) * s;
  const float cell = 112.0F * s;
  const std::size_t perRow = icons ? std::max<std::size_t>(1, static_cast<std::size_t>((inner - 2.0F * Tokens::spaceP12 * s) / cell)) : 1;
  Flex* line = nullptr;
  for (std::size_t i = 0; i < items.size(); ++i) {
    std::string name = items[i].name;
    if (!view.extensions && !items[i].folder && name.front() != '.') {
      name.resize(name.rfind('.'));
    }
    auto icon = std::make_unique<FileIcon>(iconSize);
    FileInfo info;
    info.name = items[i].name;
    info.isDir = items[i].folder;
    info.contentType = items[i].type;
    icon->bind(renderer, info, fs::path("/") / items[i].name, nullptr);
    if (i % perRow == 0) {
      auto row = ui::row({.align = icons ? FlexAlign::Start : FlexAlign::Center, .gap = icons ? 0.0F : Tokens::spaceP12 * s,
                          .paddingH = icons ? 0.0F : Tokens::spaceP8 * s});
      line = row.get();
      main->addChild(std::move(row));
    }
    if (icons) {
      auto box = ui::column({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .width = cell});
      box->setPadding(Tokens::spaceP12 * s, Tokens::spaceP4 * s);
      box->addChild(std::move(icon));
      box->addChild(text(name, Tokens::typeFootnote.size * s, ColorRole::Label1));
      line->addChild(std::move(box));
    } else {
      line->setMinHeight(Tokens::sizeControlM * s);
      line->addChild(std::move(icon));
      line->addChild(text(name, body, ColorRole::Label1));
    }
  }
  card->addChild(std::move(main));
  return card;
}
