#include "desktop_icons/desktop_icons_settings.h"
#include "dock/dock_settings.h"
#include "shell/launcher/launcher_panel.h"
#include "shell/launcher/launcher_panel_detail.h"
#include "system/desktop_entry_launch.h"
#include "tokens/launcher.h"
#include "ui/builders.h"
#include "ui/controls/virtual_grid_view.h"
#include "ui/controls/virtual_list_view.h"

#include <xkbcommon/xkbcommon-keysyms.h>

namespace {

  constexpr std::string_view kDesktopAction = "desktop:";
  constexpr std::string_view kOpenFastGraphics = "open-fast-graphics";
  constexpr std::string_view kAlwaysFastGraphics = "always-fast-graphics";

  const DesktopEntry* entryFor(const LauncherResult& result) {
    if (result.desktopEntryPath.empty()) {
      return nullptr;
    }
    const auto& entries = desktopEntries();
    const auto it = std::ranges::find(entries, result.desktopEntryPath, &DesktopEntry::path);
    return it == entries.end() ? nullptr : &*it;
  }

} // namespace

using launcher_detail::kApplicationsProviderId;
using launcher_detail::kFavorite;
using launcher_detail::kForget;
using launcher_detail::kPastSearchProviderId;

std::vector<LauncherAction> LauncherPanel::actionsFor(std::size_t index) const {
  if (index >= m_results.size()) {
    return {};
  }
  const LauncherResult& result = m_results[index];
  std::vector<LauncherAction> out;
  const auto addForget = [&] {
    if (result.suggested) {
      out.push_back({.id = std::string(kForget), .title = i18n::tr("launcher.actions.forget"), .glyph = "eye-off"});
    }
  };
  if (const DesktopEntry* entry = entryFor(result); entry != nullptr) {
    out.push_back({.id = std::string(launcher_actions::kOpen), .title = i18n::tr("launcher.context-menu.open"),
                   .glyph = "app-window"});
    for (const DesktopAction& action : entry->actions) {
      out.push_back({.id = std::string(kDesktopAction) + action.id, .title = action.name, .glyph = "arrow-right"});
    }
    if (m_config != nullptr) {
      const auto& config = m_config->config();
      const bool pinned = shell::dock::pinned_apps::containsEntry(launcherSettings(config).pinned, *entry);
      out.push_back({.id = "pin", .title = i18n::tr(pinned ? "launcher.context-menu.unpin" : "launcher.context-menu.pin"),
                     .glyph = pinned ? "pinned-off" : "pin", .key = LauncherActionKey::Pin});
      if (!entry->id.empty()) {
        const bool docked = shell::dock::pinned_apps::containsEntry(dockSettings(config).pinned, *entry);
        out.push_back({.id = "pin-dock",
                       .title = i18n::tr(docked ? "launcher.context-menu.unpin-from-dock" : "launcher.context-menu.pin-to-dock"),
                       .glyph = docked ? "pinned-off" : "pin"});
      }
      if (m_addToDesktop && desktopIconsSettings(config).enabled) {
        out.push_back({.id = "add-to-desktop", .title = i18n::tr("launcher.context-menu.add-to-desktop"),
                       .glyph = "device-desktop"});
      }
    }
    const bool running = m_windowCounter && m_windowCounter(entry->path) > 0;
    const auto alwaysFast = desktop_entry_launch::startsOnFastGraphics(*entry);
    // An app that is already open stays on its card, so only the lasting choice shows then.
    if (alwaysFast == false && !running) {
      out.push_back({.id = std::string(kOpenFastGraphics), .title = i18n::tr("app-graphics.open-fast"), .glyph = "bolt"});
    }
    if (alwaysFast.has_value()) {
      out.push_back({.id = std::string(kAlwaysFastGraphics), .title = i18n::tr("app-graphics.always-fast"),
                     .glyph = "repeat", .checked = *alwaysFast});
    }
    if (m_quitApp && running) {
      out.push_back({.id = "quit", .title = i18n::tr("launcher.actions.quit"), .glyph = "x"});
      out.push_back({.id = "force-quit", .title = i18n::tr("launcher.actions.force-quit"), .glyph = "alert-triangle",
                     .danger = true, .askAgain = true});
    }
    addHabitActions(result, out);
    addForget();
    return out;
  }
  const auto provider =
      std::ranges::find(m_providers, std::string_view(result.providerId), [](const auto& p) { return p->id(); });
  if (provider != m_providers.end()) {
    out = (*provider)->actions(result);
    if (!m_browserMode) {
      std::erase_if(out, [](const LauncherAction& action) { return isHabit(action.id); }); // they ask in the sheet
    }
  } else if (result.providerId == kPastSearchProviderId) {
    out.push_back({.id = std::string(launcher_actions::kOpen), .title = i18n::tr("launcher.actions.search-again"),
                   .glyph = "search"});
  }
  if (out.empty()) {
    out.push_back({.id = std::string(launcher_actions::kOpen), .title = i18n::tr("launcher.pill.open"),
                   .glyph = "arrow-right"});
  }
  addHabitActions(result, out);
  addForget();
  return out;
}

LauncherActionOutcome LauncherPanel::runAppAction(const LauncherResult& result, std::string_view actionId) {
  const DesktopEntry* entry = entryFor(result);
  if (entry == nullptr) {
    return LauncherActionOutcome::Ignored;
  }
  if (actionId.starts_with(kDesktopAction)) {
    LauncherResult target = result;
    target.desktopActionId = std::string(actionId.substr(kDesktopAction.size()));
    target.id = LauncherAppRole::actionResultId(target.desktopEntryPath, target.desktopActionId);
    const auto provider =
        std::ranges::find(m_providers, std::string_view(target.providerId), [](const auto& p) { return p->id(); });
    if (provider == m_providers.end() || !(*provider)->activate(target)) {
      return LauncherActionOutcome::Ignored;
    }
    finishActivation(**provider, target.id, (*provider)->supportsAutoPaste(), true);
    return LauncherActionOutcome::Stay; // finishActivation closed the launcher
  }
  if (actionId == kOpenFastGraphics) {
    const auto provider = std::ranges::find(m_providers, kApplicationsProviderId, [](const auto& p) { return p->id(); });
    if (provider == m_providers.end()) {
      return LauncherActionOutcome::Ignored;
    }
    auto* app = dynamic_cast<LauncherAppRole*>(provider->get());
    if (app == nullptr) {
      return LauncherActionOutcome::Ignored;
    }
    app->launchEntry(*entry, nullptr, true);
    finishActivation(**provider, result.id, false, true);
    return LauncherActionOutcome::Stay; // finishActivation closed the launcher
  }
  if (actionId == kAlwaysFastGraphics) {
    const bool always = desktop_entry_launch::startsOnFastGraphics(*entry).value_or(false);
    desktop_entry_launch::setStartsOnFastGraphics(*entry, !always);
    return LauncherActionOutcome::Refresh;
  }
  if (actionId == "add-to-desktop" && m_addToDesktop) {
    m_addToDesktop(entry->path);
    return LauncherActionOutcome::Stay;
  }
  if ((actionId == "quit" || actionId == "force-quit") && m_quitApp) {
    m_quitApp(entry->path, actionId == "force-quit");
    PanelManager::instance().closePanel(false);
    return LauncherActionOutcome::Stay;
  }
  if (m_config == nullptr || (actionId != "pin" && actionId != "pin-dock")) {
    return LauncherActionOutcome::Ignored;
  }
  const bool dock = actionId == "pin-dock";
  std::vector<std::string> pinned =
      dock ? dockSettings(m_config->config()).pinned : launcherSettings(m_config->config()).pinned;
  const bool pin = !shell::dock::pinned_apps::containsEntry(pinned, *entry);
  const std::vector<std::string> path = dock ? std::vector<std::string>{"dock", "pinned"}
                                             : std::vector<std::string>{"shell", "launcher", "pinned"};
  if (!shell::dock::pinned_apps::setEntryPinned(pinned, *entry, pin) || !m_config->setOverride(path, std::move(pinned))) {
    return LauncherActionOutcome::Ignored;
  }
  return dock ? LauncherActionOutcome::Stay : LauncherActionOutcome::Refresh;
}

bool LauncherPanel::runAction(std::size_t index, std::string_view actionId) {
  if (index >= m_results.size()) {
    return false;
  }
  if (actionId == launcher_actions::kOpen) {
    activateAt(index);
    return true;
  }
  if (actionId == kForget) {
    return forgetSuggestion(LauncherResult(m_results[index]));
  }
  if (actionId == kFavorite) {
    return toggleFavorite(LauncherResult(m_results[index]));
  }
  if (m_browserMode && isHabit(actionId)) {
    openActionsPane(index); // Ctrl+Enter from the list or the grid's menu: the question needs the field
    return askHabit(actionId) || saveHabit(actionId);
  }
  const LauncherResult result = m_results[index]; // the action may rebuild the results
  LauncherActionOutcome outcome = LauncherActionOutcome::Ignored;
  const auto provider =
      std::ranges::find(m_providers, std::string_view(result.providerId), [](const auto& p) { return p->id(); });
  if (entryFor(result) != nullptr) {
    outcome = runAppAction(result, actionId);
  } else if (provider != m_providers.end()) {
    outcome = (*provider)->runAction(result, actionId);
  }
  launcher_detail::kLog.debug("launcher action {} on {} result: {}", actionId, result.providerId, static_cast<int>(outcome));
  switch (outcome) {
  case LauncherActionOutcome::Ignored:
    return false;
  case LauncherActionOutcome::Close:
    // Not finishActivation: only opening a result makes it rank higher.
    rememberSearch();
    PanelManager::instance().closePanel(false);
    break;
  case LauncherActionOutcome::Paste:
    finishActivation(**provider, result.id, true);
    break;
  case LauncherActionOutcome::Stay:
    break;
  case LauncherActionOutcome::Refresh:
    reapplyCurrentQuery();
    break;
  }
  return true;
}

bool LauncherPanel::runSecondAction(std::size_t index) {
  const auto actions = actionsFor(index);
  if (actions.size() < 2 || !actions[1].children.empty()) {
    return false;
  }
  return actions[1].askAgain && !confirmPick(index, actions[1].id) ? true : runAction(index, actions[1].id);
}

bool LauncherPanel::runActionKey(std::size_t index, LauncherActionKey key) {
  const auto actions = actionsFor(index);
  const LauncherAction* action = launcher_actions::findKey(actions, key);
  if (action == nullptr) {
    return false;
  }
  return action->askAgain && !confirmPick(index, action->id) ? true : runAction(index, action->id);
}

bool LauncherPanel::confirmPick(std::size_t index, std::string_view id) {
  if (index >= m_results.size()) {
    return false;
  }
  if (m_confirm.id() != id) {
    clearConfirm();
  }
  const bool asking = m_confirm.armed();
  if (m_confirm.pick(id)) {
    m_results[index].title = m_confirmTitle;
    return true;
  }
  if (!asking) {
    m_confirmTitle = m_results[index].title;
    m_results[index].title = i18n::tr("launcher.actions.confirm", "name", m_confirmTitle);
    rebuildLauncherSections();
    if (m_ui.grid != nullptr) {
      m_ui.grid->notifyDataChanged();
    }
    selectResult(index, false);
  }
  return false;
}

void LauncherPanel::clearConfirm() {
  if (!m_confirm.armed()) {
    return;
  }
  m_confirm.clear();
  if (m_selectedIndex < m_results.size()) {
    m_results[m_selectedIndex].title = m_confirmTitle;
  }
  if (m_ui.grid != nullptr) {
    m_ui.grid->notifyDataChanged();
  }
}

bool LauncherPanel::openActionsMenu(std::size_t index, float anchorX, float anchorY, bool fromKeyboard) {
  if (m_browserMode && !m_usingAppGrid) {
    openActionsPane(index);
    return m_actions.open;
  }
  const auto actions = actionsFor(index);
  if (actions.empty()) {
    return false;
  }
  const LauncherResult& result = m_results[index];
  // Entry ids index `ids`, the action each row runs.
  std::vector<std::string> ids;
  const auto row = [&ids](const LauncherAction& action) {
    ids.push_back(action.id);
    return ContextMenuControlEntry{
        .id = static_cast<std::int32_t>(ids.size()) - 1, .label = action.title, .glyph = action.glyph,
        .danger = action.danger
    };
  };
  std::vector<ContextMenuControlEntry> entries;
  for (std::size_t i = 0; i < actions.size(); ++i) {
    ContextMenuControlEntry entry = row(actions[i]);
    entry.checkmark = actions[i].checked;
    entry.toggleState = actions[i].checked ? 1 : -1;
    entry.shortcut = launcher_actions::keyText(actions, i);
    for (const LauncherAction& child : actions[i].children) {
      entry.children.push_back(row(child));
      entry.children.back().radio = child.checked;
      entry.children.back().toggleState = child.checked ? 1 : -1;
    }
    if (actions[i].askAgain) {
      // The second pick is a row of its own.
      LauncherAction again = actions[i];
      again.title = i18n::tr("launcher.actions.run-again", "name", actions[i].title);
      entry.children.push_back(row(again));
    }
    entry.hasSubmenu = !entry.children.empty();
    entries.push_back(std::move(entry));
  }
  return openMenu(
      std::move(entries), anchorX, anchorY,
      [this, ids = std::move(ids), id = result.id, provider = result.providerId](const ContextMenuControlEntry& entry) {
        if (entry.id < 0 || static_cast<std::size_t>(entry.id) >= ids.size()) {
          return;
        }
        // A late answer may have moved the row while the menu was open.
        const auto it = std::ranges::find_if(m_results, [&](const LauncherResult& r) {
          return r.id == id && r.providerId == provider;
        });
        if (it != m_results.end()) {
          (void)runAction(static_cast<std::size_t>(it - m_results.begin()), ids[static_cast<std::size_t>(entry.id)]);
        }
      },
      fromKeyboard,
      [actions](std::uint32_t sym, std::uint32_t modifiers) { return launcher_actions::rowForKey(actions, sym, modifiers); }
  );
}

std::unique_ptr<Flex> LauncherPanel::createSearchHint() {
  const float scale = contentScale();
  auto hint = ui::row(
      {.out = &m_ui.hint, .align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale, .visible = false,
       .participatesInLayout = false},
      ui::label({.out = &m_ui.hintText, .fontSize = Style::fontSizeCaption * scale,
                 .color = colorSpecFromRole(ColorRole::Label2)}),
      ui::row(
          {.align = FlexAlign::Center,
           .paddingH = Tokens::spaceP8 * scale,
           .fill = colorSpecFromRole(ColorRole::Fill1),
           .radius = Style::scaledRadius(Tokens::radiusR8, scale),
           .minHeight = Tokens::sizeControlS * scale},
          ui::label({.out = &m_ui.hintKey, .fontSize = Style::fontSizeCaption * scale,
                     .color = colorSpecFromRole(ColorRole::Label2)})
      )
  );
  auto area = std::make_unique<InputArea>();
  area->setParticipatesInLayout(false);
  area->setCursorShape(CursorShape::Pointer);
  area->setOnClick([this](const InputArea::PointerData&) {
    if (m_actions.open) {
      closeActionsPane();
    } else if (m_adjusting.has_value()) {
      endAdjusting(true);
    } else {
      openActionsPane(m_selectedIndex);
    }
  });
  hint->addChild(std::move(area));
  return hint;
}

void LauncherPanel::syncSearchHint() {
  if (m_ui.hint == nullptr) {
    return;
  }
  const bool show = m_actions.open || (!m_query.empty() && !m_results.empty());
  m_ui.hint->setVisible(show);
  m_ui.hint->setParticipatesInLayout(show);
  const bool adjusting = m_adjusting.has_value();
  m_ui.hintText->setText(i18n::tr(
      m_actions.open ? "launcher.pill.back-hint" : adjusting ? "launcher.pill.keep-hint" : "launcher.pill.actions-hint"
  ));
  m_ui.hintKey->setText(m_actions.open ? "Esc" : adjusting ? "↩" : "Ctrl K");
  static_cast<InputArea*>(m_ui.hint->children().back().get())->setFrameSize(m_ui.hint->width(), m_ui.hint->height());
}

std::unique_ptr<Flex> LauncherPanel::createActionsPane() {
  constexpr std::size_t kRows = 10;
  const float scale = contentScale();
  const float width = Tokens::componentLauncherActionsPane * scale;
  const float height = Tokens::componentLauncherActionRow * scale;
  auto pane = ui::column({.out = &m_ui.actionsPane, .align = FlexAlign::Stretch, .visible = false, .participatesInLayout = false});
  pane->setMinWidth(width);
  pane->setMaxWidth(width);
  m_ui.actionRows.assign(kRows, {});
  for (std::size_t i = 0; i < kRows; ++i) {
    auto& row = m_ui.actionRows[i];
    auto area = std::make_unique<InputArea>();
    area->setCursorShape(CursorShape::Pointer);
    area->setSize(width, height);
    area->setOnEnter([this, i](const InputArea::PointerData&) {
      if (m_actions.first + i < m_actions.shown.size()) {
        m_actions.current = m_actions.first + i;
        syncActionsPane();
      }
    });
    area->setOnClick([this, i](const InputArea::PointerData&) { runShownAction(m_actions.first + i); });
    auto content = ui::row({
        .out = &row.row,
        .align = FlexAlign::Center,
        .gap = Tokens::spaceP12 * scale,
        .paddingH = Tokens::spaceP12 * scale,
        .radius = Style::scaledRadius(Tokens::componentLauncherActionRadius, scale),
    });
    content->setFrameSize(width, height);
    content->addChild(ui::glyph({.out = &row.glyph, .glyphSize = Tokens::componentLauncherActionIcon * scale}));
    content->addChild(ui::label({
        .out = &row.title,
        .fontSize = Tokens::typeBody.size * scale,
        .maxLines = 1,
        .ellipsize = TextEllipsize::End,
        .flexGrow = 1.0F,
    }));
    content->addChild(ui::row(
        {.out = &row.keyBox,
         .align = FlexAlign::Center,
         .paddingH = Tokens::spaceP8 * scale,
         .radius = Style::scaledRadius(Tokens::radiusR8, scale),
         .minHeight = Tokens::sizeControlS * scale},
        ui::label({.out = &row.key, .fontSize = Style::fontSizeCaption * scale})
    ));
    content->addChild(ui::glyph({
        .out = &row.chevron, .glyph = Style::rtl() ? "chevron-left" : "chevron-right",
        .glyphSize = Tokens::sizeSymbolInline * scale
    }));
    area->addChild(std::move(content));
    row.area = area.get();
    pane->addChild(std::move(area));
  }
  return pane;
}

std::string LauncherPanel::emptyActionsText() const {
  switch (m_actions.asking) {
  case ActionsView::Asking::Nickname:
    return i18n::tr("launcher.actions.nickname-example");
  case ActionsView::Asking::Quicklink:
    return i18n::tr("launcher.quicklinks.name-example");
  case ActionsView::Asking::Snippet:
    return i18n::tr("launcher.snippets.name-example");
  case ActionsView::Asking::Key:
    return i18n::tr("launcher.actions.key-waiting");
  case ActionsView::Asking::Nothing:
    break;
  }
  return i18n::tr("launcher.actions.none");
}

void LauncherPanel::syncActionsPane() {
  if (m_ui.actionsPane == nullptr || !m_actions.open) {
    return;
  }
  const std::size_t rows = m_ui.actionRows.size();
  m_actions.first = std::min(m_actions.first, m_actions.current);
  if (m_actions.current >= m_actions.first + rows) {
    m_actions.first = m_actions.current + 1 - rows;
  }
  const bool nothing = m_actions.shown.empty();
  for (std::size_t i = 0; i < rows; ++i) {
    auto& row = m_ui.actionRows[i];
    const std::size_t index = m_actions.first + i;
    // An empty filter answer is one quiet line.
    const bool visible = index < m_actions.shown.size() || (nothing && i == 0);
    row.area->setVisible(visible);
    row.area->setParticipatesInLayout(visible);
    if (!visible) {
      continue;
    }
    const LauncherAction action = nothing ? LauncherAction{.title = emptyActionsText()} : m_actions.shown[index];
    const bool current = !nothing && index == m_actions.current;
    const bool asking = m_confirm.armed() && m_confirm.id() == action.id;
    // Keys follow the unfiltered list, so an action keeps its key while the user types.
    const auto place = std::ranges::find(m_actions.all, action.id, &LauncherAction::id);
    const std::string key = nothing || place == m_actions.all.end() || !m_actions.submenu.empty()
        ? std::string()
        : launcher_actions::keyText(m_actions.all, static_cast<std::size_t>(place - m_actions.all.begin()));
    const ColorSpec text = colorSpecFromRole(
        current ? ColorRole::OnAccent : nothing ? ColorRole::Label2 : action.danger ? ColorRole::Danger : ColorRole::Label1
    );
    const ColorSpec quiet = colorSpecFromRole(current ? ColorRole::OnAccent : ColorRole::Label2);
    row.row->setFill(current ? colorSpecFromRole(ColorRole::Accent) : clearColorSpec());
    if (!action.glyph.empty()) {
      row.glyph->setGlyph(action.glyph);
    }
    row.glyph->setVisible(!action.glyph.empty());
    row.glyph->setParticipatesInLayout(!action.glyph.empty());
    row.glyph->setColor(action.danger ? text : quiet);
    row.title->setText(asking ? i18n::tr("launcher.actions.confirm", "name", action.title) : action.title);
    row.title->setColor(text);
    row.key->setText(key);
    row.key->setColor(quiet);
    row.keyBox->setFill(current ? colorSpecFromRole(ColorRole::OnAccent, 0.16F) : colorSpecFromRole(ColorRole::Fill1));
    row.keyBox->setVisible(!key.empty());
    row.keyBox->setParticipatesInLayout(!key.empty());
    row.chevron->setColor(quiet);
    row.chevron->setGlyph(action.checked ? "check" : Style::rtl() ? "chevron-left" : "chevron-right");
    row.chevron->setVisible(action.checked || !action.children.empty());
    row.chevron->setParticipatesInLayout(action.checked || !action.children.empty());
    auto& accessible = row.area->accessibleState();
    accessible.role = AccessibleRole::ListItem;
    accessible.name = action.title;
    accessible.description = key;
    accessible.selected = current;
    accessible.actionName = "activate";
  }
  m_ui.actionsPane->markLayoutDirty();
}

bool LauncherPanel::askingOverGrid() const noexcept { return m_actions.open && m_browserMode && m_usingAppGrid; }

void LauncherPanel::fitActionsPane(float width) {
  if (m_ui.actionsPane->minWidth() == width) {
    return;
  }
  const float height = Tokens::componentLauncherActionRow * contentScale();
  m_ui.actionsPane->setMinWidth(width);
  m_ui.actionsPane->setMaxWidth(width);
  for (auto& row : m_ui.actionRows) {
    row.area->setSize(width, height);
    row.row->setFrameSize(width, height);
  }
}

void LauncherPanel::openActionsPane(std::size_t index) {
  auto actions = actionsFor(index);
  if (m_ui.actionsPane == nullptr || m_ui.input == nullptr || actions.empty()) {
    return;
  }
  clearConfirm();
  endAdjusting(true);
  selectResult(index, true);
  m_actions = {};
  m_actions.open = true;
  m_actions.providerId = m_results[index].providerId;
  m_actions.resultId = m_results[index].id;
  m_actions.query = m_ui.input->value();
  m_actions.root = actions;
  showActions({}, std::move(actions));
  refreshResults();
}

void LauncherPanel::closeActionsPane() {
  if (!m_actions.open) {
    return;
  }
  stopAsking();
  const std::string query = std::move(m_actions.query);
  m_actions = {};
  m_confirm.clear();
  if (m_ui.input != nullptr) {
    m_ui.input->setValue(query);
    m_ui.input->setPlaceholder(launcherPlaceholder());
  }
  refreshResults();
}

void LauncherPanel::showActions(std::string title, std::vector<LauncherAction> actions) {
  m_actions.submenu = std::move(title);
  m_actions.all = std::move(actions);
  m_ui.input->setValue("");
  m_ui.input->setPlaceholder(m_actions.submenu.empty() ? i18n::tr("launcher.actions.filter") : m_actions.submenu);
  filterActions({});
}

void LauncherPanel::filterActions(const std::string& text) {
  m_confirm.clear();
  m_actions.shown = m_actions.asking == ActionsView::Asking::Nothing ? launcher_actions::filter(m_actions.all, text)
                                                                     : habitAnswers(text);
  m_actions.current = launcher_actions::firstPick(m_actions.shown, !StringUtils::trim(text).empty());
  m_actions.first = 0;
  syncActionsPane();
}

void LauncherPanel::moveAction(int delta) {
  if (m_actions.shown.empty()) {
    return;
  }
  const int count = static_cast<int>(m_actions.shown.size());
  m_actions.current = static_cast<std::size_t>((static_cast<int>(m_actions.current) + delta + count) % count);
  m_confirm.clear();
  syncActionsPane();
}

std::vector<LauncherResult>::const_iterator LauncherPanel::actionsResult() const {
  // A late answer may have moved the row since the actions opened.
  return std::ranges::find_if(m_results, [&](const LauncherResult& r) {
    return r.id == m_actions.resultId && r.providerId == m_actions.providerId;
  });
}

void LauncherPanel::runShownAction(std::size_t shown) {
  if (shown >= m_actions.shown.size()) {
    return;
  }
  const LauncherAction action = m_actions.shown[shown];
  launcher_detail::kLog.debug("launcher picks {} for {} {}", action.id, m_actions.providerId, Private{m_actions.resultId});
  if (!action.children.empty()) {
    showActions(action.title, action.children);
    return;
  }
  if (askHabit(action.id) || saveHabit(action.id)) {
    return;
  }
  if (action.askAgain && !m_confirm.pick(action.id)) {
    syncActionsPane();
    return;
  }
  const auto it = actionsResult();
  const std::size_t index = static_cast<std::size_t>(it - m_results.begin());
  const bool found = it != m_results.end();
  closeActionsPane();
  if (found) {
    (void)runAction(index, action.id);
  }
}

bool LauncherPanel::handleActionsKey(std::uint32_t sym, std::uint32_t modifiers) {
  const bool typed = m_ui.input != nullptr && !m_ui.input->value().empty();
  const bool toggle = modifiers == KeyMod::Ctrl && (sym == XKB_KEY_k || sym == XKB_KEY_K);
  const bool back = KeybindMatcher::matches(KeybindAction::Cancel, sym, modifiers)
      || (!typed && (sym == XKB_KEY_BackSpace || KeybindMatcher::matches(KeybindAction::Left, sym, modifiers)));
  if (back && !m_actions.submenu.empty() && !m_actions.choices) {
    leaveHabit();
    return true;
  }
  if (toggle || back) {
    closeActionsPane();
    return true;
  }
  if (KeybindMatcher::matches(KeybindAction::Up, sym, modifiers) || sym == XKB_KEY_ISO_Left_Tab) {
    moveAction(-1);
    return true;
  }
  if (KeybindMatcher::matches(KeybindAction::Down, sym, modifiers) || sym == XKB_KEY_Tab) {
    moveAction(1);
    return true;
  }
  if (!typed && KeybindMatcher::matches(KeybindAction::Right, sym, modifiers)) {
    if (m_actions.current < m_actions.shown.size() && !m_actions.shown[m_actions.current].children.empty()) {
      runShownAction(m_actions.current);
    }
    return true;
  }
  if (KeybindMatcher::matches(KeybindAction::Validate, sym, modifiers)) {
    runShownAction(m_actions.current);
    return true;
  }
  const launcher_actions::TextState text{
      .selection = m_ui.input != nullptr && m_ui.input->hasSelection(),
      .caretAtEnd = m_ui.input == nullptr || m_ui.input->caret() >= m_ui.input->value().size(),
  };
  const auto shortcut = [&](const LauncherAction* action) {
    const auto shown = action == nullptr ? m_actions.shown.end()
                                         : std::ranges::find(m_actions.shown, action->id, &LauncherAction::id);
    if (shown == m_actions.shown.end()) {
      return false;
    }
    m_actions.current = static_cast<std::size_t>(shown - m_actions.shown.begin());
    runShownAction(m_actions.current);
    return true;
  };
  if ((modifiers & KeyMod::Ctrl) != 0 && m_actions.root.size() > 1
      && KeybindMatcher::matches(KeybindAction::Validate, sym, modifiers & ~KeyMod::Ctrl)) {
    return shortcut(&m_actions.root[1]);
  }
  return shortcut(launcher_actions::findKey(m_actions.root, launcher_actions::keyFor(sym, modifiers, text)));
}
