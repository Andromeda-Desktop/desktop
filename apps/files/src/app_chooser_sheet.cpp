#include "app_chooser_sheet.h"

#include "core/files/file_info.h"
#include "design_tokens.h"
#include "file_icon_node.h"
#include "i18n/i18n.h"
#include "open_with_menu.h"
#include "render/core/renderer.h"
#include "ui/app_icon.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/checkbox.h"
#include "ui/controls/flex.h"
#include "ui/controls/image.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/select.h"
#include "ui/controls/toggle.h"
#include "ui/files/file_format.h"
#include "ui/files/type_ahead.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "system/default_apps.h"
#include "tokens/dialog.h"
#include "tokens/field.h"
#include "tokens/list.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <gio/gdesktopappinfo.h>
#include <gio/gio.h>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace fs = std::filesystem;

namespace {
  constexpr float kSheetMaxHeight = 640.0F; // spec §11: the sheet grows with its lists up to this
  constexpr std::size_t kMinOtherRows = 1;  // the Other apps card takes the slack, but keeps one row in view
  constexpr float kNoteHeight = 64.0F;      // the "no app" note card: two text lines and its padding

  std::string genericNameOf(GAppInfo* info) {
    if (G_IS_DESKTOP_APP_INFO(info)) {
      if (const char* generic = g_desktop_app_info_get_generic_name(G_DESKTOP_APP_INFO(info)); generic != nullptr) {
        return generic;
      }
    }
    const char* comment = g_app_info_get_description(info);
    return comment != nullptr ? comment : "";
  }

  AppChooserSheet::App appFor(GAppInfo* info) {
    return {.id = open_with::withoutDesktop(g_app_info_get_id(info) != nullptr ? g_app_info_get_id(info) : ""),
            .name = g_app_info_get_display_name(info) != nullptr ? g_app_info_get_display_name(info) : "",
            .genericName = genericNameOf(info),
            .icon = appInfoIconFile(info)};
  }

  std::optional<AppChooserSheet::App> appById(const std::string& id) {
    GDesktopAppInfo* info = g_desktop_app_info_new((id + ".desktop").c_str());
    if (info == nullptr) {
      return std::nullopt;
    }
    AppChooserSheet::App app = appFor(G_APP_INFO(info));
    g_object_unref(info);
    return app;
  }

  void dedupeByName(std::vector<AppChooserSheet::App>& apps) {
    std::vector<std::string> seen;
    std::erase_if(apps, [&](const AppChooserSheet::App& a) {
      const std::string key = TypeAhead::fold(a.name);
      if (std::ranges::contains(seen, key)) {
        return true;
      }
      seen.push_back(key);
      return false;
    });
  }

  std::unique_ptr<Node> appIconNode(const std::string& icon, float size, float scale) {
    if (!icon.empty()) {
      return std::make_unique<AppIconNode>(icon, size);
    }
    // No art in hicolor or pixmaps: a neutral app tile.
    auto tile = ui::column({.align = FlexAlign::Center, .justify = FlexJustify::Center,
                            .fill = colorSpecFromRole(ColorRole::Fill2),
                            .radius = Style::scaledRadius(Tokens::radiusR8, scale), .width = size, .height = size});
    tile->addChild(ui::glyph({.glyph = std::string("app-window"), .glyphSize = size / 2.0F,
                              .color = colorSpecFromRole(ColorRole::Label2)}));
    return tile;
  }
} // namespace

std::vector<AppChooserSheet::App> AppChooserSheet::allApps() {
  std::vector<App> out;
  GList* list = g_app_info_get_all();
  for (GList* l = list; l != nullptr; l = l->next) {
    auto* info = G_APP_INFO(l->data);
    if (g_app_info_should_show(info)) {
      out.push_back(appFor(info));
    }
  }
  g_list_free_full(list, g_object_unref);
  std::ranges::sort(out, [](const App& a, const App& b) { return TypeAhead::fold(a.name) < TypeAhead::fold(b.name); });
  dedupeByName(out);
  return out;
}

AppChooserSheet::AppChooserSheet(AppChooserPortal::ChooseRequest request,
                                 std::function<void(std::uint32_t, const std::string&)> answer,
                                 std::function<void()> rebuild, std::function<void(Input&)> focus)
    : m_request(std::move(request)), m_answer(std::move(answer)), m_rebuild(std::move(rebuild)),
      m_focus(std::move(focus)) {
  if (const auto app = open_with::defaultApp(m_request.contentType)) {
    m_default = app->id;
    m_defaultName = app->name;
    m_defaultIcon = app->iconFile;
  }
  if (!m_request.contentType.empty() || !m_request.filename.empty()) {
    FileInfo info;
    info.name = m_request.filename;
    info.contentType = m_request.contentType;
    m_fileName = m_request.filename;
    m_fileDetail = m_request.contentType.empty() ? std::string() : fileKindLabel(info);
    m_file = std::move(info);
  }
  reloadHandlers();
  m_all = allApps();
  m_selected = !m_request.lastChoice.empty()      ? open_with::withoutDesktop(m_request.lastChoice)
      : !m_default.empty()                         ? m_default
      : !m_handlers.empty()                        ? m_handlers.front().id
                                                   : std::string();
}

void AppChooserSheet::setFile(const std::vector<fs::path>& paths, ThumbnailService* thumbnails) {
  if (paths.empty()) {
    return;
  }
  m_thumbnails = thumbnails;
  m_filePath = paths.front();
  const std::optional<FileInfo> first = statFile(paths.front());
  if (!first) {
    return;
  }
  m_file = first;
  if (paths.size() == 1) {
    m_fileName = first->displayName();
    m_fileDetail = fileKindLabel(*first) + " · " + formatFileSize(first->size);
    return;
  }
  std::uint64_t total = 0;
  for (const fs::path& path : paths) {
    if (const auto info = statFile(path); info && !info->isDir) {
      total += info->size;
    }
  }
  m_fileName = i18n::tr("files.details.items", "count", paths.size());
  m_fileDetail = formatFileSize(total);
}

void AppChooserSheet::reloadHandlers() {
  m_handlers.clear();
  for (const std::string& id : m_request.choices) {
    if (auto app = appById(open_with::withoutDesktop(id))) {
      m_handlers.push_back(std::move(*app));
    }
  }
  // No list from the caller: the apps that can open this type.
  if (m_handlers.empty()) {
    for (const default_apps::Handler& handler : default_apps::handlersFor(m_request.contentType)) {
      const std::string id = open_with::withoutDesktop(handler.id);
      m_handlers.push_back({.id = id, .name = handler.name, .genericName = handler.genericName, .icon = appIconFile(id)});
    }
  }
  // The default first; one row per app name (Chrome ships two desktop files for one app).
  std::ranges::stable_partition(m_handlers, [this](const App& a) { return a.id == m_default; });
  dedupeByName(m_handlers);
}

void AppChooserSheet::updateChoices(const std::vector<std::string>& choices) {
  m_request.choices = choices;
  reloadHandlers();
  if (m_rebuild) {
    m_rebuild();
  }
}

void AppChooserSheet::select(const std::string& id) {
  m_selected = id;
  m_rebuild();
}

void AppChooserSheet::moveSelection(int step) {
  if (m_order.empty()) {
    return;
  }
  const auto at = std::ranges::find(m_order, m_selected);
  std::size_t next = 0;
  if (at == m_order.end()) {
    next = step > 0 ? 0 : m_order.size() - 1;
  } else {
    const auto index = static_cast<std::ptrdiff_t>(at - m_order.begin());
    next = static_cast<std::size_t>(std::clamp<std::ptrdiff_t>(index + step, 0, static_cast<std::ptrdiff_t>(m_order.size()) - 1));
  }
  m_selected = m_order[next];
  m_revealSelected = true;
  if (m_rebuild) {
    m_rebuild();
  }
}

std::string AppChooserSheet::selectedName() const {
  for (const auto* list : {&m_handlers, &m_all}) {
    if (const auto it = std::ranges::find(*list, m_selected, &App::id); it != list->end()) {
      return it->name;
    }
  }
  return m_selected;
}

void AppChooserSheet::cancel() {
  if (!m_answered) {
    m_answered = true;
    m_answer(1, {});
  }
}

void AppChooserSheet::open() {
  if (m_answered || m_selected.empty()) {
    return;
  }
  if (m_alwaysUse && !m_request.contentType.empty()) {
    default_apps::setDefaultFor(m_request.contentType, m_selected + ".desktop");
  }
  m_answered = true;
  m_answer(0, m_selected);
}

std::unique_ptr<Node> AppChooserSheet::build(float s) {
  const float pad = Tokens::componentDialogPadding * s;
  const float gap = Tokens::spaceP12 * s;
  const float hairline = std::max(1.0F, 0.5F * s);
  const float cardRadius = Style::scaledRadius(Tokens::radiusR12, s);
  const float rowRadius = Style::scaledRadius(Tokens::radiusR8, s);
  const float cardPad = Tokens::componentListCardPadding * s;
  const float twoLine = Tokens::sizeRowTwo * s;
  const float compact = Tokens::sizeRowTwoCompact * s;
  const ColorSpec selectedFill = selectionTint();

  const std::string needle = TypeAhead::fold(m_search);
  const auto shown = [&](const App& app) {
    return needle.empty() || TypeAhead::fold(app.name).find(needle) != std::string::npos ||
        TypeAhead::fold(app.genericName).find(needle) != std::string::npos;
  };
  std::vector<const App*> handlers;
  for (const App& app : m_handlers) {
    if (shown(app)) {
      handlers.push_back(&app);
    }
  }
  std::vector<const App*> others;
  for (const App& app : m_all) {
    if (others.size() >= kAllAppsShown) {
      break;
    }
    if (shown(app) && !std::ranges::contains(m_handlers, app.id, &App::id)) {
      others.push_back(&app);
    }
  }
  m_order.clear();
  for (const App* app : handlers) {
    m_order.push_back(app->id);
  }
  for (const App* app : others) {
    m_order.push_back(app->id);
  }

  const bool hasType = !m_request.contentType.empty();
  const bool note = hasType && m_handlers.empty();
  const std::string kind = hasType ? open_with::kindNoun(m_request.contentType) : std::string();

  // Heights: the sheet hugs its content up to the spec's maximum; what the lists do not fit scrolls.
  const float sectionHeader = (Tokens::sizeSymbol + Tokens::componentListHeaderGap) * s;
  const float forWanted = handlers.empty()
      ? 0.0F
      : static_cast<float>(handlers.size()) * twoLine + static_cast<float>(handlers.size() - 1) * hairline;
  const float othersWanted = static_cast<float>(others.size()) * compact;
  std::size_t blocks = 4; // header, search, always-use row, buttons
  blocks += m_file.has_value() ? 1 : 0;
  blocks += note ? 1 : 0;
  blocks += handlers.empty() ? 0 : 1;
  blocks += others.empty() ? 0 : 1;
  float fixed = 2.0F * pad + Tokens::componentDialogHeader * s + Tokens::sizeRowTwo * s + Tokens::componentFieldHeight * s +
      Tokens::sizeControlL * s + static_cast<float>(blocks - 1) * gap;
  fixed += m_file.has_value() ? Tokens::sizeRowTwo * s : 0.0F;
  fixed += note ? kNoteHeight * s : 0.0F;
  fixed += (handlers.empty() ? 0.0F : sectionHeader) + (others.empty() ? 0.0F : sectionHeader);
  fixed += (handlers.empty() ? 0.0F : 2.0F * cardPad) + (others.empty() ? 0.0F : 2.0F * cardPad);
  const float budget = std::max(0.0F, kSheetMaxHeight * s - fixed);
  const float othersFloor = std::min(othersWanted, static_cast<float>(kMinOtherRows) * compact);
  const float forHeight = std::min(forWanted, std::max(budget - othersFloor, twoLine));
  const float othersHeight = std::min(othersWanted, std::max(budget - forHeight, compact));

  const auto frame = [&] {
    return ui::column({.align = FlexAlign::Stretch, .padding = cardPad, .fill = colorSpecFromRole(ColorRole::GlassCard),
                       .radius = cardRadius, .border = colorSpecFromRole(ColorRole::GlassCardEdge),
                       .borderWidth = hairline, .fillWidth = true});
  };
  const auto sectionLabel = [&](const std::string& text) {
    auto row = ui::row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP16 * s});
    row->addChild(ui::label({.text = text, .fontSize = Style::fontSizeCaption * s, .fontWeight = FontWeight::SemiBold,
                             .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1, .ellipsize = TextEllipsize::End,
                             .flexGrow = 1.0F}));
    return row;
  };
  const auto chip = [&](const std::string& text, ColorRole role) {
    auto box = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .paddingH = Tokens::spaceP8 * s,
                        .fill = colorSpecFromRole(ColorRole::Fill1), .radius = Tokens::sizeControlS * s / 2.0F,
                        .height = Tokens::sizeControlS * s});
    box->addChild(ui::label({.text = text, .fontSize = Style::fontSizeCaption * s, .fontWeight = FontWeight::Medium,
                             .color = colorSpecFromRole(role), .maxLines = 1}));
    return box;
  };

  Node* selectedRow = nullptr;
  ScrollView* selectedScroll = nullptr;
  const auto clicked = [this](const std::string& id) {
    const auto now = std::chrono::steady_clock::now();
    // A second click on the same row within the double-click time opens it.
    const bool twice = m_selected == id && now - m_lastClick < kDoubleClick;
    m_lastClick = now;
    if (twice) {
      open();
      return;
    }
    m_selected = id;
    if (m_rebuild) {
      m_rebuild();
    }
  };
  const auto appRow = [&](const App& app, bool detailed) {
    const bool selected = app.id == m_selected;
    const float iconSize = detailed ? Tokens::componentListAppIcon * s : Tokens::sizeControlS * s;
    auto row = ui::row({.align = FlexAlign::Center, .gap = gap, .paddingH = Tokens::componentListRowInset * s,
                        .fill = selected ? selectedFill : ColorSpec{}, .radius = rowRadius,
                        .height = detailed ? twoLine : compact,
                        .onClick = [clicked, id = app.id] { clicked(id); },
                        .hoverFill = selected ? selectedFill : colorSpecFromRole(ColorRole::Fill1)});
    row->addChild(appIconNode(app.icon, iconSize, s));
    auto text = ui::column({.align = FlexAlign::Stretch, .flexGrow = 1.0F});
    text->addChild(ui::label({.text = app.name, .fontSize = Style::fontSizeBody * s, .fontWeight = FontWeight::Medium,
                              .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1,
                              .ellipsize = TextEllipsize::End}));
    if (!app.genericName.empty()) {
      text->addChild(ui::label({.text = app.genericName, .fontSize = Style::fontSizeCaption * s,
                                .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1,
                                .ellipsize = TextEllipsize::End}));
    }
    row->addChild(std::move(text));
    if (detailed) {
      if (app.id == m_default) {
        row->addChild(chip(i18n::tr("files.chooser.default"), ColorRole::AccentText));
      } else if (open_with::withoutDesktop(m_request.lastChoice) == app.id) {
        row->addChild(chip(i18n::tr("files.chooser.last-used"), ColorRole::Label2));
      }
    }
    if (selected) {
      selectedRow = row.get();
    }
    return row;
  };
  const auto listCard = [&](std::vector<std::unique_ptr<Node>> rows, ScrollViewState* state, float height, bool grow) {
    ScrollView* scroll = nullptr;
    auto view = ui::scrollView({.out = &scroll, .state = state, .viewportPaddingH = 0.0F, .viewportPaddingV = 0.0F,
                                .fillWidth = true, .height = height, .flexGrow = grow ? 1.0F : 0.0F});
    auto list = ui::column({.align = FlexAlign::Stretch, .fillWidth = true});
    for (auto& row : rows) {
      list->addChild(std::move(row));
    }
    view->content()->addChild(std::move(list));
    auto card = frame();
    if (grow) {
      card->setFlexGrow(1.0F);
    }
    card->addChild(std::move(view));
    return std::pair{std::move(card), scroll};
  };

  auto box = ui::column({.align = FlexAlign::Stretch, .gap = gap, .padding = pad,
                         .width = Tokens::componentDialogWidth * s, .flexGrow = 1.0F});

  // Header: the title at the 12 inset, the close circle (Esc does the same).
  auto header = ui::row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP4 * s,
                         .height = Tokens::componentDialogHeader * s});
  auto title = ui::row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP8 * s, .flexGrow = 1.0F});
  title->addChild(ui::label({.text = i18n::tr("files.chooser.title"), .fontSize = Tokens::typeTitle3.size * s,
                             .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(ColorRole::Label1),
                             .maxLines = 1}));
  header->addChild(std::move(title));
  Button::ButtonPalette closePalette = Button::defaultPalette(ButtonVariant::Default);
  closePalette.borderWidth = 0.0F;
  closePalette.normal.bg = colorSpecFromRole(ColorRole::Fill1);
  closePalette.hover.bg = colorSpecFromRole(ColorRole::Fill2);
  closePalette.pressed.bg = colorSpecFromRole(ColorRole::Fill2);
  header->addChild(ui::button({.glyph = std::string("x"), .glyphSize = Tokens::sizeSymbol * s,
                               .variant = ButtonVariant::Default, .customPalette = closePalette,
                               .tooltip = i18n::tr("files.chooser.close"), .radius = Tokens::sizeControlM * s / 2.0F,
                               .width = Tokens::sizeControlM * s, .height = Tokens::sizeControlM * s,
                               .onClick = [this] { cancel(); }}));
  box->addChild(std::move(header));

  // File card: what is opened, and what opens it today.
  if (m_file) {
    auto card = ui::row({.align = FlexAlign::Center, .gap = gap, .paddingH = Tokens::componentListRowInset * s,
                         .fill = colorSpecFromRole(ColorRole::GlassCard), .radius = cardRadius,
                         .border = colorSpecFromRole(ColorRole::GlassCardEdge), .borderWidth = hairline,
                         .height = twoLine});
    card->addChild(std::make_unique<FileIconNode>(*m_file, m_filePath, m_thumbnails, Tokens::componentListAppIcon * s));
    auto text = ui::column({.align = FlexAlign::Stretch, .flexGrow = 1.0F});
    text->addChild(ui::label({.text = m_fileName, .fontSize = Style::fontSizeBody * s, .fontWeight = FontWeight::Medium,
                              .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1,
                              .ellipsize = TextEllipsize::Middle}));
    if (!m_fileDetail.empty()) {
      text->addChild(ui::label({.text = m_fileDetail, .fontSize = Style::fontSizeCaption * s,
                                .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1,
                                .ellipsize = TextEllipsize::End}));
    }
    card->addChild(std::move(text));
    if (hasType) {
      auto now = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s});
      if (m_default.empty()) {
        now->addChild(ui::label({.text = i18n::tr("files.chooser.no-default"), .fontSize = Style::fontSizeCaption * s,
                                 .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1}));
      } else {
        now->addChild(ui::label({.text = i18n::tr("files.chooser.opens-with"), .fontSize = Style::fontSizeCaption * s,
                                 .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1}));
        if (!m_defaultIcon.empty()) {
          now->addChild(std::make_unique<AppIconNode>(m_defaultIcon, Tokens::sizeSymbol * s));
        }
        now->addChild(ui::label({.text = m_defaultName, .fontSize = Style::fontSizeCaption * s,
                                 .fontWeight = FontWeight::Medium, .color = colorSpecFromRole(ColorRole::Label1),
                                 .maxLines = 1, .ellipsize = TextEllipsize::End}));
      }
      card->addChild(std::move(now));
    }
    box->addChild(std::move(card));
  }

  // Search: a rectangle field, not a capsule; it filters both lists.
  auto search = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s,
                         .paddingH = Tokens::componentFieldSymbolInset * s, .fill = colorSpecFromRole(ColorRole::Fill1),
                         .radius = Style::scaledRadius(Tokens::radiusR8, s), .border = colorSpecFromRole(ColorRole::Separator),
                         .borderWidth = hairline, .height = Tokens::componentFieldHeight * s});
  search->addChild(ui::glyph({.glyph = std::string("search"), .glyphSize = Tokens::sizeSymbol * s,
                              .color = colorSpecFromRole(ColorRole::Label2)}));
  search->addChild(ui::input({
      .value = m_search,
      .placeholder = i18n::tr("files.chooser.search"),
      .fontSize = Style::fontSizeBody * s,
      .controlHeight = Tokens::componentFieldHeight * s,
      .horizontalPadding = 0.0F,
      .frameVisible = false,
      .flexGrow = 1.0F,
      .onChange =
          [this](const std::string& text) {
            m_search = text;
            m_handlersScroll.offset = 0.0F;
            m_othersScroll.offset = 0.0F;
            if (m_rebuild) {
              m_rebuild();
            }
          },
      .onSubmit = [this](const std::string&) { open(); },
      .onKeyEvent =
          [this](std::uint32_t sym, std::uint32_t modifiers) {
            if (modifiers != 0 || (sym != XKB_KEY_Up && sym != XKB_KEY_Down)) {
              return false;
            }
            moveSelection(sym == XKB_KEY_Up ? -1 : 1);
            return true;
          },
      .configure =
          [this](Input& input) {
            if (m_focus) {
              m_focus(input);
              input.selectRange(m_search.size(), m_search.size());
            }
          },
  }));
  box->addChild(std::move(search));

  if (note) {
    auto card = ui::row({.align = FlexAlign::Start, .gap = gap, .paddingV = Tokens::spaceP12 * s,
                         .paddingH = Tokens::spaceP16 * s, .fill = colorSpecFromRole(ColorRole::GlassCard),
                         .radius = cardRadius, .border = colorSpecFromRole(ColorRole::GlassCardEdge),
                         .borderWidth = hairline, .fillWidth = true});
    card->addChild(ui::glyph({.glyph = std::string("info-circle"), .glyphSize = Tokens::sizeSymbol * s,
                              .color = colorSpecFromRole(ColorRole::Label2)}));
    auto text = ui::column({.align = FlexAlign::Stretch, .flexGrow = 1.0F});
    text->addChild(ui::label({.text = i18n::tr("files.chooser.no-handler", "kind", kind),
                              .fontSize = Style::fontSizeBody * s, .fontWeight = FontWeight::Medium,
                              .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 2}));
    text->addChild(ui::label({.text = i18n::tr("files.chooser.no-handler-hint"), .fontSize = Style::fontSizeCaption * s,
                              .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 3}));
    card->addChild(std::move(text));
    box->addChild(std::move(card));
  }

  if (!handlers.empty()) {
    auto group = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::componentListHeaderGap * s});
    group->addChild(sectionLabel(hasType ? i18n::tr("files.chooser.for", "kind", kind)
                                         : i18n::tr("files.chooser.recommended")));
    std::vector<std::unique_ptr<Node>> rows;
    for (std::size_t i = 0; i < handlers.size(); ++i) {
      if (i > 0) {
        // The hairline starts under the app name and is hidden next to the selected row.
        const bool quiet = handlers[i]->id == m_selected || handlers[i - 1]->id == m_selected;
        auto line = ui::row({.align = FlexAlign::Stretch, .height = hairline});
        line->addChild(ui::column({.width = twoLine}));
        line->addChild(ui::column({.fill = quiet ? ColorSpec{} : colorSpecFromRole(ColorRole::Separator), .flexGrow = 1.0F}));
        rows.push_back(std::move(line));
      }
      rows.push_back(appRow(*handlers[i], true));
    }
    auto [card, scroll] = listCard(std::move(rows), &m_handlersScroll, forHeight, false);
    selectedScroll = selectedRow != nullptr ? scroll : nullptr;
    group->addChild(std::move(card));
    box->addChild(std::move(group));
  }
  if (!others.empty()) {
    auto group = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::componentListHeaderGap * s, .flexGrow = 1.0F});
    group->addChild(sectionLabel(i18n::tr(m_handlers.empty() ? "files.chooser.all-apps" : "files.chooser.other-apps")));
    std::vector<std::unique_ptr<Node>> rows;
    Node* const before = selectedRow;
    for (const App* app : others) {
      rows.push_back(appRow(*app, false));
    }
    auto [card, scroll] = listCard(std::move(rows), &m_othersScroll, othersHeight, true);
    selectedScroll = selectedRow != before ? scroll : selectedScroll;
    group->addChild(std::move(card));
    box->addChild(std::move(group));
  }
  if (handlers.empty() && others.empty() && !note) {
    box->addChild(ui::label({.text = i18n::tr("files.chooser.none"), .fontSize = Style::fontSizeBody * s,
                             .color = colorSpecFromRole(ColorRole::Label2)}));
  }
  if (m_revealSelected && selectedRow != nullptr && selectedScroll != nullptr) {
    selectedScroll->requestScrollIntoView(selectedRow);
  }
  m_revealSelected = false;

  // Always use: names the app and the scope one pick changes.
  if (hasType) {
    auto row = ui::row({.align = FlexAlign::Center, .gap = gap, .paddingV = Tokens::spaceP8 * s,
                        .paddingH = Tokens::componentListRowInset * s, .fill = colorSpecFromRole(ColorRole::GlassCard),
                        .radius = cardRadius, .border = colorSpecFromRole(ColorRole::GlassCardEdge),
                        .borderWidth = hairline, .minHeight = twoLine});
    auto text = ui::column({.align = FlexAlign::Stretch, .flexGrow = 1.0F});
    text->addChild(ui::label({.text = m_selected.empty() ? i18n::tr("files.chooser.always-use-pick")
                                                         : i18n::tr("files.chooser.always-use", "app", selectedName()),
                              .fontSize = Style::fontSizeBody * s, .fontWeight = FontWeight::Medium,
                              .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1,
                              .ellipsize = TextEllipsize::End}));
    text->addChild(ui::label({.text = open_with::scopeSummary(m_request.contentType,
                                                              m_selected.empty() ? std::string() : m_selected + ".desktop"),
                              .fontSize = Style::fontSizeCaption * s, .color = colorSpecFromRole(ColorRole::Label2),
                              .maxLines = 1, .ellipsize = TextEllipsize::End}));
    row->addChild(std::move(text));
    row->addChild(ui::toggle({.checked = m_alwaysUse, .scale = s, .onChange = [this](bool on) { m_alwaysUse = on; }}));
    box->addChild(std::move(row));
  }

  auto buttons = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .gap = Tokens::spaceP8 * s});
  Button::ButtonPalette plain = Button::defaultPalette(ButtonVariant::Default);
  plain.borderWidth = 0.0F;
  const float buttonHeight = Tokens::sizeControlL * s;
  buttons->addChild(ui::button({.text = i18n::tr("common.actions.cancel"), .fontSize = Style::fontSizeBody * s,
                                .variant = ButtonVariant::Default, .customPalette = plain,
                                .minWidth = Tokens::componentDialogButtonMinWidth * s, .paddingH = Tokens::spaceP16 * s,
                                .radius = buttonHeight / 2.0F, .height = buttonHeight, .onClick = [this] { cancel(); }}));
  buttons->addChild(ui::button({.text = i18n::tr("files.chooser.open"), .fontSize = Style::fontSizeBody * s,
                                .enabled = !m_selected.empty(), .variant = ButtonVariant::Primary,
                                .minWidth = Tokens::componentDialogButtonMinWidth * s, .paddingH = Tokens::spaceP16 * s,
                                .radius = buttonHeight / 2.0F, .height = buttonHeight, .onClick = [this] { open(); }}));
  box->addChild(std::move(buttons));
  return box;
}

AccessSheet::AccessSheet(AppChooserPortal::AccessRequest request,
                         std::function<void(std::uint32_t, const std::vector<AppChooserPortal::AccessChoice>&)> answer)
    : m_request(std::move(request)), m_answer(std::move(answer)) {}

std::unique_ptr<Node> AccessSheet::build(float s) {
  auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * s, .padding = Tokens::spaceP20 * s,
                         .flexGrow = 1.0F});
  if (const std::string icon = iconFileFor(m_request.icon); !icon.empty()) {
    box->addChild(std::make_unique<AppIconNode>(icon, Tokens::spaceP48 * s));
  }
  box->addChild(ui::label({.text = m_request.title, .fontSize = Tokens::typeTitle3.size * s,
                           .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(ColorRole::Label1),
                           .maxLines = 3}));
  if (!m_request.subtitle.empty()) {
    box->addChild(ui::label({.text = m_request.subtitle, .fontSize = Style::fontSizeBody * s,
                             .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 4}));
  }
  if (!m_request.body.empty()) {
    box->addChild(ui::label({.text = m_request.body, .fontSize = Style::fontSizeBody * s,
                             .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 8}));
  }
  for (std::size_t i = 0; i < m_request.choices.size(); ++i) {
    const auto& choice = m_request.choices[i];
    auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
    if (choice.options.empty()) {
      row->addChild(ui::checkbox({.checked = choice.value == "true", .onChange = [this, i](bool on) {
                                    m_request.choices[i].value = on ? "true" : "false";
                                  }}));
      row->addChild(ui::label({.text = choice.label, .fontSize = Style::fontSizeBody * s,
                               .color = colorSpecFromRole(ColorRole::Label1)}));
    } else {
      row->addChild(ui::label({.text = choice.label, .fontSize = Style::fontSizeBody * s,
                               .color = colorSpecFromRole(ColorRole::Label2)}));
      std::vector<std::string> names;
      std::size_t selected = 0;
      for (std::size_t k = 0; k < choice.options.size(); ++k) {
        names.push_back(choice.options[k].second);
        selected = choice.options[k].first == choice.value ? k : selected;
      }
      row->addChild(ui::select({.options = std::move(names), .selectedIndex = selected,
                                .fontSize = Style::fontSizeBody * s,
                                .onSelectionChanged = [this, i](std::size_t index, std::string_view) {
                                  if (index < m_request.choices[i].options.size()) {
                                    m_request.choices[i].value = m_request.choices[i].options[index].first;
                                  }
                                }}));
    }
    box->addChild(std::move(row));
  }
  box->addChild(ui::node({.flexGrow = 1.0F}));
  auto buttons = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .gap = Tokens::spaceP8 * s});
  const float btnH = Tokens::sizeControlM * s;
  buttons->addChild(ui::button({.text = m_request.denyLabel, .fontSize = Style::fontSizeBody * s,
                                .variant = ButtonVariant::Default, .paddingH = Tokens::spaceP16 * s, .radius = btnH / 2.0F,
                                .height = btnH, .onClick = [this] { answer(false); }}));
  buttons->addChild(ui::button({.text = m_request.grantLabel, .fontSize = Style::fontSizeBody * s,
                                .variant = ButtonVariant::Primary, .paddingH = Tokens::spaceP16 * s, .radius = btnH / 2.0F,
                                .height = btnH, .onClick = [this] { answer(true); }}));
  box->addChild(std::move(buttons));
  return box;
}

void AccessSheet::answer(bool grant) {
  if (!m_answered) {
    m_answered = true;
    m_answer(grant ? 0 : 1, grant ? m_request.choices : std::vector<AppChooserPortal::AccessChoice>{});
  }
}
