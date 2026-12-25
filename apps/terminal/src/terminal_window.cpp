#include "terminal_window.h"
#include "terminal_interactions.h"

#include "i18n/i18n.h"
#include "agent_host.h"

#include "core/sys/sys.h"
#include "app/app_loop.h"
#include "protocols/async_file_writer.h"
#include "protocols/uri.h"
#include "app_launch.h"
#include "app/app_notifier.h"
#include "app/app_window.h"
#include "file_actions.h"
#include "link_finder.h"
#include "protocols/xdg_dirs.h"
#include "shell_integration.h"
#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "core/log.h"
#include "time/time_format.h"
#include "session_memory.h"
#include "ui/files/file_format.h"
#include "render/animation/animation_manager.h"
#include "render/animation/motion_service.h"
#include "core/input/pointer_axis.h"
#include "render/core/texture_manager.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/text/glyph_registry.h"
#include "ui/builders.h"
#include "ui/controls/selection_list.h"
#include "ui/controls/status_row.h"
#include "ui/controls/alert.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/glyph.h"
#include "ui/controls/spinner.h"
#include "ui/controls/flex.h"
#include "ui/controls/input.h"
#include "core/text_clipboard.h"
#include "ui/controls/label.h"
#include "ui/contrast.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/string_utils.h"

#include "core/input/cursor_shape.h"

#include <gio/gio.h>
#include <pwd.h>
#include <unistd.h>

#include "core/input/input_codes.h"

#include <algorithm>
#include <csignal>
#include <format>
#include <ranges>
#include <cmath>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <string>

namespace term {

  static_assert(KeyMod::Shift == 1U && KeyMod::Ctrl == 2U && KeyMod::Alt == 4U && KeyMod::Super == 8U,
                "keybindings.cpp mirrors the KeyMod bits");

  namespace {
    // A session row dragged between windows: "<pid>:<session id>", taken only by this process.
    constexpr std::string_view kSessionMime = "application/x-andromeda-terminal-session";

    std::optional<AppWindow::Scene> windowScene(const SettingsStore& settings) {
      const themes::ThemeSpec theme = themes::resolveTheme(settings.settings().theme, settings.themes());
      if (!themes::hasScene(theme)) {
        return std::nullopt;
      }
      const ThemePalette colors = themes::themePalette(theme);
      // The grid and the prompt band draw ANSI colours too; one that is weak even on the plain view is left out.
      std::vector<Color> inks{colors.label2};
      for (std::size_t i = 1; i < colors.ansi.size(); ++i) {
        if (contrastRatio(colors.ansi[i], colors.view) >= Tokens::componentTerminalSceneInkContrast) {
          inks.push_back(colors.ansi[i]);
        }
      }
      const auto& backdrop = std::get<themes::ThemePackage>(theme).backdrop;
      const auto* picture = std::get_if<themes::ThemePackage::Picture>(&backdrop);
      return AppWindow::Scene{.backdrop = picture != nullptr
                                              ? AppWindow::Scene::Backdrop{AppWindow::Scene::Picture{picture->path, picture->stamp}}
                                              : AppWindow::Scene::Backdrop{AppWindow::Scene::Shader{std::get<themes::ThemePackage::Shader>(backdrop).source}},
                              .surface = colors.view, .text = colors.label1,
                              .accent = colors.accent, .inks = std::move(inks), .dark = !isResolvedLightTheme(),
                              .tint = Tokens::componentTerminalSceneTint};
    }
  } // namespace

  namespace {
    constexpr Logger kLog("terminal");

    // The broken-settings line beside its symbol and button.
    float bannerTextWidth(float width, float s) {
      return width - (Tokens::spaceP12 * 2.0F + Tokens::sizeSymbolInline + Tokens::spaceP64 + Tokens::spaceP8 * 3.0F) * s;
    }

    // The status comes first, so truncation removes the command, never the outcome.
    std::string withCommand(const std::string& status, const std::string& command) {
      return command.empty() ? status : status + " · " + command;
    }

    // A caption sits on the command's own output, so a finished state names how long it took, not the command.
    std::string captionState(const SessionInfo& session, const std::string& rowStatus) {
      const auto* finished = std::get_if<CommandFinished>(&session.command);
      if (finished == nullptr || session.kind == SessionKind::Agent) {
        return rowStatus;
      }
      return (finished->failed() ? "exit " + std::to_string(*finished->exitCode) : std::string("done")) + " · "
          + formatTook(finished->duration);
    }

    std::string homeDir() {
      const char* home = std::getenv("HOME");
      return home != nullptr ? home : "/";
    }

    // A path for the sidebar and title: $HOME shows as ~.
    std::string shownPath(const std::string& path) {
      const std::string home = homeDir();
      const bool inHome = path == home || path.starts_with(home + "/");
      return inHome ? "~" + path.substr(home.size()) : path;
    }
  } // namespace

  TerminalWindow::TerminalWindow(AppLoop& loop, AppWindow& window, AppNotifier& notifier, AgentHosts agents,
                                 ThumbnailService& thumbnails, SettingsStore& settings,
                                 const std::vector<WindowOrigin>& origins, std::function<void()> close,
                                 std::function<void(LayoutSave)> sessionsChanged,
                                 std::function<void(const std::string& token, std::vector<WindowOrigin> origins)> newWindow,
                                 std::function<void(const std::string& token)> preferences, ChooseSaveFile chooseSaveFile,
                                 std::function<void(std::uint64_t heldId, const std::string& dir)> joinWorkspace)
      : m_loop(loop), m_window(window), m_notifier(notifier), m_agents(std::move(agents)), m_thumbnails(thumbnails), m_settings(settings), m_close(std::move(close)), m_sessionsChanged(std::move(sessionsChanged)),
        m_newWindow(std::move(newWindow)), m_preferences(std::move(preferences)),
        m_chooseSaveFile(std::move(chooseSaveFile)), m_split(window, splitCallbacks()) {
    m_joinWorkspace = std::move(joinWorkspace);
    m_window.setContentFocus([this] { focusGrid(); });
    m_window.setSidebarFloating(m_settings.settings().floatingSidebar);
    m_settingsChanged = m_settings.changed().connect([this] {
      m_window.setSidebarFloating(m_settings.settings().floatingSidebar);
      m_window.setMaterial(appMaterial(m_settings.settings().material));
      applyViewSettings();
      if (ContentView* view = shownView(); view != nullptr) {
        m_window.setMainFill(view->surface());
      }
      m_window.requestRebuild();
      m_split.repaintFocus();
    });
    m_window.setSceneSource([this] { return windowScene(m_settings); });
    // The content is a slot: a session switch swaps the view inside it in place, so the sidebar keeps its nodes.
    m_window.setContentBuilder([this](Renderer& renderer, float width, float height) -> std::unique_ptr<Node> {
      m_bandStatus = nullptr; // the header rebuilds after the content and sets it again
      closePalette(true);
      closeBrowse(true);
      for (Session& session : m_views) {
        session.view->sceneDestroyed();
      }
      const auto* invalid = std::get_if<SettingsStore::Invalid>(&m_settings.fileState());
      const float s = m_window.uiScale();
      const float bannerH = invalid != nullptr ? Tokens::sizeRow * s : 0.0F;
      auto slot = ui::column({.align = FlexAlign::Stretch, .width = width, .height = height - bannerH});
      m_contentSlot = slot.get();
      m_contentWidth = width;
      m_contentHeight = height - bannerH;
      m_bannerHeight = bannerH;
      m_bannerText = nullptr;
      fillSlot(renderer);
      registerDropTarget();
      if (invalid == nullptr) {
        return slot;
      }
      // A broken terminal.toml: one line above the sessions until the file parses again.
      const std::string name = m_settings.path().filename().string();
      auto banner = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .paddingH = Tokens::spaceP12 * s, .width = width,
                             .height = bannerH});
      banner->setFill(colorSpecFromRole(ColorRole::SolidRegular));
      banner->addChild(ui::glyph({.glyph = "alert-triangle",
                                  .glyphSize = Tokens::sizeSymbolInline * s,
                                  .color = colorSpecFromRole(ColorRole::DangerText)}));
      banner->addChild(ui::label({.out = &m_bannerText,
                                  .text = i18n::tr(invalid->error.line > 0 ? "terminal.window.settings-error-line" : "terminal.window.settings-error",
                                          "name", name, "line", invalid->error.line, "message", invalid->error.message),
                                  .fontSize = Tokens::typeFootnote.size * s,
                                  .color = colorSpecFromRole(ColorRole::Label1),
                                  .maxWidth = bannerTextWidth(width, s),
                                  .maxLines = 1,
                                  .ellipsize = TextEllipsize::End,
                                  .flexGrow = 1.0F}));
      banner->addChild(ui::button({.text = i18n::tr("terminal.window.show-file"),
                                   .fontSize = Tokens::typeFootnote.size * s,
                                   .variant = ButtonVariant::Ghost,
                                   .radius = Style::scaledRadiusSm(s),
                                   .height = Tokens::sizeControlS * s,
                                   .onClick = [this] { openUri(fileUri(m_settings.path().string())); }}));
      return ui::column({.align = FlexAlign::Stretch, .width = width, .height = height}, std::move(banner), std::move(slot));
    });
    m_window.setSidebarBuilder([this](Renderer& renderer, float width, float height) -> std::unique_ptr<Node> {
      const float s = m_window.uiScale();
      const float button = Tokens::sizeControlM * s;
      auto side = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s, .padding = Tokens::spaceP8 * s,
                              .width = width, .height = height});
      // Under the window's compact width the sidebar is an icon rail (as in Files): "+" and session symbols only.
      m_rail = width < 120.0F * s;
      auto top = ui::row({.align = FlexAlign::Center, .justify = m_rail ? FlexJustify::Center : FlexJustify::Start,
                          .gap = Tokens::spaceP8 * s});
      m_search = nullptr;
      if (m_rail) {
        m_filter.clear();
      } else {
        top->addChild(ui::searchCapsule({
            .out = &m_search,
            .placeholder = i18n::tr("terminal.sidebar.sessions"),
            .scale = s,
            .value = m_filter.query(),
            .flexGrow = 1.0F,
            .onChange = [this](const std::string& text) { setFilter(text); },
            .onSubmit = [this](const std::string& /*text*/) { openFirstMatch(); },
            .onKeyEvent = [this](std::uint32_t sym, std::uint32_t /*mods*/) {
              constexpr std::uint32_t kEscape = 0xff1b;
              if (sym != kEscape) {
                return false;
              }
              finishSearch();
              return true;
            },
        }));
      }
      // A click opens a shell session; a right-click offers the other kinds.
      top->addChild(ui::button({.out = &m_newButton, .glyph = std::string("plus"), .glyphSize = Tokens::sizeSymbol * s,
                                .variant = ButtonVariant::Ghost, .tooltip = std::string(i18n::tr("terminal.session.new")),
                                .radius = button / 2.0F, .height = button,
                                .onClick = [this] { openSession(NewShell{}); }}));
      m_newButton->setOnRightClick([this] { openNewMenu(); });
      side->addChild(std::move(top));
      auto list = std::make_unique<SelectionList>(s);
      const themes::ThemeSpec theme = themes::resolveTheme(m_settings.settings().theme, m_settings.themes());
      const ThemePalette colors = themes::themePalette(theme);
      list->setTint(fixedColorSpec(withAlpha(themes::hasScene(theme) ? colors.label1 : colors.accent, selectionTintAlpha())));
      list->setGap(Tokens::spaceP4 * s);
      m_rows.clear();
      m_groups.clear();
      m_tintTarget = 0;
      // A split shows as one block of short rows in pane order, where its first session is in the list.
      for (const std::uint64_t id : sidebarOrder()) {
        const auto* split = m_sessions.splitOf(id);
        if (split == nullptr) {
          auto row = makeRow(id);
          m_rows.push_back({id, row.get()});
          list->addChild(std::move(row));
          continue;
        }
        if (split->front() != id) {
          continue;
        }
        auto group = ui::column({.align = FlexAlign::Stretch, .padding = Tokens::spaceP4 * s,
                                 .radius = Style::scaledRadius(Tokens::radiusR12, s)});
        for (const std::uint64_t member : *split) {
          auto row = makeRow(member);
          row->setPadding(0.0F, Tokens::spaceP8 * s);
          row->setMinHeight(Tokens::componentTerminalGroupRow * s);
          m_rows.push_back({member, row.get()});
          group->addChild(std::move(row));
        }
        m_groups.push_back({id, group.get()});
        list->addChild(std::move(group));
      }
      m_unheldRows.clear();
      for (holder::SessionInfo& held : m_unheld ? m_unheld() : std::vector<holder::SessionInfo>{}) {
        auto row = std::make_unique<StatusRow>(m_window.uiScale());
        row->setRail(m_rail);
        StatusRow::Data data;
        data.name = shownPath(held.cwd);
        data.status = held.program;
        row->setData(data);
        row->setOnClick([this, id = held.id] { attachHeld(id); });
        m_unheldRows.emplace_back(std::move(held), row.get());
        list->addChild(std::move(row));
      }
      m_rowList = list.get();
      // The rows scroll under the fixed search bar; the gear stays at the bottom.
      auto scroll = ui::scrollView({.state = &m_sidebarScroll, .contentScale = s, .viewportPaddingH = 0.0F,
                                    .viewportPaddingV = 0.0F, .flexGrow = 1.0F});
      scroll->content()->setAlign(FlexAlign::Stretch);
      scroll->content()->addChild(std::move(list));
      side->addChild(std::move(scroll));
      side->addChild(ui::box({.out = &m_dropLine, .fill = colorSpecFromRole(ColorRole::Accent),
                              .radius = Tokens::componentTerminalSidebarDropLine * s / 2.0F, .visible = false,
                              .participatesInLayout = false}));
      auto bottom = ui::row({.align = FlexAlign::Center, .justify = m_rail ? FlexJustify::Center : FlexJustify::Start,
                             .gap = Tokens::spaceP8 * s});
      m_footTrack = nullptr;
      m_footBar = nullptr;
      m_barWindows.clear();
      m_footWidth = width - 3.0F * Tokens::spaceP8 * s - 2.0F * Tokens::spaceP4 * s - button;
      if (!m_rail) {
        auto track = ui::row({.out = &m_footTrack, .align = FlexAlign::Center, .padding = Tokens::spaceP4 * s,
                              .fill = colorSpecFromRole(ColorRole::Fill1), .radius = Tokens::sizeControlL * s / 2.0F,
                              .height = Tokens::sizeControlL * s, .flexGrow = 1.0F});
        // Items live in their own row: the track's fill is a child of the track.
        track->addChild(ui::row({.out = &m_footBar, .align = FlexAlign::Center, .gap = Tokens::spaceP4 * s, .flexGrow = 1.0F}));
        bottom->addChild(std::move(track));
      }
      bottom->addChild(ui::button({.out = &m_prefsButton, .glyph = std::string("settings"), .glyphSize = Tokens::sizeSymbol * s,
                                   .variant = ButtonVariant::Ghost, .tooltip = std::string(i18n::tr("terminal.window.preferences")),
                                   .radius = button / 2.0F, .width = button, .height = button,
                                   .onClick = [this] { m_preferences(m_window.activationToken()); }}));
      fillFootBar(renderer);
      side->addChild(std::move(bottom));
      refreshRows();
      applyFilter();
      return side;
    });
    m_window.setCaptionMenu([this](float x, float y) {
      if (const auto id = m_sessions.shown()) {
        openRowMenu(*id, x, y);
      }
    });
    m_window.setHeaderAccessoryBuilder([this]() -> std::unique_ptr<Node> {
      const float s = m_window.uiScale();
      const float button = Tokens::spaceP24 * s;
      auto slot = ui::row({.align = FlexAlign::Center, .flexGrow = 1.0F});
      auto bar = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .flexGrow = 1.0F});
      auto field = ui::row({.align = FlexAlign::Center, .maxWidth = Tokens::componentTerminalFindWidth * s, .flexGrow = 1.0F});
      field->addChild(ui::searchCapsule({
          .out = &m_findInput,
          .placeholder = i18n::tr("terminal.find.title"),
          .scale = s,
          .value = m_findQuery,
          .flexGrow = 1.0F,
          .onChange =
              [this](const std::string& text) {
                m_findQuery = text;
                if (TerminalView* view = shownTerminal(); view != nullptr) {
                  view->setFindQuery(text, m_findOptions);
                }
                if (text.empty()) {
                  setFindCount(0, std::nullopt, FindError::None);
                }
              },
          .onSubmit =
              [this](const std::string& /*text*/) {
                if (TerminalView* view = shownTerminal(); view != nullptr) {
                  view->findStep(true);
                }
              },
          .onKeyEvent = [this](std::uint32_t sym, std::uint32_t mods) {
            constexpr std::uint32_t kEscape = 0xff1b;
            constexpr std::uint32_t kReturn = 0xff0d;
            if (sym == kEscape) {
              closeFind();
              return true;
            }
            if (sym == kReturn && (mods & KeyMod::Shift) != 0) {
              if (TerminalView* view = shownTerminal(); view != nullptr) {
                view->findStep(false);
              }
              return true;
            }
            const bool altOnly = (mods & (KeyMod::Ctrl | KeyMod::Shift | KeyMod::Alt | KeyMod::Super)) == KeyMod::Alt;
            if (altOnly && (sym == 'c' || sym == 'r')) {
              toggleFindOption(sym == 'r');
              return true;
            }
            return false;
          },
      }));
      bar->addChild(std::move(field));
      const auto toggle = [&](const char* glyph, const std::string& tooltip, bool on, Button** out, bool regex) {
        return ui::button({.out = out, .glyph = std::string(glyph), .glyphSize = Tokens::spaceP12 * s, .controlHeight = button, .selected = on,
                           .variant = ButtonVariant::Ghost, .tooltip = std::string(tooltip),
                           .radius = button / 2.0F, .width = button, .height = button,
                           .onClick = [this, regex] { toggleFindOption(regex); }});
      };
      bar->addChild(toggle("letter-case", i18n::tr("terminal.find.match-case"), m_findOptions.matchCase, &m_findToggles[0], false));
      bar->addChild(toggle("regex", i18n::tr("terminal.find.regex"), m_findOptions.regex, &m_findToggles[1], true));
      bar->addChild(ui::label({.out = &m_findCount, .fontSize = Tokens::typeFootnote.size * s,
                               .fontFeatures = std::string("tnum"), .color = colorSpecFromRole(ColorRole::Label2),
                               .maxLines = 1}));
      const auto round = [&](const char* glyph, const std::string& tooltip, Button** out, std::function<void()> onClick) {
        return ui::button({.out = out, .glyph = std::string(glyph), .glyphSize = Tokens::spaceP12 * s, .controlHeight = button,
                           .variant = ButtonVariant::Ghost, .tooltip = std::string(tooltip), .radius = button / 2.0F,
                           .width = button, .height = button, .onClick = std::move(onClick)});
      };
      bar->addChild(round("chevron-up", i18n::tr("terminal.find.previous"), &m_findSteps[0], [this] {
        if (TerminalView* view = shownTerminal(); view != nullptr) {
          view->findStep(false);
        }
      }));
      bar->addChild(round("chevron-down", i18n::tr("terminal.find.next"), &m_findSteps[1], [this] {
        if (TerminalView* view = shownTerminal(); view != nullptr) {
          view->findStep(true);
        }
      }));
      bar->addChild(round("x", i18n::tr("terminal.find.close"), nullptr, [this] { closeFind(); }));
      m_findBar = bar.get();
      m_findBar->setVisible(m_findOpen);
      m_findBar->setParticipatesInLayout(m_findOpen);
      slot->addChild(std::move(bar));
      slot->addChild(ui::button({.out = &m_backToPanes, .text = std::string(), .glyph = std::string("arrows-minimize"),
                                 .fontSize = Tokens::typeFootnote.size * s, .glyphSize = Tokens::sizeSymbolInline * s,
                                 .variant = ButtonVariant::Secondary, .paddingV = 0.0F, .paddingH = Tokens::spaceP12 * s,
                                 .gap = Tokens::spaceP8 * s, .radius = button / 2.0F, .height = button, .visible = false,
                                 .onClick = [this] {
                                   DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive)] {
                                     if (!alive.expired()) toggleFullPane();
                                   });
                                 }}));
      syncBackToPanes();
      auto agentBar = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .flexGrow = 1.0F});
      m_agentBar = agentBar.get();
      fillAgentBar();
      slot->addChild(std::move(agentBar));
      m_window.setHeaderSearchMode(m_findOpen);
      setFindCount(0, std::nullopt, FindError::None);
      return slot;
    });
    m_window.setHeaderAccessoryWidths([this](Renderer& renderer) {
      const float back = m_backToPanes != nullptr && m_backToPanes->visible() ? m_backToPanes->measure(renderer, {}).width : 0.0F;
      const float floor = m_agentBar->measure(renderer, {}).width + back;
      return AppWindow::HeaderAccessoryWidths{
          .floor = floor,
          .keep = m_agentBar->children().empty() ? floor : back + AgentView::bandKeep(*m_agentBar->children().front(), renderer)};
    });
    m_window.setFirstKeyHandler([this](const KeyboardEvent& event) {
      constexpr std::uint32_t kEscape = 0xff1b;
      if (m_dragGhost && event.pressed && event.sym == kEscape) {
        cancelDrags();
        return true;
      }
      // Browse mode takes every key, so none reaches the shell; its own binding closes it.
      if (auto* browse = std::get_if<BrowseOpen>(&m_browse); browse != nullptr) {
        const auto action = event.pressed ? m_settings.settings().keys.match(event.sym, event.unshifted, event.modifiers)
                                          : std::nullopt;
        if (action == Action::BrowseFiles) {
          closeBrowse();
          return true;
        }
        const std::shared_ptr<BrowseView> keep = browse->ui;
        return keep->key(event);
      }
      ContentView* view = shownView();
      // A click on a button leaves focus nowhere: keys go back to the shown session.
      if (view != nullptr && view->focusArea() != nullptr && m_window.input().focusedArea() == nullptr) {
        m_window.input().setFocus(view->focusArea());
      }
      if (sessionKey(event)) {
        return true;
      }
      return view != nullptr && view->focusArea() != nullptr && m_window.input().focusedArea() == view->focusArea() &&
             view->key(event);
    });
    // Closing the window ends its shells: with a command running, askClose asks first, and the last closed session
    // closes the window.
    m_window.setCloseGuard([this] {
      std::vector<std::uint64_t> ids;
      bool running = false;
      for (const SessionInfo& session : m_sessions.sessions()) {
        ids.push_back(session.id);
        running = running || runsCommand(session);
      }
      if (!running) return true;
      askClose(std::move(ids), true);
      return false;
    });
    m_window.setActiveCallback([this](bool active) {
      m_active = active;
      for (Session& session : m_views) {
        if (std::ranges::contains(m_builtPanes, session.id)) {
          session.view->setWindowActive(active);
        }
      }
    });
    // A new content size keeps the scene: the slot's size moves to the split (its cards settle their views) or to
    // the view that shows alone.
    m_window.setContentSizeCallback([this](float width, float height) {
      // Both are placed over the panes for the size they opened at.
      closePalette();
      closeBrowse();
      if (m_bannerText != nullptr) {
        m_bannerText->setMaxWidth(bannerTextWidth(width, m_window.uiScale()));
      }
      m_contentWidth = width;
      m_contentHeight = std::max(0.0F, height - m_bannerHeight);
      m_split.resize(m_contentWidth, m_contentHeight);
      if (m_split.split()) {
        return;
      }
      if (ContentView* view = shownView(); view != nullptr) {
        view->setSize(m_contentWidth, m_contentHeight);
      }
    });
    // A divider drag resizes the cards per frame; the views (and their PTYs) resize once, on release.
    // A click into a pane's view focuses its area: that pane becomes the shown session.
    m_window.input().setFocusChangeCallback([this](InputArea* /*old*/, InputArea* next) {
      for (const auto& [card, rect] : m_split.contentRects()) {
        const auto it = std::ranges::find(m_views, card, &Session::id);
        if (next != nullptr && it != m_views.end() && it->view->focusArea() == next && m_sessions.shown() != card) {
          DeferredCall::callLater([this, id = card, alive = std::weak_ptr<bool>(m_alive)] {
            if (!alive.expired()) {
              apply(session_event::Show{id});
            }
          });
        }
      }
    });
    for (const WindowOrigin& origin : origins) {
      openSession(origin);
    }
  }

  TerminalView::Host TerminalWindow::terminalHost(std::uint64_t id) {
    auto alive = std::weak_ptr<bool>(m_alive);
    return TerminalView::Host{
        .requestFrame = [this] { requestFrame(); },
        .playBell =
            [this] {
              if (const Toplevel* top = m_window.surface(); top != nullptr) {
                m_loop.display().ringBell(*top);
              }
            },
        .bellRang =
            [this, id] {
              if (std::ranges::contains(visiblePanes(), id)) {
                m_window.pulseScene(AppWindow::ScenePulse::Bell);
              }
              if (const Toplevel* top = m_window.surface(); top != nullptr && !top->state().activated) {
                m_loop.display().requestAttention(*top);
              }
            },
        .secretInput =
            [this, id](bool secret) {
              if (secret) {
                m_secretSessions.insert(id);
              } else {
                m_secretSessions.erase(id);
              }
              updateSceneState();
              refreshRows();
            },
        .textures = [this]() -> TextureManager* {
          RenderContext& render = m_loop.renderContext();
          return render.glReady() ? &render.textureManager() : nullptr;
        },
        .thumbnails = &m_thumbnails,
        // exited runs inside the view's frame(): the view is destroyed later.
        .exited =
            [this, id, alive](int status, bool outOfMemory) {
              // The view says the system stopped it for memory; the user closes it after reading its output.
              if (outOfMemory) {
                return;
              }
              // A logout kills the shells with the app: the session stays in the layout a restore reopens.
              const bool killed = status == 128 + SIGHUP || status == 128 + SIGTERM || status == 128 + SIGKILL;
              DeferredCall::callLater([this, id, alive, killed] {
                if (!alive.expired()) {
                  if (!killed) {
                    recordClose({id});
                  }
                  apply(session_event::Close{id}, killed ? LayoutSave::Unsaved : LayoutSave::Saved);
                }
              });
            },
        .modifiers = [this] { return m_loop.display().keyboardModifiers(); },
        .notify =
            [this, id](const Notice& notice, std::function<void(const std::string&, int)> clicked,
                       std::function<void()> closed) {
              if (notice.when == Notice::When::Invisible && m_active && std::ranges::contains(visiblePanes(), id)) {
                return;
              }
              m_notifier.notify(
                  {.title = notice.title, .body = notice.body, .urgency = notice.urgency, .buttons = notice.buttons},
                  notice.key.empty() ? std::string{} : std::format("{}/{}", id, notice.key), std::move(clicked),
                  std::move(closed));
            },
        // A notice click brings its session into view (tab, split pane or workspace), then raises the window.
        .focus =
            [this, id](const std::string& token) {
              if (m_sessions.find(id) != nullptr) {
                apply(session_event::Show{id});
              }
              m_window.activate(token);
            },
        .focusAfterClose =
            [this, alive](const std::string& token) {
              if (!alive.expired()) {
                m_window.activate(token);
              }
            },
        .closeNotice = [this, id](const std::string& key) { m_notifier.close(std::format("{}/{}", id, key)); },
        .confirmPaste = [this](const std::string& text, std::function<void(bool)> answer) {
          askPaste(text, std::move(answer));
        },
        .confirmClipboardRead = [this](std::function<void(bool)> decide) { askClipboardRead(std::move(decide)); },
        .titleChanged = [this, id](std::string title) { apply(session_event::Title{id, std::move(title)}); },
        .commandStarted =
            [this, id](const std::string& command) {
              apply(session_event::CommandStart{id, command, SessionClock::now()});
            },
        .commandEnded =
            [this, id](std::optional<int> exitCode) {
              apply(session_event::CommandEnd{id, exitCode, SessionClock::now()});
            },
        .commandOutput = [this, id](CommandOutput output) { apply(session_event::Output{id, output}); },
        .cwdChanged =
            [this, id](const std::string& path) {
              const SessionInfo* info = m_sessions.find(id);
              // The first cwd of a new session is no change.
              if (info != nullptr && !info->cwd.empty() && std::ranges::contains(visiblePanes(), id)) {
                m_window.pulseScene(AppWindow::ScenePulse::Cwd);
              }
              const std::string shown = shownPath(path);
              apply(session_event::Cwd{id, shown});
              if (m_visitFolder && !m_remoteSessions.contains(id) && !path.empty()) {
                m_visitFolder(path);
              }
            },
        .hostChanged =
            [this, id](const std::optional<Remote>& remote, bool moved) {
              if (remote) {
                m_remoteSessions.insert(id);
              } else {
                m_remoteSessions.erase(id);
              }
              if (moved && std::ranges::contains(visiblePanes(), id)) {
                m_window.pulseScene(AppWindow::ScenePulse::Host);
              }
              const SessionInfo* info = m_sessions.find(id);
              if (info != nullptr && info->kind != SessionKind::App && info->kind != SessionKind::Agent) {
                const SessionKind kind = !remote ? SessionKind::Shell
                    : remote->kind == Remote::Kind::Ssh ? SessionKind::Ssh : SessionKind::Container;
                apply(session_event::Kind{id, kind, remote ? remote->host.value_or("") : ""});
              }
              updateSceneState();
            },
        .openUri = [this](const std::string& uri) { openUri(uri); },
        .contextMenu = [this, id](float sceneX, float sceneY) { openTerminalMenu(id, sceneX, sceneY); },
        .pointerEntered =
            [this, id] {
              if (m_settings.settings().focusFollowsMouse && m_split.split() && m_split.focusedPane() != id) {
                apply(session_event::Show{id});
                focusGrid();
              }
            },
        .findChanged =
            [this, id](std::size_t total, std::optional<std::size_t> current, FindError error) {
              if (m_sessions.shown() == id) {
                setFindCount(total, current, error);
              }
            },
        .textBacking = [this] { return m_window.sceneTextBacking(); },
        .shownTimers = &m_window.shownTimers(),
        .settings = viewSettings(),
        .theme = themes::resolveTheme(m_settings.settings().theme, m_settings.themes())};
  }

  void TerminalWindow::adoptSession(std::uint64_t id, MovedSession moved) {
    if (TerminalView* terminal = moved.view->terminal(); terminal != nullptr) {
      terminal->setHost(terminalHost(id));
      terminal->setSecureInput(m_keysSecure, m_window.input());
      const Settings settings = viewSettings();
      terminal->applySettings(settings, themes::resolveTheme(settings.theme, m_settings.themes()));
    } else if (AgentView* agent = moved.view->agent(); agent != nullptr) {
      agent->setOpenUri([this](const std::string& uri) { openUri(uri); });
      const Settings settings = viewSettings();
      agent->setSurface(contentSurface(settings, themes::resolveTheme(settings.theme, m_settings.themes())));
    }
    if (moved.secret) {
      m_secretSessions.insert(id);
    }
    if (moved.remote) {
      m_remoteSessions.insert(id);
    }
    m_views.push_back({id, std::move(moved.view)});
    // The row keeps what the old window knew: name, place, host, title and its command.
    const SessionInfo& info = moved.info;
    apply(session_event::Open{id, info.kind, info.name, info.cwd});
    if (!info.host.empty()) {
      apply(session_event::Kind{id, info.kind, info.host});
    }
    if (!info.title.empty()) {
      apply(session_event::Title{id, info.title});
    }
    if (const auto* running = std::get_if<CommandRunning>(&info.command)) {
      apply(session_event::CommandStart{id, running->command, running->start});
    } else if (const auto* done = std::get_if<CommandFinished>(&info.command)) {
      const auto now = SessionClock::now();
      apply(session_event::CommandStart{id, done->command, now - done->duration});
      apply(session_event::CommandEnd{id, done->exitCode, now});
    }
  }

  std::shared_ptr<MovedSession> TerminalWindow::takeSession(std::uint64_t id) {
    const SessionInfo* info = m_sessions.find(id);
    const auto it = std::ranges::find(m_views, id, &Session::id);
    if (info == nullptr || it == m_views.end()) {
      return nullptr;
    }
    auto moved = std::make_shared<MovedSession>(MovedSession{.id = id, .view = std::move(it->view), .info = *info,
                                                             .secret = m_secretSessions.contains(id),
                                                             .remote = m_remoteSessions.contains(id)});
    m_views.erase(it);
    // Its nodes leave this scene now: the new window may free the view before this window builds again.
    m_split.dropContent(id);
    moved->view->sceneDestroyed();
    return moved;
  }

  void TerminalWindow::moveToNewWindow(std::uint64_t id) {
    auto moved = takeSession(id);
    if (moved == nullptr) {
      return;
    }
    apply(session_event::Close{id});
    m_newWindow(m_window.activationToken(), {Adopt{std::move(moved)}});
  }

  void TerminalWindow::moveToWindow(std::uint64_t id, std::uint32_t windowId) {
    const auto windows = m_windows ? m_windows() : std::vector<TerminalWindow*>{};
    const auto target = std::ranges::find(windows, windowId, &TerminalWindow::windowId);
    if (target == windows.end() || *target == this) {
      return;
    }
    auto moved = takeSession(id);
    if (moved == nullptr) {
      return;
    }
    // The target adopts the live shell before this window lets it go: a last session's Close ends this window and
    // its workspace, which must no longer hold the shell.
    TerminalWindow& to = **target;
    to.openSession(Adopt{std::move(moved)});
    to.apply(session_event::Show{id});
    to.m_window.activate(m_window.activationToken());
    apply(session_event::Close{id});
  }

  std::uint64_t TerminalWindow::openSession(const WindowOrigin& origin) {
    const auto* adopt = std::get_if<Adopt>(&origin);
    const std::uint64_t id = adopt != nullptr ? adopt->session->id : s_nextId++;
    if (adopt != nullptr) {
      adoptSession(id, std::move(*adopt->session));
      if (TerminalView* moved = terminalOf(id); moved != nullptr && m_joinWorkspace) {
        if (const auto held = moved->session().heldId()) m_joinWorkspace(*held, moved->cwd());
      }
      return id;
    }
    if (const auto* fresh = std::get_if<NewAgent>(&origin)) {
      const std::uint64_t key = s_nextAgentKey++;
      const std::string cwd = fresh->cwd.empty() ? homeDir() : fresh->cwd;
      agent::Host& host = m_agents(fresh->kind);
      agent::Session& session = host.open(key, cwd);
      if (!fresh->prompt.empty() && session.send(fresh->prompt)) {
        host.flush(key);
      }
      auto agentView = std::make_unique<AgentView>(host, key);
      agentView->setOpenUri([this](const std::string& uri) { openUri(uri); });
      const Settings settings = viewSettings();
      agentView->setSurface(contentSurface(settings, themes::resolveTheme(settings.theme, m_settings.themes())));
      m_views.push_back({id, std::move(agentView)});
      apply(session_event::Open{id, SessionKind::Agent, std::string(agent::info(fresh->kind).name), shownPath(cwd)});
      return id;
    }
    auto view = std::make_unique<TerminalView>(terminalHost(id));
    TerminalView& ref = *view;
    ref.setSecureInput(m_keysSecure, m_window.input());
    m_views.push_back({id, std::move(view)});
    const auto* reattach = std::get_if<Reattach>(&origin);
    std::string joinDir = homeDir();
    if (reattach == nullptr || !ref.reattach(reattach->heldId)) {
      const auto* fresh = std::get_if<NewShell>(&origin);
      std::string cwd = fresh != nullptr ? fresh->cwd : std::string();
      if (cwd.empty() && m_settings.settings().startDir == StartDir::Current) {
        for (const Session& session : m_views) {
          if (const auto* shown = dynamic_cast<const TerminalView*>(session.view.get());
              shown != nullptr && session.id == m_sessions.shown()) {
            cwd = shown->cwd();
          }
        }
      }
      const std::string dir = cwd.empty() ? homeDir() : cwd;
      bool started = false;
      if (fresh != nullptr && !fresh->argv.empty()) {
        started = ref.start(fresh->argv, dir, {});
        if (!started) kLog.warn("cannot start {}", fresh->argv.front());
      } else {
        const std::string shell = m_settings.shell();
        const ShellLaunch launch = shellLaunch(shell);
        started = ref.start(launch.argv, dir, launch.env);
        if (!started) kLog.warn("cannot start {}", shell);
      }
      joinDir = dir;
    }
    if (const auto held = ref.session().heldId(); held && m_joinWorkspace) m_joinWorkspace(*held, joinDir);
    apply(session_event::Open{id, SessionKind::Shell, "", ""});
    return id;
  }

  // Another window or client may take the session first: then nothing opens, and the next table drops its row.
  void TerminalWindow::attachHeld(std::uint64_t held) {
    const std::uint64_t id = s_nextId++;
    auto view = std::make_unique<TerminalView>(terminalHost(id));
    TerminalView& ref = *view;
    ref.setSecureInput(m_keysSecure, m_window.input());
    m_views.push_back({id, std::move(view)});
    if (!ref.reattach(held)) {
      kLog.warn("cannot attach held session {}", held);
      m_views.pop_back();
      return;
    }
    if (m_joinWorkspace) m_joinWorkspace(held, ref.cwd());
    apply(session_event::Open{id, SessionKind::Shell, "", ""});
    apply(session_event::Show{id});
    focusGrid();
  }

  std::string TerminalWindow::cwdOf(std::uint64_t id) const {
    const auto it = std::ranges::find(m_views, id, &Session::id);
    const auto* view = it != m_views.end() ? dynamic_cast<const TerminalView*>(it->view.get()) : nullptr;
    return view != nullptr ? view->cwd() : std::string();
  }

  void TerminalWindow::recordClose(const std::vector<std::uint64_t>& ids) {
    for (ClosedItem& item : closedItems(m_sessions, ids, m_windowId, m_name, [this](std::uint64_t id) { return cwdOf(id); },
                                        [this](std::uint64_t id) { return m_split.treeOf(id); })) {
      m_closed(std::move(item));
    }
  }

  std::uint64_t TerminalWindow::reopenSession(const ClosedSession& closed) {
    std::error_code error;
    const std::string& cwd = closed.session.cwd;
    const std::uint64_t id = openSession(NewShell{.cwd = std::filesystem::is_directory(cwd, error) ? cwd : ""});
    ReopenSteps steps = reopenSteps(m_sessions, closed, id);
    for (const SessionListEvent& event : steps.events) {
      // The next sync consumes a pending join: pend it right before its Join.
      if (steps.join && std::holds_alternative<session_event::Join>(event)) {
        m_split.pendJoin({.target = steps.join->target, .joining = id, .edge = steps.join->edge, .shape = steps.join->shape});
      }
      apply(event);
    }
    if (steps.join) {
      focusGrid();
    }
    return id;
  }

  SavedWindow TerminalWindow::layout() const {
    SavedWindow saved = saveLayout(m_sessions, [this](std::uint64_t id) { return cwdOf(id); },
                                   [this](std::uint64_t id) { return m_split.treeOf(id); });
    saved.name = m_name;
    return saved;
  }

  void TerminalWindow::restore(const SavedWindow& saved) {
    m_name = saved.name;
    std::vector<std::uint64_t> ids;
    for (const SavedSession& session : saved.sessions) {
      std::error_code error;
      // A folder removed since the save starts the shell in $HOME.
      ids.push_back(openSession(NewShell{.cwd = std::filesystem::is_directory(session.cwd, error) ? session.cwd : ""}));
    }
    for (const SessionListEvent& event : restoreEvents(saved, ids)) {
      apply(event);
    }
    for (andromeda::tiling::DwindleTree& tree : restoreTrees(saved, ids)) {
      m_split.adoptTree(std::move(tree));
    }
    if (m_layoutChanged) m_layoutChanged();
  }

  void TerminalWindow::workspacesChanged() {
    if (m_unheld) {
      const std::vector<holder::SessionInfo> now = m_unheld();
      const auto same = [](const holder::SessionInfo& a, const std::pair<holder::SessionInfo, StatusRow*>& b) {
        return a.id == b.first.id && a.cwd == b.first.cwd && a.program == b.first.program;
      };
      if (!std::ranges::equal(now, m_unheldRows, same)) m_window.requestRebuild();
    }
    if (m_bar == nullptr || m_bar() == m_shownBar) return;
    m_window.updateInPlace([this](Renderer& renderer) { fillFootBar(renderer); });
  }

  void TerminalWindow::fillFootBar(Renderer& renderer) {
    m_shownBar = m_bar != nullptr ? m_bar() : std::vector<workspace_bar::Item>{};
    m_barWindows.clear();
    if (m_footBar == nullptr) return;
    while (!m_footBar->children().empty()) m_footBar->removeChild(m_footBar->children().back().get());
    m_footTrack->setVisible(!m_shownBar.empty());
    const auto here = std::ranges::find(m_shownBar, true, &workspace_bar::Item::here);
    if (m_search != nullptr) m_search->setPlaceholder(here != m_shownBar.end() ? here->name : std::string(i18n::tr("terminal.sidebar.sessions")));
    if (here == m_shownBar.end()) return;
    const float s = m_window.uiScale();
    const float item = Tokens::sizeControlM * s;
    const float symbol = Tokens::sizeSymbol * s;
    const float gap = Tokens::spaceP4 * s;
    const ColorSpec clear = clearColorSpec();
    const auto palette = [&](ColorRole label, ColorRole hover) {
      Button::ButtonPalette p;
      p.normal = {.bg = clear, .border = clear, .label = colorSpecFromRole(label)};
      p.hover = {.bg = colorSpecFromRole(hover), .border = clear, .label = colorSpecFromRole(ColorRole::Label1)};
      p.pressed = p.hover;
      p.disabled = p.normal;
      return p;
    };
    // This window's item and "+" always show; the other windows fill the room left, in window order. When they
    // do not all fit, the last slot is a "more" button whose menu lists the rest.
    const auto room = static_cast<std::size_t>(std::max(0.0F, (m_footWidth - item - item - gap) / (item + gap)));
    const std::size_t total = m_shownBar.size() - 1;
    const bool overflow = total > room;
    const std::size_t fit = overflow ? std::max<std::size_t>(room, 1) - 1 : total;
    std::vector<ContextMenuControlEntry> hidden;
    std::vector<std::uint64_t> hiddenIds;
    std::size_t others = 0;
    for (const workspace_bar::Item& w : m_shownBar) {
      const std::string glyph = w.symbol.empty() ? std::string("folder") : w.symbol;
      if (w.here) {
        // The lens holds the symbol and, when the other items leave room for it, the name.
        const std::size_t shownOthers = fit + (overflow ? 1 : 0);
        const float lens = std::max(item, m_footWidth - static_cast<float>(shownOthers + 1) * (item + gap));
        const float nameWidth = lens - item - Tokens::spaceP8 * s;
        Flex* row = nullptr;
        m_footBar->addChild(ui::row({.out = &row, .align = FlexAlign::Center, .fill = colorSpecFromRole(ColorRole::Lens),
                                     .radius = item / 2.0F, .clipChildren = true, .height = item}));
        row->addChild(ui::button({.glyph = glyph, .glyphSize = symbol,
                                  .customPalette = palette(ColorRole::AccentText, ColorRole::Lens),
                                  .tooltip = workspace_bar::tooltip(w), .radius = item / 2.0F, .width = item, .height = item,
                                  .onClick = [this] { renameWindowInSheet(); }}));
        if (nameWidth >= item) {
          Label* name = nullptr;
          row->addChild(ui::label({.out = &name, .text = w.name, .fontSize = Tokens::typeBody.size * s,
                                   .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(ColorRole::Label1),
                                   .maxWidth = nameWidth, .maxLines = 1, .ellipsize = TextEllipsize::End}));
          name->measure(renderer);
          row->addChild(ui::box({.width = Tokens::spaceP8 * s}));
        }
        continue;
      }
      if (others++ >= fit) {
        hidden.push_back({.id = static_cast<std::int32_t>(hiddenIds.size()), .label = w.name, .glyph = glyph});
        hiddenIds.push_back(w.window);
        continue;
      }
      Button* other = nullptr;
      m_footBar->addChild(ui::button({.out = &other, .glyph = glyph, .glyphSize = symbol,
                                      .customPalette = palette(ColorRole::Label2, ColorRole::Fill2),
                                      .tooltip = workspace_bar::tooltip(w), .radius = item / 2.0F, .width = item,
                                      .height = item, .onClick = [this, id = w.window] { m_pickWorkspace(id); }}));
      m_barWindows.emplace_back(static_cast<std::uint32_t>(w.window), other);
      if (w.status != workspace_bar::Status::None) {
        const float dot = Tokens::componentTerminalWorkspaceDot * s;
        Box* badge = nullptr;
        other->addChild(ui::box({.out = &badge,
                                 .fill = colorSpecFromRole(w.status == workspace_bar::Status::Failed ? ColorRole::Danger : ColorRole::Label1),
                                 .radius = dot / 2.0F, .width = dot, .height = dot, .participatesInLayout = false}));
        badge->setPosition(item - dot - dot, dot);
      }
    }
    if (!hidden.empty()) {
      Button* more = nullptr;
      m_footBar->addChild(ui::button({.out = &more, .glyph = std::string("dots"), .glyphSize = symbol,
                                      .customPalette = palette(ColorRole::Label2, ColorRole::Fill2),
                                      .tooltip = std::string(i18n::tr("terminal.sidebar.more-windows", "count", hidden.size())),
                                      .radius = item / 2.0F, .width = item, .height = item}));
      more->setOnClick([this, more, hidden = std::move(hidden), ids = std::move(hiddenIds)] {
        float x = 0.0F;
        float y = 0.0F;
        Node::absolutePosition(more, x, y);
        m_window.openContextMenu(hidden, x, y, [this, alive = std::weak_ptr<bool>(m_alive), ids](std::int32_t i) {
          if (!alive.expired() && i >= 0 && static_cast<std::size_t>(i) < ids.size()) m_pickWorkspace(ids[static_cast<std::size_t>(i)]);
        }, AppWindow::ContextMenuOrigin::Button);
      });
    }
    m_footBar->addChild(ui::box({.flexGrow = 1.0F}));
    m_footBar->addChild(ui::button({.glyph = std::string("plus"), .glyphSize = symbol, .customPalette = palette(ColorRole::Label2, ColorRole::Fill2),
                                    .tooltip = std::string(i18n::tr("terminal.sidebar.new-window")), .radius = item / 2.0F, .width = item,
                                    .height = item, .onClick = [this] { if (m_addWorkspace) m_addWorkspace(); }}));
  }

  ContentView* TerminalWindow::shownView() {
    const auto id = m_sessions.shown();
    if (!id) {
      return nullptr;
    }
    const auto it = std::ranges::find(m_views, *id, &Session::id);
    return it == m_views.end() ? nullptr : it->view.get();
  }

  TerminalView* TerminalWindow::shownTerminal() {
    ContentView* view = shownView();
    return view != nullptr ? view->terminal() : nullptr;
  }

  void TerminalWindow::lockSymbol(std::uint64_t id, StatusRow::Data& data) const {
    if (m_secureEntry || m_secretSessions.contains(id)) {
      data.symbol = "lock";
      data.symbolDanger = false;
      data.spinning = false;
    }
  }

  void TerminalWindow::toggleSecureEntry() {
    m_secureEntry = !m_secureEntry;
    updateSceneState();
    refreshRows();
  }

  void TerminalWindow::updateSceneState() {
    const std::vector<std::uint64_t> visible = visiblePanes();
    const bool secret = std::ranges::any_of(visible, [this](std::uint64_t id) { return m_secretSessions.contains(id); });
    m_window.setSceneSecret(secret);
    const bool secure = m_secureEntry || secret;
    m_window.setCaptureSecure(secure);
    m_window.setShortcutsInhibited(secure);
    if (secure != m_keysSecure) {
      m_keysSecure = secure;
      for (const Session& session : m_views) {
        if (TerminalView* terminal = session.view->terminal(); terminal != nullptr) {
          terminal->setSecureInput(secure, m_window.input());
        }
      }
    }
    m_window.setSceneRemote(
        std::ranges::any_of(visible, [this](std::uint64_t id) { return m_remoteSessions.contains(id); }));
    m_window.setSceneBusy(std::ranges::any_of(visible, [this](std::uint64_t id) {
      const SessionInfo* info = m_sessions.find(id);
      return info != nullptr && std::holds_alternative<CommandRunning>(info->command);
    }));
  }

  void TerminalWindow::apply(const SessionListEvent& event, LayoutSave save) {
    const auto before = m_sessions.shown();
    const auto splitsBefore = m_sessions.splits();
    const ApplyResult result = m_sessions.apply(event);
    if (result == ApplyResult::Rejected) {
      return;
    }
    if (const auto* end = std::get_if<session_event::CommandEnd>(&event);
        end != nullptr && end->exitCode && std::ranges::contains(visiblePanes(), end->id)) {
      m_window.pulseScene(*end->exitCode == 0 ? AppWindow::ScenePulse::Success : AppWindow::ScenePulse::Failure);
    }
    if (const auto* close = std::get_if<session_event::Close>(&event)) {
      m_secretSessions.erase(close->id);
      m_remoteSessions.erase(close->id);
    }
    // Output is the frequent event and changes neither the visible panes nor their commands.
    if (!std::holds_alternative<session_event::Output>(event)) {
      updateSceneState();
    }
    // The sidebar's groups follow the splits: a rebuild regroups the rows (rare: a join, a leave, a member closed).
    const bool regroup = m_sessions.splits() != splitsBefore || std::holds_alternative<session_event::Move>(event);
    if (const auto* close = std::get_if<session_event::Close>(&event)) {
      // A moved session left m_views before its Close: no fade, nothing to retire.
      if (const auto it = std::ranges::find(m_views, close->id, &Session::id); it != m_views.end()) {
        m_split.noteClosing(close->id);
        if (std::ranges::contains(m_builtPanes, close->id)) {
          m_retired.emplace_back(m_retireSeq++, std::move(*it));
        }
        m_views.erase(it);
      }
    }
    if (std::holds_alternative<session_event::Open>(event) || std::holds_alternative<session_event::Close>(event) ||
        std::holds_alternative<session_event::Show>(event) || std::holds_alternative<session_event::Rename>(event) ||
        std::holds_alternative<session_event::Cwd>(event) || std::holds_alternative<session_event::Kind>(event) ||
        std::holds_alternative<session_event::Join>(event) || std::holds_alternative<session_event::Leave>(event) ||
        std::holds_alternative<session_event::Swap>(event) || std::holds_alternative<session_event::Move>(event)) {
      m_sessionsChanged(save);
    }
    if (result == ApplyResult::LastClosed) {
      m_close();
      return;
    }
    if (regroup) {
      m_rebuildPending = true;
      m_window.requestRebuild();
    } else if (const auto* open = std::get_if<session_event::Open>(&event); open != nullptr && m_rowList != nullptr) {
      // A new session joins no split: it is the list's last child. Rows that animate out stay children until their
      // animation ends but have already left m_rows, so a child index is no m_rows index.
      m_window.updateInPlace([this, id = open->id](Renderer& /*renderer*/) {
        auto row = makeRow(id);
        m_rows.emplace_back(id, row.get());
        m_rowList->insertAnimated(std::move(row), m_rowList->children().size() - 1,
                                  Tokens::sizeRowTwoCompact * m_window.uiScale());
        if (!m_filter.query().empty()) {
          applyFilter();
        }
      });
    } else if (!m_filter.query().empty() && (std::holds_alternative<session_event::Rename>(event) ||
                                            std::holds_alternative<session_event::Cwd>(event))) {
      applyFilter();
    }
    if (const auto* close = std::get_if<session_event::Close>(&event); close != nullptr && m_rowList != nullptr && !regroup) {
      if (const auto it = std::ranges::find(m_rows, close->id, &std::pair<std::uint64_t, StatusRow*>::first);
          it != m_rows.end()) {
        StatusRow* row = it->second;
        m_rows.erase(it);
        m_rowList->removeAnimated(row, [this] { m_window.input().forgetDetached(); });
      }
    }
    if (const auto shown = m_sessions.shown()) {
      dropFullPane(*shown);
    }
    if (m_sessions.shown() != before || visiblePanes() != m_builtPanes) {
      show(*m_sessions.shown());
    }
    refreshRows();
    m_window.invalidate();
  }

  std::vector<std::uint64_t> TerminalWindow::visiblePanes() const {
    const auto shown = m_sessions.shown();
    return m_full && shown == m_full->pane ? std::vector{*shown} : m_sessions.visible();
  }

  bool TerminalWindow::toggleFullPane() {
    const auto shown = m_sessions.shown();
    const auto* split = shown ? m_sessions.splitOf(*shown) : nullptr;
    if (split == nullptr) {
      return false;
    }
    if (m_full && m_full->pane == *shown) {
      m_full.reset();
    } else {
      m_full = FullPane{.pane = *shown, .split = *split};
    }
    show(*shown);
    focusGrid();
    return true;
  }

  std::string TerminalWindow::fullPaneLabel(std::uint64_t id) const {
    const auto* split = m_full && m_full->pane == id && m_sessions.shown() == id ? m_sessions.splitOf(id) : nullptr;
    return split != nullptr ? i18n::tr("terminal.session.back-to-panes", "count", split->size())
                            : i18n::tr("terminal.session.full-pane");
  }

  // Its split is gone or has a new pane, or another pane of it is asked for: the split shows again.
  void TerminalWindow::dropFullPane(std::uint64_t shown) {
    if (!m_full) {
      return;
    }
    const auto* split = m_sessions.splitOf(m_full->pane);
    if (split == nullptr || (shown != m_full->pane && std::ranges::contains(*split, shown))
        || !std::ranges::all_of(*split, [&](std::uint64_t pane) { return std::ranges::contains(m_full->split, pane); })) {
      m_full.reset();
    }
  }

  void TerminalWindow::syncBackToPanes() {
    if (m_backToPanes == nullptr) {
      return;
    }
    const auto shown = m_sessions.shown();
    const auto* split = m_full && shown == m_full->pane ? m_sessions.splitOf(*shown) : nullptr;
    const bool offered = split != nullptr && !m_findOpen; // the find bar takes the whole slot
    m_backToPanes->setVisible(offered);
    m_backToPanes->setParticipatesInLayout(offered);
    if (split != nullptr) {
      m_backToPanes->setText(i18n::tr("terminal.session.back-to-panes", "count", split->size()));
    }
  }

  void TerminalWindow::show(std::uint64_t id) {
    dropFullPane(id);
    syncBackToPanes();
    const std::vector<std::uint64_t> panes = visiblePanes();
    const bool rebuild = panes != m_builtPanes;
    if (m_findOpen && (rebuild || (m_split.split() && m_split.focusedPane() != id))) {
      closeFind();
    }
    if (std::holds_alternative<PaletteOpen>(m_palette) && (rebuild || (m_split.split() && m_split.focusedPane() != id))) {
      closePalette();
    }
    if (const auto* browse = std::get_if<BrowseOpen>(&m_browse); browse != nullptr && (rebuild || browse->session != id)) {
      closeBrowse();
    }
    syncAgentBar();
    for (Session& session : m_views) {
      session.view->setWindowActive(std::ranges::contains(panes, session.id) && m_active);
    }
    syncTitle();
    if (!rebuild) {
      m_split.setFocused(id, true);
      return;
    }
    // Split and single differ in the window's frame (header or not): the window rebuilds and fills the slot.
    if (const bool split = panes.size() > 1; split != m_window.contentCards()) {
      m_window.setContentCards(split);
      return;
    }
    if (m_contentSlot != nullptr && !m_rebuildPending) {
      m_window.updateInPlace([this](Renderer& renderer) {
        for (Session& session : m_views) {
          session.view->sceneDestroyed();
        }
        std::vector<std::unique_ptr<Node>> removed;
        while (!m_contentSlot->children().empty()) {
          removed.push_back(m_contentSlot->removeChild(m_contentSlot->children().back().get()));
        }
        m_window.input().forgetDetached(); // while the removed areas still live
        removed.clear();
        fillSlot(renderer);
        m_contentSlot->markLayoutDirty();
      });
    }
  }

  void TerminalWindow::fillSlot(Renderer& renderer) {
    m_rebuildPending = false;
    m_captionLeads.clear();
    ContentView* view = shownView();
    if (view == nullptr) {
      m_builtPanes.clear();
      m_split.fill(renderer, m_contentSlot, m_contentWidth, m_contentHeight, {}, 0, false);
      return;
    }
    m_window.setMainFill(view->surface());
    m_window.setSceneContentBacked(dynamic_cast<TerminalView*>(view) != nullptr);
    // Before the window's frame follows (a rebuild is pending), the shown session fills the slot alone.
    const auto panes = visiblePanes();
    const bool cards = panes.size() > 1 && m_window.contentCards();
    kLog.debug("shows {} of {} panes", cards ? panes.size() : 1, m_sessions.visible().size());
    m_builtPanes = cards ? panes : std::vector<std::uint64_t>{*m_sessions.shown()};
    m_split.fill(renderer, m_contentSlot, m_contentWidth, m_contentHeight, panes, *m_sessions.shown(), cards);
    if (cards) {
      refreshCards();
      m_split.fitCaptions(renderer);
    }
    // After this build is in the scene: the dispatcher focuses only attached areas.
    DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive), before = m_retireSeq] {
      if (alive.expired()) {
        return;
      }
      std::erase_if(m_retired, [before](const auto& retired) { return retired.first < before; });
      focusGrid();
    });
  }

  Settings TerminalWindow::viewSettings() const {
    Settings settings = m_settings.settings();
    settings.fontSize = std::clamp(settings.fontSize + m_zoom, SettingsLimits::kFontSizeMin, SettingsLimits::kFontSizeMax);
    if (const auto* open = std::get_if<PaletteOpen>(&m_palette); open != nullptr && open->preview) {
      settings.theme = *open->preview;
    }
    return settings;
  }

  void TerminalWindow::applyViewSettings() {
    const Settings settings = viewSettings();
    const themes::ThemeSpec theme = themes::resolveTheme(settings.theme, m_settings.themes());
    for (Session& session : m_views) {
      if (auto* terminal = dynamic_cast<TerminalView*>(session.view.get())) {
        terminal->applySettings(settings, theme);
      } else if (AgentView* agent = session.view->agent(); agent != nullptr) {
        agent->setSurface(contentSurface(settings, theme));
      }
    }
  }

  void TerminalWindow::applyZoom(int steps) {
    if (steps != m_zoom) {
      m_zoom = steps;
      applyViewSettings();
    }
  }

  bool TerminalWindow::sessionKey(const KeyboardEvent& event) {
    const auto action = event.pressed ? m_settings.settings().keys.match(event.sym, event.unshifted, event.modifiers)
                                      : std::nullopt;
    return action && runAction(*action);
  }

  bool TerminalWindow::runAction(Action action) {
    const auto& recent = m_sessions.recent();
    const auto step = [this](bool forward) {
      const auto order = sidebarOrder();
      const auto shown = m_sessions.shown();
      if (const auto it = std::ranges::find(order, shown.value_or(0)); order.size() > 1 && it != order.end()) {
        const auto by = static_cast<std::ptrdiff_t>(forward ? 1 : order.size() - 1);
        const auto index = static_cast<std::size_t>((it - order.begin() + by) % static_cast<std::ptrdiff_t>(order.size()));
        apply(session_event::Show{order[index]});
      }
    };
    // Zoom changes every window's text size; the setting stays the base size.
    const auto zoom = [this](int steps) {
      const int base = m_settings.settings().fontSize;
      steps = std::clamp(steps, SettingsLimits::kFontSizeMin - base, SettingsLimits::kFontSizeMax - base);
      for (TerminalWindow* window : m_windows ? m_windows() : std::vector<TerminalWindow*>{this}) {
        window->applyZoom(steps);
      }
      if (m_saveZoom) {
        m_saveZoom(steps);
      }
    };
    switch (action) {
      case Action::NextRecent:
      case Action::PreviousRecent:
        if (recent.size() > 1) {
          apply(session_event::Show{action == Action::PreviousRecent ? recent.back() : recent[1]});
        }
        return true;
      case Action::SearchSessions:
        if (m_search != nullptr) {
          m_window.revealSidebarForFocus();
        }
        if (m_search != nullptr && m_window.sidebarVisible()) {
          m_window.input().setFocus(m_search->inputArea());
        }
        return true;
      case Action::PreviousSession: step(false); return true;
      case Action::NextSession: step(true); return true;
      case Action::FontBigger: zoom(m_zoom + 1); return true;
      case Action::FontSmaller: zoom(m_zoom - 1); return true;
      case Action::FontReset: zoom(0); return true;
      case Action::NewSession: openSession(NewShell{}); return true;
      case Action::SecureEntry: toggleSecureEntry(); return true;
      case Action::ShowScrollback:
        if (const auto shown = m_sessions.shown()) {
          showScrollback(*shown);
        }
        return true;
      case Action::NewAgent: openAgentHere(defaultAgentKind()); return true;
      // Closes the shown session, shell or agent; asks first while a command runs.
      case Action::CloseSession: askClose({*m_sessions.shown()}); return true;
      case Action::Preferences: m_preferences(m_window.activationToken()); return true;
      case Action::NewWindow: m_newWindow(m_window.activationToken(), {NewShell{}}); return true;
      case Action::Find: openFind(); return true;
      case Action::CommandPalette: openPalette(); return true;
      case Action::BrowseFiles: openBrowse(); return true;
      case Action::FullPane: return toggleFullPane();
      case Action::ToggleSidebar: m_window.toggleSidebar(); return true;
      case Action::PreviousWorkspace:
      case Action::NextWorkspace: {
        // The neighbour window in the bar, wrapping.
        const auto here = std::ranges::find(m_shownBar, true, &workspace_bar::Item::here);
        if (here == m_shownBar.end() || m_pickWorkspace == nullptr) return true;
        const auto n = static_cast<std::ptrdiff_t>(m_shownBar.size());
        const std::ptrdiff_t by = action == Action::NextWorkspace ? 1 : n - 1;
        m_pickWorkspace(m_shownBar[static_cast<std::size_t>((here - m_shownBar.begin() + by) % n)].window);
        return true;
      }
      case Action::Session1:
      case Action::Session2:
      case Action::Session3:
      case Action::Session4:
      case Action::Session5:
      case Action::Session6:
      case Action::Session7:
      case Action::Session8:
      case Action::Session9: {
        const auto index = static_cast<std::size_t>(action) - static_cast<std::size_t>(Action::Session1);
        if (const auto order = sidebarOrder(); index < order.size()) {
          apply(session_event::Show{order[index]});
        }
        return true;
      }
      // Without a split the keys go to the program.
      case Action::FocusLeft: return focusPane(-1.0F, 0.0F);
      case Action::FocusRight: return focusPane(1.0F, 0.0F);
      case Action::FocusUp: return focusPane(0.0F, -1.0F);
      case Action::FocusDown: return focusPane(0.0F, 1.0F);
      case Action::MovePaneLeft: return movePane(-1.0F, 0.0F);
      case Action::MovePaneRight: return movePane(1.0F, 0.0F);
      case Action::MovePaneUp: return movePane(0.0F, -1.0F);
      case Action::MovePaneDown: return movePane(0.0F, 1.0F);
      case Action::SplitRight: splitNew(andromeda::tiling::EdgeRight); return true;
      case Action::SplitDown: splitNew(andromeda::tiling::EdgeBottom); return true;
      case Action::SplitLeft: splitNew(andromeda::tiling::EdgeLeft); return true;
      case Action::SplitUp: splitNew(andromeda::tiling::EdgeTop); return true;
      case Action::RotateSplit:
        if (!m_split.rotateSplit()) {
          return false;
        }
        m_rebuildPending = true;
        m_window.requestRebuild();
        return true;
      case Action::MoveSessionUp: return moveShownBlock(true);
      case Action::ReopenClosed: return m_reopen && m_reopen();
      case Action::MoveSessionDown: return moveShownBlock(false);
      case Action::ResizeSplitLeft: return m_split.nudgeDivider(-1.0F, 0.0F);
      case Action::ResizeSplitRight: return m_split.nudgeDivider(1.0F, 0.0F);
      case Action::ResizeSplitUp: return m_split.nudgeDivider(0.0F, -1.0F);
      case Action::ResizeSplitDown: return m_split.nudgeDivider(0.0F, 1.0F);
      default: return false; // the grid's own actions (TerminalView::key)
    }
  }

  bool TerminalWindow::moveShownBlock(bool up) {
    const auto shown = m_sessions.shown();
    if (!shown) {
      return false;
    }
    // One lead per sidebar block in list order; a split sits where its earliest member is.
    std::vector<std::uint64_t> leads;
    for (const SessionInfo& session : m_sessions.sessions()) {
      const auto* split = m_sessions.splitOf(session.id);
      if (split == nullptr || std::ranges::none_of(leads, [&](std::uint64_t id) { return std::ranges::contains(*split, id); })) {
        leads.push_back(session.id);
      }
    }
    const auto* own = m_sessions.splitOf(*shown);
    const auto it = std::ranges::find_if(leads, [&](std::uint64_t id) { return id == *shown || (own != nullptr && std::ranges::contains(*own, id)); });
    if (it == leads.end() || (up ? it == leads.begin() : it + 1 == leads.end())) {
      return false;
    }
    // Down moves the next block up instead: a split's lead moved down would leave its other members in place.
    apply(up ? session_event::Move{.id = *it, .before = *(it - 1)} : session_event::Move{.id = *(it + 1), .before = *it});
    return true;
  }

  std::vector<std::uint64_t> TerminalWindow::sidebarOrder() const {
    std::vector<std::uint64_t> order;
    for (const SessionInfo& session : m_sessions.sessions()) {
      if (std::ranges::contains(order, session.id)) {
        continue;
      }
      if (const auto* split = m_sessions.splitOf(session.id); split != nullptr) {
        order.insert(order.end(), split->begin(), split->end());
      } else {
        order.push_back(session.id);
      }
    }
    return order;
  }

  std::unique_ptr<StatusRow> TerminalWindow::makeRow(std::uint64_t id) {
    auto row = std::make_unique<StatusRow>(m_window.uiScale());
    row->setRail(m_rail);
    row->setOnClick([this, id] {
      if ((m_loop.display().keyboardModifiers() & KeyMod::Ctrl) != 0U) {
        ctrlClickRow(id);
        return;
      }
      apply(session_event::Show{id});
      focusGrid();
    });
    row->setOnSecondaryClick([this, id](float x, float y) { openRowMenu(id, x, y); });
    row->setOnHover([this, id] { sampleMemory(id); });
    row->setOnDrag([this, id](StatusRow::DragPhase phase, float x, float y) { rowDrag(id, phase, x, y); });
    std::vector<StatusRow::Action> actions;
    if (m_sessions.splitOf(id) != nullptr) {
      actions.push_back({.glyph = "arrow-up-right", .tooltip = i18n::tr("terminal.session.leave-split"), .onClick = [this, id] { apply(session_event::Leave{id}); }});
    }
    actions.push_back({.glyph = "close", .tooltip = i18n::tr("terminal.common.close"), .onClick = [this, id] { askClose({id}); }});
    row->setActions(std::move(actions));
    return row;
  }

  void TerminalWindow::sampleMemory(std::uint64_t id) {
    TerminalView* view = terminalOf(id);
    const std::optional<pid_t> session = view != nullptr ? view->session().sessionId() : std::nullopt;
    if (!session || !m_memorySampling.insert(id).second) {
      return;
    }
    // Every process of the shell's session together, as a browser's tab tooltip shows its tab's memory.
    BlockingPool::instance().run<std::optional<std::uint64_t>>(
        m_alive, [sid = *session] { return sessionMemory(sid); },
        [this, id](std::optional<std::uint64_t> bytes) {
          m_memorySampling.erase(id);
          const auto it = std::ranges::find(m_rows, id, &std::pair<std::uint64_t, StatusRow*>::first);
          if (it == m_rows.end()) {
            return;
          }
          it->second->setTooltipDetail(bytes ? i18n::tr("terminal.session.memory", "size", formatFileSize(*bytes))
                                             : std::string());
        });
  }

  bool TerminalWindow::canJoinShown(std::uint64_t id) const {
    const std::uint64_t shown = m_sessions.shown().value_or(0);
    const auto* shownSplit = m_sessions.splitOf(shown);
    return id != shown && m_sessions.splitOf(id) == nullptr && (shownSplit == nullptr || shownSplit->size() < kMaxPanes);
  }

  void TerminalWindow::joinShown(std::uint64_t id, std::uint32_t edge) {
    const std::uint64_t shown = m_sessions.shown().value_or(0);
    m_split.pendJoin({.target = shown, .joining = id, .edge = edge});
    apply(session_event::Join{.target = shown, .joining = id,
                              .before = edge == andromeda::tiling::EdgeLeft || edge == andromeda::tiling::EdgeTop});
    focusGrid();
  }

  // Ctrl+click builds the shown split row by row: a free row joins it, a member leaves it; else a plain click.
  void TerminalWindow::ctrlClickRow(std::uint64_t id) {
    const std::uint64_t shown = m_sessions.shown().value_or(0);
    const auto* shownSplit = m_sessions.splitOf(shown);
    if (id != shown && shownSplit != nullptr && std::ranges::contains(*shownSplit, id)) {
      apply(session_event::Leave{id});
    } else if (canJoinShown(id)) {
      joinShown(id);
    } else {
      apply(session_event::Show{id});
      focusGrid();
    }
  }

  void TerminalWindow::openTerminalMenu(std::uint64_t id, float sceneX, float sceneY) {
    TerminalView* view = terminalOf(id);
    if (view == nullptr) {
      return;
    }
    const Keybindings& keys = m_settings.settings().keys;
    const auto entry = [&keys](Action action, const std::string& label, bool enabled = true) {
      return ContextMenuControlEntry{.id = static_cast<std::int32_t>(action), .label = label, .shortcut = keys.label(action),
                                     .enabled = enabled};
    };
    // Link items take ids past the actions.
    constexpr std::int32_t kOpenLink = 1000;
    constexpr std::int32_t kCopyLink = 1001;
    constexpr std::int32_t kQuickLook = 1002;
    std::optional<std::string> link = view->linkUnder(sceneX, sceneY);
    std::optional<std::filesystem::path> linkPath;
    if (link && m_fileActions != nullptr && m_fileActions->canQuickLook()) {
      linkPath = FileActions::localPath(*link);
    }
    std::vector<ContextMenuControlEntry> entries;
    if (link) {
      entries.push_back({.id = kOpenLink, .label = i18n::tr("terminal.menu.open-link")});
      if (linkPath) {
        entries.push_back({.id = kQuickLook, .label = i18n::tr("terminal.menu.quick-look")});
      }
      entries.push_back({.id = kCopyLink, .label = i18n::tr("terminal.menu.copy-link")});
      entries.push_back({.separator = true});
    }
    const auto* split = m_sessions.splitOf(id);
    const bool roomy = split == nullptr || split->size() < kMaxPanes;
    for (ContextMenuControlEntry& item :
         std::vector<ContextMenuControlEntry>{entry(Action::Copy, i18n::tr("terminal.menu.copy"), view->hasSelection()), entry(Action::Paste, i18n::tr("terminal.menu.paste")),
                                              entry(Action::SelectAll, i18n::tr("terminal.menu.select-all")), {.separator = true},
                                              entry(Action::SplitRight, i18n::tr("terminal.menu.split-right"), roomy), entry(Action::SplitDown, i18n::tr("terminal.menu.split-down"), roomy),
                                              entry(Action::SplitLeft, i18n::tr("terminal.menu.split-left"), roomy), entry(Action::SplitUp, i18n::tr("terminal.menu.split-up"), roomy),
                                              entry(Action::RotateSplit, i18n::tr("terminal.menu.rotate-split"), split != nullptr && m_split.split()),
                                              entry(Action::FullPane, fullPaneLabel(id), split != nullptr),
                                              {.separator = true}, entry(Action::Find, i18n::tr("terminal.find.title")),
                                              entry(Action::OpenLinks, i18n::tr("terminal.menu.open-links")),
                                              entry(Action::ClearScrollback, i18n::tr("terminal.menu.clear-scrollback")),
                                              entry(Action::ResetTerminal, i18n::tr("terminal.menu.reset")), {.separator = true},
                                              entry(Action::Preferences, i18n::tr("terminal.menu.preferences"))}) {
      entries.push_back(std::move(item));
    }
    m_window.openContextMenu(std::move(entries), sceneX, sceneY,
                             [this, id, link = std::move(link), linkPath = std::move(linkPath)](std::int32_t item) {
      if (item == kOpenLink) {
        openUri(*link);
        return;
      }
      if (item == kQuickLook) {
        m_window.exportHandle([this, path = *linkPath, alive = std::weak_ptr<bool>(m_alive)](const std::string& handle) {
          if (!alive.expired() && m_fileActions != nullptr) {
            m_fileActions->quickLook(path, handle);
          }
        });
        return;
      }
      if (item == kCopyLink) {
        if (TextClipboard* clipboard = Input::textClipboard(); clipboard != nullptr) {
          clipboard->setClipboardText(*link);
        }
        return;
      }
      const auto action = static_cast<Action>(item);
      if (TerminalView* target = terminalOf(id); target != nullptr && target->runAction(action)) {
        return;
      }
      if (action == Action::FullPane) {
        apply(session_event::Show{id}); // the pane under the pointer, not the one with the keyboard
      }
      runAction(action);
    });
  }

  void TerminalWindow::openRowMenu(std::uint64_t id, float sceneX, float sceneY) {
    const Keybindings& keys = m_settings.settings().keys;
    enum : std::int32_t {
      kSplit = 1, kLeave, kRename, kDuplicate, kMoveToWindow, kShowScrollback, kSaveScrollback, kSecureEntry, kCloseOthers, kClose, kFull,
      kMoveTo = 100 // + index into the other windows
    };
    const bool others = m_sessions.sessions().size() > 1;
    const bool member = m_sessions.splitOf(id) != nullptr;
    const bool canSplit = canJoinShown(id);
    std::vector<ContextMenuControlEntry> entries{{.id = kSplit, .label = i18n::tr("terminal.session.split-with-current"), .enabled = canSplit}};
    if (member) {
      entries.push_back({.id = kFull,
                         .label = fullPaneLabel(id),
                         .shortcut = keys.label(Action::FullPane)});
      entries.push_back({.id = kLeave, .label = i18n::tr("terminal.session.leave-split")});
    }
    entries.push_back({.id = kRename, .label = i18n::tr("terminal.session.rename")});
    entries.push_back({.id = kDuplicate, .label = i18n::tr("terminal.session.duplicate")});
    std::vector<std::uint32_t> targets;
    ContextMenuControlEntry move{.label = i18n::tr("terminal.session.move-menu"), .hasSubmenu = true};
    move.children.push_back({.id = kMoveToWindow, .label = i18n::tr("terminal.session.move-to-window"), .enabled = others});
    for (const TerminalWindow* window : m_windows ? m_windows() : std::vector<TerminalWindow*>{}) {
      if (window == this) continue;
      if (targets.empty()) move.children.push_back({.separator = true});
      move.children.push_back({.id = kMoveTo + static_cast<std::int32_t>(targets.size()), .label = window->windowName()});
      targets.push_back(window->windowId());
    }
    move.enabled = others || !targets.empty();
    entries.push_back(std::move(move));
    entries.push_back({.separator = true});
    const bool terminal = terminalOf(id) != nullptr;
    entries.push_back({.id = kShowScrollback, .label = i18n::tr("terminal.session.show-scrollback"), .shortcut = keys.label(Action::ShowScrollback), .enabled = terminal});
    entries.push_back({.id = kSaveScrollback, .label = i18n::tr("terminal.session.save-scrollback"), .enabled = terminal});
    entries.push_back({.separator = true});
    entries.push_back({.id = kSecureEntry, .label = i18n::tr("terminal.session.secure-entry"), .shortcut = keys.label(Action::SecureEntry),
                       .checkmark = true, .toggleState = m_secureEntry ? 1 : 0});
    entries.push_back({.separator = true});
    entries.push_back({.id = kCloseOthers, .label = i18n::tr("terminal.session.close-others"), .enabled = others});
    entries.push_back({.id = kClose, .label = i18n::tr("terminal.common.close"), .shortcut = keys.label(Action::CloseSession), .danger = true});
    m_window.openContextMenu(std::move(entries), sceneX, sceneY, [this, id, targets = std::move(targets)](std::int32_t item) {
                               if (item >= kMoveTo && static_cast<std::size_t>(item - kMoveTo) < targets.size()) {
                                 moveToWindow(id, targets[static_cast<std::size_t>(item - kMoveTo)]);
                                 return;
                               }
                               switch (item) {
                               case kSplit: joinShown(id); break;
                               case kFull:
                                 apply(session_event::Show{id});
                                 toggleFullPane();
                                 break;
                               case kLeave: apply(session_event::Leave{id}); break;
                               case kRename: renameSession(id); break;
                               case kDuplicate: duplicateSession(id); break;
                               case kMoveToWindow: moveToNewWindow(id); break;
                               case kShowScrollback: showScrollback(id); break;
                               case kSaveScrollback: saveScrollback(id); break;
                               case kSecureEntry: toggleSecureEntry(); break;
                               case kCloseOthers: {
                                 std::vector<std::uint64_t> ids;
                                 for (const SessionInfo& session : m_sessions.sessions()) {
                                   if (session.id != id) {
                                     ids.push_back(session.id);
                                   }
                                 }
                                 askClose(std::move(ids));
                                 break;
                               }
                               case kClose: askClose({id}); break;
                               default: break;
                               }
                             });
  }

  void TerminalWindow::renameSession(std::uint64_t id) {
    const auto it = std::ranges::find(m_rows, id, &std::pair<std::uint64_t, StatusRow*>::first);
    const SessionInfo* session = m_sessions.find(id);
    if (it == m_rows.end() || session == nullptr) {
      return;
    }
    if (m_rail) {
      renameInSheet(i18n::tr("terminal.rename.title"), i18n::tr("terminal.rename.placeholder"), rowData(*session).name,
                    [this, id](std::string name) { apply(session_event::Rename{id, std::move(name)}); });
      return;
    }
    // An empty name gives the row its automatic name (cwd or agent title) back.
    it->second->beginRename(rowData(*session).name, [this, id](std::optional<std::string> name) {
      if (name) {
        apply(session_event::Rename{id, std::move(*name)});
      }
      focusGrid();
    });
    m_window.input().setFocus(it->second->renameArea());
    m_window.invalidate();
  }

  TerminalView* TerminalWindow::terminalOf(std::uint64_t id) {
    const auto it = std::ranges::find(m_views, id, &Session::id);
    return it != m_views.end() ? it->view->terminal() : nullptr;
  }

  void TerminalWindow::focusSession(std::uint64_t id) {
    apply(session_event::Show{id});
    m_window.activate(m_window.activationToken());
  }

  void TerminalWindow::closeSession(std::uint64_t id) {
    recordClose({id});
    apply(session_event::Close{id});
  }

  void TerminalWindow::renameSession(std::uint64_t id, std::string name) {
    apply(session_event::Rename{id, std::move(name)});
  }

  void TerminalWindow::showScrollback(std::uint64_t id) {
    TerminalView* view = terminalOf(id);
    if (view == nullptr) {
      return;
    }
    const SessionInfo* source = m_sessions.find(id);
    std::string name = source != nullptr ? rowData(*source).name : std::string();
    if (name.empty()) {
      name = i18n::tr("terminal.window.untitled");
    }
    const std::string title = i18n::tr("terminal.session.scrollback-title", "name", name);
    std::string prompt;
    for (char c : i18n::tr("terminal.session.scrollback-prompt", "title", title)) {
      if (std::string_view("\\%?:.").contains(c)) {
        prompt += '\\';
      }
      prompt += static_cast<unsigned char>(c) < 0x20 || c == '\x7f' ? ' ' : c;
    }
    const std::string text = view->scrollbackText();
    const std::string runtime = xdg::runtimeDir();
    std::string path = (runtime.empty() ? std::string("/tmp") : runtime) + "/andromeda-scrollback-XXXXXX";
    const int fd = mkstemp(path.data()); // 0600
    if (fd < 0) {
      kLog.warn("scrollback file: {}", std::strerror(errno));
      return;
    }
    for (std::size_t done = 0; done < text.size();) {
      const ssize_t n = ::write(fd, text.data() + done, text.size() - done);
      if (n < 0 && errno == EINTR) {
        continue;
      }
      if (n <= 0) {
        break;
      }
      done += static_cast<std::size_t>(n);
    }
    ::close(fd);
    const auto pager = openSession(NewShell{
        .cwd = view->cwd(),
        .argv = sys::shellArgv(R"(trap 'rm -f "$1"' EXIT HUP TERM
if [ -n "$PAGER" ]; then
  $PAGER "$1"
  exit $?
fi
export LESSCHARSET=utf-8
if less --version 2>/dev/null | awk 'NR == 1 {ok = ($2 + 0 >= 643)} END {exit !ok}'; then
  # Disambiguate Escape from the prefix of arrows and keypad Enter while less owns the alternate screen.
  # Ctrl keys then arrive as CSI u too, so less's default Ctrl commands are bound in that form.
  export LESS_TERMCAP_ti=$(printf '\033[?1049h\033[>1u')
  export LESS_TERMCAP_te=$(printf '\033[<u\033[?1049l')
  less +G -P "s$2" --lesskey-content='#command
\e[27u quit
\e[101\;5u forw-line
\e[110\;5u forw-line
\e[121\;5u back-line
\e[107\;5u back-line
\e[112\;5u back-line
\e[100\;5u forw-scroll
\e[117\;5u back-scroll
\e[102\;5u forw-screen
\e[118\;5u forw-screen
\e[98\;5u back-screen
\e[114\;5u repaint
\e[108\;5u repaint
\e[103\;5u status
#line-edit
\e[27u abort
\e[99\;5u abort
\e[103\;5u abort' "$1"
else
  less +G -P "s$2" "$1"
fi)", {path, prompt})});
    apply(session_event::Rename{pager, title});
  }

  void TerminalWindow::saveScrollback(std::uint64_t id) {
    TerminalView* view = terminalOf(id);
    if (view == nullptr || !m_chooseSaveFile) {
      return;
    }
    m_chooseSaveFile("scrollback.txt", [text = view->scrollbackText()](std::optional<std::filesystem::path> path) {
      if (!path) {
        return;
      }
      andromeda::writeFileAsync(*path, text, {}, [file = path->string()](bool ok) {
        if (!ok) {
          kLog.warn("cannot save scrollback to {}", file);
        }
      });
    });
  }

  void TerminalWindow::duplicateSession(std::uint64_t id) {
    const SessionInfo* session = m_sessions.find(id);
    if (session == nullptr) {
      return;
    }
    if (session->kind == SessionKind::Agent) {
      const auto it = std::ranges::find(m_views, id, &Session::id);
      const AgentView* agent = it != m_views.end() ? it->view->agent() : nullptr;
      openSession(NewAgent{.kind = agent != nullptr ? agent->kind() : defaultAgentKind(), .cwd = session->cwd});
    } else {
      const TerminalView* view = terminalOf(id); // the row's cwd is the shown form (~/…), not a path
      openSession(NewShell{view != nullptr ? view->cwd() : std::string()});
    }
  }

  bool TerminalWindow::runsCommand(const SessionInfo& session) const {
    if (std::holds_alternative<CommandRunning>(session.command)) {
      return true;
    }
    const auto it = std::ranges::find(m_views, session.id, &Session::id);
    TerminalView* terminal = it != m_views.end() ? it->view->terminal() : nullptr;
    return terminal != nullptr && terminal->runsUnmarkedJob();
  }

  // The rail's icon rows have no room for a name field: rename in a sheet.
  std::string TerminalWindow::windowName() const {
    if (m_name) return *m_name;
    const auto id = m_sessions.shown();
    const SessionInfo* session = id ? m_sessions.find(*id) : nullptr;
    return session != nullptr ? rowData(*session).name : std::string(i18n::tr("terminal.window.untitled"));
  }

  void TerminalWindow::renameWindow(std::string name) {
    std::optional<std::string> named = name.empty() ? std::nullopt : std::optional(std::move(name));
    if (named == m_name) return;
    m_name = std::move(named);
    syncName();
    if (m_layoutChanged) m_layoutChanged();
  }

  void TerminalWindow::syncName() {
    if (std::string name = windowName(); name != m_publishedName) {
      m_publishedName = std::move(name);
      if (m_nameChanged) m_nameChanged();
    }
  }

  void TerminalWindow::renameWindowInSheet() {
    renameInSheet(i18n::tr("terminal.rename.window-title"), i18n::tr("terminal.rename.window-placeholder"), m_name.value_or(""),
                  [this](std::string name) { renameWindow(std::move(name)); });
  }

  void TerminalWindow::renameInSheet(std::string_view title, std::string_view placeholder, const std::string& name,
                                     std::function<void(std::string)> done) {
    auto text = std::make_shared<std::string>(name);
    const auto commit = [this, done = std::move(done), text] {
      m_window.dismissSheet();
      done(*text);
      focusGrid();
    };
    m_window.presentSheet(
        [this, text, commit, title = std::string(title), placeholder = std::string(placeholder)](float s) {
          auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * s, .padding = Tokens::spaceP20 * s,
                                 .width = Tokens::componentTerminalFindWidth * s});
          box->addChild(ui::label({.text = title,
                                   .fontSize = Tokens::typeTitle3.size * s,
                                   .fontWeight = FontWeight::SemiBold,
                                   .color = colorSpecFromRole(ColorRole::Label1)}));
          box->addChild(ui::input({.value = *text,
                                   .placeholder = placeholder,
                                   .onChange = [text](const std::string& value) { *text = value; },
                                   .onSubmit = [commit](const std::string&) { commit(); },
                                   .configure = [this](Input& field) {
                                     field.selectAll();
                                     m_window.input().setFocus(field.inputArea());
                                   }}));
          auto buttons = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .gap = Tokens::spaceP8 * s});
          buttons->addChild(ui::button({.text = std::string(i18n::tr("terminal.common.cancel")),
                                        .fontSize = Tokens::typeBody.size * s,
                                        .variant = ButtonVariant::Default,
                                        .onClick = [this] {
                                          m_window.dismissSheet();
                                          focusGrid();
                                        }}));
          buttons->addChild(ui::button({.text = std::string(i18n::tr("terminal.session.rename")),
                                        .fontSize = Tokens::typeBody.size * s,
                                        .variant = ButtonVariant::Primary,
                                        .onClick = commit}));
          box->addChild(std::move(buttons));
          return box;
        },
        [this] {
          m_window.dismissSheet();
          focusGrid();
        });
  }

  void TerminalWindow::askClipboardRead(std::function<void(bool)> decide) {
    // Dismissing the sheet denies: the session asks only once.
    auto answer = std::make_shared<std::function<void(bool)>>(std::move(decide));
    const auto choose = [this, answer](bool allow) {
      m_window.dismissSheet();
      if (*answer) {
        std::exchange(*answer, nullptr)(allow);
      }
    };
    m_window.presentAlert({.title = i18n::tr("terminal.clipboard.title"),
                           .body = i18n::tr("terminal.clipboard.body"),
                           .buttons = {{.text = i18n::tr("terminal.clipboard.deny"), .onClick = [choose] { choose(false); }},
                                       {.text = i18n::tr("terminal.clipboard.allow"), .variant = ButtonVariant::Primary,
                                        .onClick = [choose] { choose(true); }}}},
                          [choose] { choose(false); });
  }

  void TerminalWindow::askClose(std::vector<std::uint64_t> ids, bool window) {
    const auto close = [this](const std::vector<std::uint64_t>& targets) {
      recordClose(targets);
      for (const std::uint64_t target : targets) {
        apply(session_event::Close{target});
      }
    };
    std::size_t running = 0;
    std::string commands;
    for (const auto target : ids) {
      const SessionInfo* session = m_sessions.find(target);
      if (session == nullptr || !runsCommand(*session)) {
        continue;
      }
      if (++running > 3) {
        continue;
      }
      const auto* job = std::get_if<CommandRunning>(&session->command);
      std::string name;
      if (job != nullptr && !m_secureEntry && !m_secretSessions.contains(target)) {
        const std::string_view command = job->command;
        const auto line = command.substr(0, command.find_first_of("\r\n"));
        name = StringUtils::truncateUtf8CodePoints(line, 28);
        if (!name.empty() && name.size() < command.size()) {
          name += "…";
        }
      }
      if (!commands.empty()) {
        commands += ", ";
      }
      commands += name.empty() ? i18n::tr("terminal.close.command") : name;
    }
    if (running == 0) {
      close(ids);
      return;
    }
    if (running > 3) {
      commands = i18n::tr("terminal.close.more", "commands", commands, "count", running - 3);
    }
    const bool one = ids.size() == 1;
    m_window.presentAlert(
        {.title = window ? std::string(i18n::tr("terminal.close.window-title"))
                  : one  ? std::string(i18n::tr("terminal.close.session-title"))
                         : i18n::tr("terminal.close.sessions-title", "count", ids.size()),
         .body = i18n::tr(running == 1 ? "terminal.close.one-running" : "terminal.close.many-running",
                          "commands", commands),
         .buttons = {{.text = i18n::tr("terminal.common.cancel"), .onClick = [this] { m_window.dismissSheet(); }},
                     {.text = i18n::tr("terminal.common.close"), .variant = ButtonVariant::Destructive,
                      .onClick =
                          [this, ids, close] {
                            m_window.dismissSheet();
                            close(ids);
                          }}},
         .defaultIndex = 1},
        [this] { m_window.dismissSheet(); });
  }

  void TerminalWindow::askPaste(const std::string& text, std::function<void(bool)> answer) {
    const auto answerOnce = [answer = std::make_shared<std::function<void(bool)>>(std::move(answer))](bool confirmed) {
      if (auto callback = std::exchange(*answer, {})) callback(confirmed);
    };
    const auto lines = pasteLineCount(text);
    // Paste is the default, so Enter pastes; Tab reaches Cancel and Escape cancels.
    m_window.presentAlert({.title = lines == 1 ? std::string(i18n::tr("terminal.paste.title-one"))
                                               : i18n::tr("terminal.paste.title-many", "count", lines),
                           .body = i18n::tr("terminal.paste.body"),
                           .excerpt = text.substr(0, 400),
                           .buttons = {{.text = i18n::tr("terminal.common.cancel"), .onClick = [this, answerOnce] { m_window.dismissSheet(); answerOnce(false); }},
                                       {.text = i18n::tr("terminal.menu.paste"), .variant = ButtonVariant::Destructive,
                                        .onClick =
                                            [this, answerOnce] {
                                              m_window.dismissSheet();
                                              answerOnce(true);
                                            }}},
                           .defaultIndex = 1},
                          [this, answerOnce] { m_window.dismissSheet(); answerOnce(false); });
  }

  void TerminalWindow::syncTitle() {
    syncName();
    const auto id = m_sessions.shown();
    const SessionInfo* session = id ? m_sessions.find(*id) : nullptr;
    if (session == nullptr) {
      return;
    }
    if (!session->name.empty() || !session->title.empty()) {
      m_window.setTitle(session->name.empty() ? session->title : session->name);
    } else if (session->kind == SessionKind::Agent) {
      ContentView* view = shownView();
      const agent::Session* model = view != nullptr && view->agent() != nullptr ? view->agent()->session() : nullptr;
      m_window.setTitle(model != nullptr && !model->title().empty() ? model->title() : std::string(i18n::tr("terminal.session.new")));
    } else if (!session->cwd.empty()) {
      m_window.setTitle(session->cwd);
    }
  }

  // The agent works in the shown session's directory; the sidebar keeps it with ~ for $HOME.
  agent::Kind TerminalWindow::defaultAgentKind() {
    if (ContentView* shown = shownView(); shown != nullptr && shown->agent() != nullptr) {
      return shown->agent()->kind();
    }
    const auto kinds = agent::kinds();
    const auto it = std::ranges::find_if(kinds, [](const agent::KindInfo& k) { return agent::installed(k.kind); });
    return it != kinds.end() ? it->kind : agent::Kind::Claude;
  }

  void TerminalWindow::openAgentHere(agent::Kind kind) {
    const SessionInfo* shown = m_sessions.shown() ? m_sessions.find(*m_sessions.shown()) : nullptr;
    std::string cwd = shown != nullptr ? shown->cwd : std::string();
    if (cwd.starts_with("~")) {
      cwd = homeDir() + cwd.substr(1);
    }
    openSession(NewAgent{.kind = kind, .cwd = cwd});
  }

  void TerminalWindow::openNewMenu() {
    if (m_newButton == nullptr) {
      return;
    }
    const Keybindings& keys = m_settings.settings().keys;
    enum : std::int32_t { kShell = 1, kWindow, kAgent }; // kAgent + Kind: one item per installed kind
    float x = 0.0F;
    float y = 0.0F;
    Node::absolutePosition(m_newButton, x, y);
    const agent::Kind shortcutKind = defaultAgentKind();
    std::vector<ContextMenuControlEntry> items{{.id = kShell, .label = i18n::tr("terminal.session.new"), .shortcut = keys.label(Action::NewSession), .glyph = "prompt"}};
    for (const agent::KindInfo& kind : agent::kinds()) {
      if (agent::installed(kind.kind) || kind.kind == shortcutKind) {
        items.push_back({.id = kAgent + static_cast<std::int32_t>(kind.kind), .label = i18n::tr("terminal.session.new-agent", "name", kind.name),
                         .shortcut = kind.kind == shortcutKind ? keys.label(Action::NewAgent) : std::string(), .glyph = "robot"});
      }
    }
    items.push_back({.id = kWindow, .label = i18n::tr("terminal.window.new"), .shortcut = keys.label(Action::NewWindow), .glyph = "app-window"});
    m_window.openContextMenu(std::move(items),
                             x, y + m_newButton->height(),
                             [this, alive = std::weak_ptr<bool>(m_alive)](std::int32_t id) {
                               if (alive.expired()) {
                                 return;
                               }
                               switch (id) {
                                 case kShell: openSession(NewShell{}); break;
                                 case kWindow: m_newWindow(m_window.activationToken(), {NewShell{}}); break;
                                 default:
                                   if (id >= kAgent && id < kAgent + static_cast<std::int32_t>(agent::kKindCount)) {
                                     openAgentHere(static_cast<agent::Kind>(id - kAgent));
                                   }
                                   break;
                               }
                             }, AppWindow::ContextMenuOrigin::Button);
  }

  // The shown agent session's pills fill the title band while find is closed; other sessions leave it empty.
  void TerminalWindow::syncAgentBar() {
    if (m_agentBar == nullptr) {
      return;
    }
    // An agent session's title is its first prompt (or the agent's session title).
    syncTitle();
    m_window.updateInPlace([this](Renderer& /*renderer*/) {
      syncBackToPanes();
      fillAgentBar();
      m_agentBar->markLayoutDirty();
    });
  }

  void TerminalWindow::fillAgentBar() {
    while (!m_agentBar->children().empty()) {
      m_agentBar->removeChild(m_agentBar->children().back().get());
    }
    m_bandStatus = nullptr;
    m_agentBar->setParticipatesInLayout(!m_findOpen); // the find bar takes the whole slot
    ContentView* shown = shownView();
    AgentView* view = shown != nullptr ? shown->agent() : nullptr;
    if (view == nullptr || m_findOpen) {
      m_agentTick.stop();
      return;
    }
    if (!view->ticking()) {
      m_agentTick.stop();
    } else if (!m_agentTick.active()) {
      m_agentTick.startRepeating(m_window.shownTimers(), std::chrono::seconds(1), [this] {
        ContentView* now = shownView();
        if (AgentView* agent = now != nullptr ? now->agent() : nullptr; agent != nullptr) {
          if (m_bandStatus != nullptr) {
            m_bandStatus->setText(agent->statusText());
          }
          agent->tick();
          m_window.invalidate();
        }
      });
    }
    const std::uint64_t key = view->key();
    m_agentBar->addChild(view->band(m_window.uiScale(), [this, key](const Node* anchor) {
      if (AgentView* agent = agentView(key); agent != nullptr) {
        m_window.openPopover(anchor, 360.0F, agent->planHeight(), [this, key](float scale) -> std::unique_ptr<Node> {
          AgentView* open = agentView(key);
          return open != nullptr ? open->planList(scale) : ui::column({});
        });
      }
    }, &m_bandStatus));
  }

  AgentView* TerminalWindow::agentView(std::uint64_t key) {
    for (Session& session : m_views) {
      if (AgentView* view = session.view->agent(); view != nullptr && view->key() == key) {
        return view;
      }
    }
    return nullptr;
  }

  void TerminalWindow::agentChanged(std::uint64_t key) {
    for (Session& session : m_views) {
      if (AgentView* view = session.view->agent(); view != nullptr && view->key() == key) {
        view->changed();
        if (m_sessions.shown() == session.id) {
          syncAgentBar();
        }
        refreshRows();
        m_window.invalidate();
        return;
      }
    }
  }

  StatusRow::Data TerminalWindow::rowData(const SessionInfo& session) const {
    const std::string& place = session.host.empty() ? session.cwd : session.host;
    StatusRow::Data data{.name = session.name.empty() ? place : session.name,
                         .unseen = session.seen == Seen::Unseen,
                         .selected = session.id == m_rowSelected};
    if (session.kind == SessionKind::Agent) {
      const auto it = std::ranges::find(m_views, session.id, &Session::id);
      const agent::Session* model = it != m_views.end() && it->view->agent() != nullptr ? it->view->agent()->session() : nullptr;
      const agent::RowStatus status = model != nullptr ? model->rowStatus() : agent::RowStatus::Failed;
      data.symbol = "robot";
      switch (status) {
        case agent::RowStatus::Starting: data.status = "starting"; break;
        case agent::RowStatus::Ready: data.status = "ready"; break;
        case agent::RowStatus::Working:
          data.spinning = true;
          data.status = it->view->agent()->activity();
          break;
        case agent::RowStatus::NeedsPermission:
          data.symbol = "hand-stop";
          data.status = "needs permission";
          break;
        case agent::RowStatus::Done: data.status = "done"; break;
        case agent::RowStatus::Declined:
          data.symbol = "ban";
          data.status = "declined";
          break;
        case agent::RowStatus::Limited: data.status = "stopped at a limit"; break;
        case agent::RowStatus::Stopped: data.status = "stopped by you"; break;
        case agent::RowStatus::Failed:
          data.symbol = "alert-circle";
          data.symbolDanger = true;
          data.status = "failed";
          if (model != nullptr) {
            const auto& entries = model->entries();
            const auto stop = std::find_if(entries.rbegin(), entries.rend(),
                                           [](const agent::Entry& e) { return std::holds_alternative<agent::Stop>(e); });
            if (stop != entries.rend() && std::get<agent::Stop>(*stop).exitCode) {
              data.status += " \u00b7 agent exited " + std::to_string(*std::get<agent::Stop>(*stop).exitCode);
            }
          }
          break;
      }
      if (model != nullptr && !model->title().empty()) {
        data.name = model->title();
      }
      return data;
    }
    // The ssh or container command runs for the whole remote session: the row names the place, not that command.
    if (session.kind == SessionKind::Ssh || session.kind == SessionKind::Container) {
      data.symbol = session.kind == SessionKind::Ssh ? "server" : "box";
      data.status = session.kind == SessionKind::Ssh ? "ssh" : "container";
    } else if (const auto* running = std::get_if<CommandRunning>(&session.command)) {
      // A quiet program (an editor, a pager, a sleep) is not loading work: no spinner and no frames (rulebook P21).
      // A shown session's grid already shows its output, so only sessions off screen spin.
      data.spinning = running->output == CommandOutput::Active && !std::ranges::contains(visiblePanes(), session.id);
      data.symbol = data.spinning ? "" : "player-play";
      data.status = withCommand("running", running->command);
    } else if (const auto* finished = std::get_if<CommandFinished>(&session.command)) {
      data.symbol = finished->failed() ? "alert-circle" : "circle-check";
      data.symbolDanger = finished->failed();
      // A success the user has seen gives line 2 back to the program title; a failure stays until the next command.
      if (finished->failed() || session.seen == Seen::Unseen || session.title.empty()) {
        data.status =
            withCommand(finished->failed() ? "exit " + std::to_string(*finished->exitCode) : "done", finished->command);
      }
    } else {
      switch (session.kind) {
        case SessionKind::Shell: data.symbol = "prompt"; break;
        case SessionKind::App: data.symbol = "app-window"; break;
        case SessionKind::Ssh:
        case SessionKind::Container: break;
        case SessionKind::Agent: data.symbol = "robot"; break;
      }
    }
    if (session.kind == SessionKind::App) {
      data.symbol = "app-window";
    }
    // Line 2 is status first (rulebook); a program title fills it only when no status shows.
    if (data.status.empty() && session.title != data.name) {
      data.status = session.title;
    }
    return data;
  }

  // Rows change in place.
  void TerminalWindow::refreshRows() {
    if (const std::uint64_t shown = m_sessions.shown().value_or(0); m_rowList != nullptr && shown != m_tintTarget) {
      m_tintTarget = shown;
      const auto it = std::ranges::find(m_rows, shown, &std::pair<std::uint64_t, StatusRow*>::first);
      // A split member's tint is its group's block.
      const auto* split = m_sessions.splitOf(shown);
      const auto group = split != nullptr ? std::ranges::find(m_groups, split->front(), &std::pair<std::uint64_t, Flex*>::first)
                                          : m_groups.end();
      Node* target = group != m_groups.end() ? static_cast<Node*>(group->second)
                     : it != m_rows.end()     ? static_cast<Node*>(it->second)
                                              : nullptr;
      // The label weight moves to the new row at half the tint's travel.
      m_rowList->setSelected(target, true, [this, shown] {
        m_rowSelected = shown;
        refreshRows();
        m_window.invalidate();
      });
    }
    const std::uint64_t focused = m_sessions.shown().value_or(0);
    for (const auto& [id, row] : m_rows) {
      const SessionInfo* session = m_sessions.find(id);
      if (session == nullptr) {
        continue;
      }
      StatusRow::Data data = rowData(*session);
      // A split member's row is one line; the shown split's focused member is a raised chip on the group's tint.
      if (m_sessions.splitOf(id) != nullptr) {
        data.status.clear();
        if (const auto view = std::ranges::find(m_views, id, &Session::id); id == focused && view != m_views.end()) {
          data.chip = view->view->surface();
        }
      }
      row->setData(data);
    }
    const SessionInfo* shown = m_sessions.shown() ? m_sessions.find(*m_sessions.shown()) : nullptr;
    StatusRow::Data data = shown != nullptr ? rowData(*shown) : StatusRow::Data{};
    const std::string state = shown != nullptr ? captionState(*shown, data.status) : std::string{};
    if (shown != nullptr) {
      lockSymbol(shown->id, data);
    }
    m_window.setCaption({.symbol = data.symbol, .state = state, .danger = data.symbolDanger, .spinning = data.spinning});
    if (refreshCards()) {
      m_window.updateInPlace([this](Renderer& renderer) {
        m_split.fitCaptions(renderer);
        m_contentSlot->markLayoutDirty();
      });
    }
    syncTitle();
  }

  void TerminalWindow::finishSearch() {
    m_filter.clear();
    if (m_search != nullptr) {
      m_search->setValue("");
    }
    applyFilter();
    focusGrid();
    m_window.invalidate();
  }

  void TerminalWindow::setFilter(const std::string& text) {
    m_filter.set(text);
    applyFilter();
    m_window.invalidate();
  }

  // In place, not by rebuild: a rebuild would take the keys from the search field.
  void TerminalWindow::applyFilter() {
    for (const auto& [id, row] : m_rows) {
      const SessionInfo* session = m_sessions.find(id);
      const bool visible = session != nullptr && m_filter.matches(*session);
      row->setVisible(visible);
      row->setParticipatesInLayout(visible);
    }
    for (const auto& [held, row] : m_unheldRows) {
      SessionInfo shown;
      shown.name = held.program;
      shown.cwd = held.cwd;
      const bool visible = m_filter.matches(shown);
      row->setVisible(visible);
      row->setParticipatesInLayout(visible);
    }
    if (m_rowList != nullptr) {
      m_rowList->markLayoutDirty();
    }
  }

  void TerminalWindow::openFirstMatch() {
    for (const SessionInfo& session : m_sessions.sessions()) {
      if (m_filter.matches(session)) {
        apply(session_event::Show{session.id});
        break;
      }
    }
    finishSearch();
  }

  void TerminalWindow::focusGrid() {
    // A sheet is modal: a rebuild under it (a sheet handing over to the next) leaves its keys with it.
    if (m_window.hasSheet()) {
      return;
    }
    if (ContentView* view = shownView(); view != nullptr && view->focusArea() != nullptr) {
      m_window.input().setFocus(view->focusArea());
    }
  }

  void TerminalWindow::openFind() {
    if (m_findBar == nullptr || m_findInput == nullptr || shownTerminal() == nullptr) {
      return;
    }
    m_findOpen = true;
    m_findBar->setVisible(true);
    m_findBar->setParticipatesInLayout(true);
    m_window.setHeaderSearchMode(true);
    syncAgentBar();
    m_window.input().setFocus(m_findInput->inputArea());
    if (TerminalView* view = shownTerminal(); view != nullptr && !m_findQuery.empty()) {
      view->setFindQuery(m_findQuery, m_findOptions);
    }
  }

  void TerminalWindow::toggleFindOption(bool regex) {
    bool& option = regex ? m_findOptions.regex : m_findOptions.matchCase;
    option = !option;
    if (Button* button = m_findToggles[regex ? 1 : 0]; button != nullptr) {
      button->setSelected(option);
    }
    if (TerminalView* view = shownTerminal(); view != nullptr && !m_findQuery.empty()) {
      view->setFindQuery(m_findQuery, m_findOptions);
    }
  }

  void TerminalWindow::closeFind() {
    m_findOpen = false;
    for (Session& session : m_views) {
      if (TerminalView* terminal = session.view->terminal(); terminal != nullptr) {
        terminal->closeFind();
      }
    }
    if (m_findBar != nullptr) {
      m_findBar->setVisible(false);
      m_findBar->setParticipatesInLayout(false);
    }
    m_window.setHeaderSearchMode(false);
    syncAgentBar();
    focusGrid();
  }

  std::vector<desk::palette::Item>
  TerminalWindow::paletteItems(PaletteTarget target, std::unordered_map<std::string, std::function<void()>>& runs) {
    std::vector<desk::palette::Item> items;
    const std::uint64_t shown = m_sessions.shown().value_or(0);
    const auto sessionItem = [&](TerminalWindow& window, std::uint64_t id, std::string trailing) {
      const SessionInfo* info = window.m_sessions.find(id);
      const StatusRow::Data data = window.rowData(*info);
      items.push_back({.kind = desk::palette::Kind::Session, .id = std::format("session:{}", id), .label = data.name,
                       .sub = data.status, .trailing = std::move(trailing),
                       .glyph = data.spinning ? std::string("loader") : data.symbol, .danger = data.symbolDanger});
      return items.back().id;
    };
    if (target != PaletteTarget::Any) {
      const std::uint32_t edge = target == PaletteTarget::SplitWithLeft    ? andromeda::tiling::EdgeLeft
                                 : target == PaletteTarget::SplitWithRight ? andromeda::tiling::EdgeRight
                                 : target == PaletteTarget::SplitWithUp    ? andromeda::tiling::EdgeTop
                                 : target == PaletteTarget::SplitWithDown  ? andromeda::tiling::EdgeBottom
                                                                           : 0U;
      for (const std::uint64_t id : sidebarOrder()) {
        if (canJoinShown(id)) {
          runs[sessionItem(*this, id, {})] = [this, id, edge] { joinShown(id, edge); };
        }
      }
      return items;
    }
    const std::vector<TerminalWindow*> windows = m_windows ? m_windows() : std::vector<TerminalWindow*>{this};
    for (std::size_t n = 0; n < windows.size(); ++n) {
      TerminalWindow* window = windows[n];
      for (const std::uint64_t id : window->sidebarOrder()) {
        std::string trailing = window != this ? std::format("window {}", n + 1) : id == shown ? "this pane" : "";
        runs[sessionItem(*window, id, std::move(trailing))] = [window, id] { window->focusSession(id); };
      }
    }
    const Keybindings& keys = m_settings.settings().keys;
    const auto addAction = [&](std::string id, std::string label, std::vector<std::string> caps, std::string off,
                               std::function<void()> run) {
      items.push_back({.kind = desk::palette::Kind::Action, .id = id, .label = std::move(label), .keys = std::move(caps),
                       .off = std::move(off), .glyph = "player-play"});
      runs[std::move(id)] = std::move(run);
    };
    constexpr std::string_view kCapSeparator = "\x1f";
    for (const ActionInfo& info : actionTable()) {
      const Action action = info.action;
      if (action == Action::CommandPalette ||
          (static_cast<int>(action) >= static_cast<int>(Action::Session1) &&
           static_cast<int>(action) <= static_cast<int>(Action::Session9))) {
        continue;
      }
      std::vector<std::string> caps;
      for (const auto part : std::views::split(keys.label(action, kCapSeparator), kCapSeparator)) {
        caps.emplace_back(std::string_view(part));
      }
      const bool focus = action == Action::FocusLeft || action == Action::FocusRight || action == Action::FocusUp ||
                         action == Action::FocusDown || action == Action::ResizeSplitLeft || action == Action::ResizeSplitRight
                         || action == Action::ResizeSplitUp || action == Action::ResizeSplitDown || action == Action::RotateSplit;
      const bool opensSplit = action == Action::SplitRight || action == Action::SplitDown || action == Action::SplitLeft ||
                              action == Action::SplitUp;
      std::string off;
      // A move of the focus first makes room for the other panes (focusPane).
      const bool leavesFull = (action == Action::FocusLeft || action == Action::FocusRight || action == Action::FocusUp ||
                               action == Action::FocusDown) && visiblePanes() != m_sessions.visible();
      if (focus && !m_split.split() && !leavesFull) {
        off = i18n::tr("terminal.palette.not-in-split");
      } else if (action == Action::ReopenClosed && !(m_anyClosed && m_anyClosed())) {
        off = i18n::tr("terminal.palette.nothing-closed");
      } else if (opensSplit && m_split.split() &&
                 m_sessions.splitOf(*m_sessions.shown())->size() >= kMaxPanes) {
        off = i18n::tr("terminal.palette.split-full");
      } else if (action == Action::Copy && (shownTerminal() == nullptr || !shownTerminal()->hasSelection())) {
        off = i18n::tr("terminal.palette.no-selection");
      }
      addAction(std::format("action:{}", info.name), std::string(info.label), std::move(caps), std::move(off), [this, action] {
                  if (TerminalView* view = shownTerminal(); view != nullptr && view->runAction(action)) {
                    return;
                  }
                  runAction(action);
                });
    }
    const bool others = m_sessions.sessions().size() > 1;
    const bool canSplit = std::ranges::any_of(sidebarOrder(), [this](std::uint64_t id) { return canJoinShown(id); });
    addAction("menu:split", i18n::tr("terminal.palette.split-with"), {}, canSplit ? "" : i18n::tr("terminal.palette.no-join"),
              [this] { openPalette(PaletteTarget::SplitWith); });
    for (const auto& [key, target] : {std::pair{"left", PaletteTarget::SplitWithLeft}, std::pair{"right", PaletteTarget::SplitWithRight},
                                      std::pair{"up", PaletteTarget::SplitWithUp}, std::pair{"down", PaletteTarget::SplitWithDown}}) {
      addAction(std::string("menu:split-") + key, i18n::tr(std::string("terminal.palette.split-with-") + key), {},
                canSplit ? "" : i18n::tr("terminal.palette.no-join"), [this, target] { openPalette(target); });
    }
    addAction("menu:leave", i18n::tr("terminal.session.leave-split"), {}, m_sessions.splitOf(shown) != nullptr ? "" : i18n::tr("terminal.palette.not-in-split"),
              [this, shown] { apply(session_event::Leave{shown}); });
    addAction("menu:rename", i18n::tr("terminal.palette.rename"), {}, "", [this, shown] { renameSession(shown); });
    addAction("menu:rename-window", i18n::tr("terminal.palette.rename-window"), {}, "", [this] { renameWindowInSheet(); });
    addAction("menu:duplicate", i18n::tr("terminal.palette.duplicate"), {}, "", [this, shown] { duplicateSession(shown); });
    addAction("menu:move", i18n::tr("terminal.session.move-to-window"), {}, others ? "" : i18n::tr("terminal.palette.only-one"),
              [this, shown] { moveToNewWindow(shown); });
    for (const TerminalWindow* window : m_windows ? m_windows() : std::vector<TerminalWindow*>{}) {
      if (window == this) continue;
      addAction(std::format("menu:move-to:{}", window->windowId()), i18n::tr("terminal.session.move-to", "name", window->windowName()), {}, "",
                [this, shown, target = window->windowId()] { moveToWindow(shown, target); });
    }
    addAction("menu:save", i18n::tr("terminal.session.save-scrollback"), {}, terminalOf(shown) != nullptr ? "" : i18n::tr("terminal.palette.not-terminal"),
              [this, shown] { saveScrollback(shown); });
    addAction("menu:close-others", i18n::tr("terminal.session.close-others"), {}, others ? "" : i18n::tr("terminal.palette.only-one"), [this, shown] {
      std::vector<std::uint64_t> ids;
      for (const SessionInfo& session : m_sessions.sessions()) {
        if (session.id != shown) {
          ids.push_back(session.id);
        }
      }
      askClose(std::move(ids));
    });
    const auto pack = [](const Color& c) {
      const auto byte = [](float v) { return static_cast<std::uint32_t>(std::lround(std::clamp(v, 0.0F, 1.0F) * 255.0F)); };
      return (byte(c.r) << 24U) | (byte(c.g) << 16U) | (byte(c.b) << 8U) | byte(c.a);
    };
    const std::string current = m_settings.settings().theme;
    for (const themes::ThemeChoice& choice : themes::themeChoices(m_settings.themes())) {
      const ThemePalette colours = themes::themePalette(choice.spec);
      std::string id = "theme:" + choice.id;
      items.push_back({.kind = desk::palette::Kind::Theme, .id = id, .label = choice.name,
                       .trailing = choice.id == current ? "current" : "",
                       .swatch = {pack(colours.view), pack(colours.accent), pack(colours.ansi[3])}});
      runs[std::move(id)] = [this, theme = choice.id] {
        Settings settings = m_settings.settings();
        settings.theme = theme;
        m_settings.update(settings);
      };
    }
    return items;
  }

  void TerminalWindow::openPalette(PaletteTarget target) {
    if (std::holds_alternative<PaletteOpen>(m_palette)) {
      closePalette();
      return;
    }
    if (m_contentSlot == nullptr || shownView() == nullptr) {
      return;
    }
    if (m_findOpen) {
      closeFind();
    }
    PaletteOpen open;
    std::vector<desk::palette::Item> items = paletteItems(target, open.runs);
    const bool any = target == PaletteTarget::Any;
    open.ui = std::make_shared<CommandPalette>(
        m_window.animations(), std::move(items), any && m_loadRecent ? m_loadRecent() : std::vector<std::string>{},
        CommandPalette::Host{
            .run =
                [this, any](const desk::palette::Item& item) {
                  auto* now = std::get_if<PaletteOpen>(&m_palette);
                  if (now == nullptr) {
                    return;
                  }
                  const auto it = now->runs.find(item.id);
                  if (it == now->runs.end()) {
                    return;
                  }
                  std::function<void()> run = std::move(it->second);
                  // Session ids are per run: a saved one could name another session after a restart.
                  if (any && item.kind != desk::palette::Kind::Session && m_loadRecent && m_saveRecent) {
                    std::vector<std::string> recent = m_loadRecent();
                    std::erase(recent, item.id);
                    recent.insert(recent.begin(), item.id);
                    recent.resize(std::min<std::size_t>(recent.size(), 10));
                    m_saveRecent(std::move(recent));
                  }
                  closePalette();
                  run();
                },
            .runNoMatch =
                [this](const std::string& query) {
                  closePalette();
                  const std::uint64_t id = openSession(NewShell{});
                  apply(session_event::Rename{id, query});
                },
            .noMatch =
                [](const std::string& query) {
                  return CommandPalette::NoMatch{.title = i18n::tr("terminal.palette.no-match", "query", query),
                                                 .hint = i18n::tr("terminal.palette.new-named", "query", query)};
                },
            .current =
                [this](const desk::palette::Item* item) {
                  auto* now = std::get_if<PaletteOpen>(&m_palette);
                  if (now == nullptr) {
                    return;
                  }
                  std::optional<std::string> preview;
                  if (item != nullptr && item->kind == desk::palette::Kind::Theme) {
                    preview = item->id.substr(std::string_view("theme:").size());
                  }
                  if (preview != now->preview) {
                    now->preview = std::move(preview);
                    applyViewSettings();
                  }
                },
            .close = [this] { closePalette(); },
            .relayout =
                [this] {
                  m_window.updateInPlace([this](Renderer& renderer) {
                    if (auto* now = std::get_if<PaletteOpen>(&m_palette); now != nullptr) {
                      now->root->layout(renderer);
                      now->ui->afterLayout(true);
                    }
                  });
                  m_window.invalidate();
                },
            .placeholder = i18n::tr("terminal.palette.placeholder"),
        });
    const float s = m_window.uiScale();
    const CommandPalette::Rect slot{0.0F, 0.0F, m_contentWidth, m_contentHeight};
    CommandPalette::Rect dim = slot;
    CommandPalette::Rect dock = slot;
    const std::uint64_t pane = m_split.focusedPane() != 0 ? m_split.focusedPane() : m_sessions.shown().value_or(0);
    if (const auto card = m_split.rect(pane)) {
      const PaneRect& r = *card;
      const float caption = Tokens::componentWindowCaption * s;
      dim = {r.x, r.y + caption, r.width, r.height - caption};
      if (r.width >= Tokens::componentCommandPaletteNarrow * s) {
        dock = {r.x, r.y, r.width, r.height};
      }
    }
    m_palette = std::move(open);
    m_window.updateInPlace([&](Renderer& renderer) {
      auto& now = std::get<PaletteOpen>(m_palette);
      auto root = now.ui->build(s, slot.width, slot.height, dim, dock);
      now.root = m_contentSlot->addChild(std::move(root));
      now.root->layout(renderer);
      now.ui->afterLayout(false);
      now.ui->grow();
    });
    m_window.input().setFocus(std::get<PaletteOpen>(m_palette).ui->focusArea());
    m_window.invalidate();
  }

  void TerminalWindow::closePalette(bool rootGone) {
    auto* open = std::get_if<PaletteOpen>(&m_palette);
    if (open == nullptr) {
      return;
    }
    PaletteOpen closing = std::move(*open);
    m_palette = PaletteClosed{};
    if (closing.preview) {
      applyViewSettings();
    }
    if (rootGone) {
      // Its nodes leave with the old slot later: they must not reach a freed palette.
      closing.ui->detach();
      DeferredCall::callLater([ui = closing.ui] {});
      return;
    }
    const bool focused = m_window.input().focusedArea() == closing.ui->focusArea();
    closing.ui->shrink([this, ui = closing.ui, root = closing.root, alive = std::weak_ptr<bool>(m_alive)] {
      // Later: the root's destructor cancels the animation that runs this.
      DeferredCall::callLater([this, ui, root, alive] {
        if (alive.expired() || m_contentSlot == nullptr) {
          return;
        }
        for (const auto& child : m_contentSlot->children()) {
          if (child.get() == root) {
            auto removed = m_contentSlot->removeChild(root);
            m_window.input().forgetDetached();
            break;
          }
        }
        m_window.invalidate();
      });
    });
    if (focused) {
      focusGrid();
    }
  }

  void TerminalWindow::openBrowse() {
    if (std::holds_alternative<BrowseOpen>(m_browse)) {
      closeBrowse();
      return;
    }
    TerminalView* view = shownTerminal();
    if (m_contentSlot == nullptr || view == nullptr) {
      return;
    }
    std::filesystem::path dir = view->cwd();
    if (dir.empty() || !dir.is_absolute()) {
      const char* home = std::getenv("HOME");
      dir = home != nullptr ? home : "/";
    }
    if (m_findOpen) {
      closeFind();
    }
    closePalette();
    const float s = m_window.uiScale();
    const BrowseView::Rect slot{0.0F, 0.0F, m_contentWidth, m_contentHeight};
    BrowseView::Rect area = slot;
    const std::uint64_t pane = m_split.focusedPane() != 0 ? m_split.focusedPane() : m_sessions.shown().value_or(0);
    if (const auto card = m_split.rect(pane)) {
      const PaneRect& r = *card;
      const float caption = Tokens::componentWindowCaption * s;
      area = {r.x, r.y + caption, r.width, r.height - caption};
    }
    BrowseOpen open;
    open.session = pane;
    open.ui = std::make_shared<BrowseView>(
        dir.lexically_normal(), m_thumbnails,
        BrowseView::Host{
            .run = [this](const browse::Effect& effect) { runBrowse(effect); },
            .promptIdle =
                [this, pane] {
                  for (Session& session : m_views) {
                    if (session.id == pane && session.view->terminal() != nullptr) {
                      return session.view->terminal()->atPrompt();
                    }
                  }
                  return false;
                },
            .relayout =
                [this] {
                  m_window.updateInPlace([this](Renderer& renderer) {
                    if (auto* now = std::get_if<BrowseOpen>(&m_browse); now != nullptr) {
                      now->root->layout(renderer);
                      now->ui->bind(renderer);
                    }
                  });
                  m_window.invalidate();
                },
            .focus = [this](InputArea* target) { m_window.input().setFocus(target); },
        });
    if (m_loadFolders) {
      std::vector<std::filesystem::path> folders;
      for (const std::string& folder : m_loadFolders()) {
        folders.emplace_back(folder);
      }
      open.ui->setFolders(std::move(folders));
    }
    if (view->remote()) {
      open.ui->refuse(i18n::tr("terminal.browse.remote"));
    }
    m_browse = std::move(open);
    m_window.updateInPlace([&](Renderer& renderer) {
      auto& now = std::get<BrowseOpen>(m_browse);
      now.root = m_contentSlot->addChild(now.ui->build(s, slot, area));
      now.root->layout(renderer);
      now.ui->bind(renderer);
    });
    m_window.input().setFocus(std::get<BrowseOpen>(m_browse).ui->focusArea());
    m_window.invalidate();
  }

  void TerminalWindow::closeBrowse(bool rootGone) {
    auto* open = std::get_if<BrowseOpen>(&m_browse);
    if (open == nullptr) {
      return;
    }
    BrowseOpen closing = std::move(*open);
    m_browse = BrowseClosed{};
    closing.ui->detach();
    if (rootGone) {
      // Its nodes leave with the old slot later: they must not reach a freed view.
      DeferredCall::callLater([ui = closing.ui] {});
      return;
    }
    const bool focused = m_window.input().focusedArea() == closing.ui->focusArea();
    closing.root->setVisible(false);
    // Later: a key handler of this view may still be on the stack.
    DeferredCall::callLater([this, ui = closing.ui, root = closing.root, alive = std::weak_ptr<bool>(m_alive)] {
      if (alive.expired() || m_contentSlot == nullptr) {
        return;
      }
      for (const auto& child : m_contentSlot->children()) {
        if (child.get() == root) {
          auto removed = m_contentSlot->removeChild(root);
          m_window.input().forgetDetached();
          break;
        }
      }
      m_window.invalidate();
    });
    if (focused) {
      focusGrid();
    }
    m_window.invalidate();
  }

  void TerminalWindow::runBrowse(const browse::Effect& effect) {
    const auto* open = std::get_if<BrowseOpen>(&m_browse);
    if (open == nullptr) {
      return;
    }
    TerminalView* shell = nullptr;
    for (Session& session : m_views) {
      if (session.id == open->session) {
        shell = session.view->terminal();
      }
    }
    // An operation's error shows in the mode while it is still open.
    const auto done = [this, alive = std::weak_ptr<bool>(m_alive)](const std::string& error) {
      if (alive.expired() || error.empty()) {
        return;
      }
      if (auto* now = std::get_if<BrowseOpen>(&m_browse); now != nullptr) {
        now->ui->hint(error);
      }
    };
    const auto noActions = [&] {
      open->ui->hint(i18n::tr("terminal.browse.needs-bus"));
    };
    if (const auto* cd = std::get_if<browse::effect::Cd>(&effect)) {
      if (shell != nullptr) {
        // Ctrl+E Ctrl+U clears a half-typed line; the leading space keeps the cd out of the history (ignorespace).
        shell->sendText("\x05\x15 cd -- " + StringUtils::shellQuote(cd->dir.string()) + "\r", false);
      }
    } else if (const auto* insert = std::get_if<browse::effect::Insert>(&effect)) {
      if (shell != nullptr) {
        std::string text;
        for (const auto& path : insert->paths) {
          text += StringUtils::shellQuote(path.string()) + " ";
        }
        shell->sendText(text, true);
      }
    } else if (const auto* file = std::get_if<browse::effect::Open>(&effect)) {
      openUri(fileUri(file->path.string()));
    } else if (const auto* show = std::get_if<browse::effect::ShowInFiles>(&effect)) {
      if (m_fileActions != nullptr) {
        m_fileActions->showInFiles(show->paths);
      } else {
        noActions();
      }
    } else if (const auto* copy = std::get_if<browse::effect::Copy>(&effect)) {
      m_fileActions != nullptr ? m_fileActions->copy(copy->paths, copy->dest, done) : noActions();
    } else if (const auto* move = std::get_if<browse::effect::Move>(&effect)) {
      m_fileActions != nullptr ? m_fileActions->move(move->paths, move->dest, done) : noActions();
    } else if (const auto* trash = std::get_if<browse::effect::Trash>(&effect)) {
      m_fileActions != nullptr ? m_fileActions->trash(trash->paths, done) : noActions();
    } else if (const auto* rename = std::get_if<browse::effect::Rename>(&effect)) {
      m_fileActions != nullptr ? m_fileActions->rename(rename->path, rename->name, done) : noActions();
    } else if (const auto* many = std::get_if<browse::effect::RenameMany>(&effect)) {
      m_fileActions != nullptr ? m_fileActions->renameMany(many->items, done) : noActions();
    } else if (std::holds_alternative<browse::effect::Close>(effect)) {
      closeBrowse();
    }
  }

  void TerminalWindow::setFindCount(std::size_t total, std::optional<std::size_t> current, FindError error) {
    if (m_findCount == nullptr) {
      return;
    }
    m_findCount->setText(m_findQuery.empty()                    ? std::string()
                         : error == FindError::InvalidPattern ? std::string(i18n::tr("terminal.find.invalid"))
                         : error == FindError::TooComplex     ? std::string(i18n::tr("terminal.find.too-complex"))
                         : total == 0                         ? std::string(i18n::tr("terminal.find.none"))
                         : current          ? i18n::tr("terminal.find.position", "current", *current, "total", total)
                                            : i18n::tr("terminal.find.matches", "count", total));
    for (Button* step : m_findSteps) {
      if (step != nullptr) {
        step->setEnabled(total > 0);
      }
    }
  }

  void TerminalWindow::registerDropTarget() {
    Toplevel* surface = m_window.surface();
    if (surface == nullptr || surface == m_dropSurface) {
      return;
    }
    const auto over = [this](float x, float y) {
      TerminalView* view = shownTerminal();
      return view != nullptr && view->focusArea() != nullptr && view->focusArea()->containsScenePoint(x, y) ? view : nullptr;
    };
    const bool registered = m_loop.display().setDropTarget(
        *surface, {std::string(kSessionMime), uri::kUriListMime, "text/plain;charset=utf-8", "text/plain"},
        {
            .enter =
                [this](const std::vector<std::string>& mimes) {
                  // Only a row this process carries; a drop back on its own window moves it only onto a bar item.
                  m_sessionOffer = s_dragOut.has_value() && std::ranges::contains(mimes, kSessionMime);
                  return true;
                },
            .motion = [this, over](float x, float y) -> std::uint32_t {
              // A row from any window of this app previews and lands as an in-window drag: pane edge, list place, bar.
              if (m_sessionOffer) {
                if (!s_dragOut) {
                  return DropNone; // the drag already ended at its source
                }
                rowDrag(s_dragOut->id, StatusRow::DragPhase::Move, x, y);
                return DropMove;
              }
              return over(x, y) != nullptr ? DropCopy : DropNone;
            },
            .leave =
                [this] {
                  if (std::exchange(m_sessionOffer, false) && s_dragOut) {
                    rowDrag(s_dragOut->id, StatusRow::DragPhase::Cancel, -1.0F, -1.0F);
                  }
                },
            .drop =
                [this, over](float x, float y, std::uint32_t, const std::string& mime, std::string data,
                             DropTarget::Done done) {
                  if (mime == kSessionMime) {
                    if (!std::exchange(m_sessionOffer, false) || !s_dragOut) return done(false);
                    if (!done.take()) return;
                    if (const auto result = rowDrag(s_dragOut->id, StatusRow::DragPhase::Drop, x, y, done)) {
                      done(*result);
                    }
                  } else if (TerminalView* view = over(x, y); view != nullptr) {
                    view->pasteDrop(mime, data, std::move(done));
                  } else {
                    done(false);
                  }
                },
        });
    if (registered) {
      m_dropSurface = surface;
    }
  }

  TerminalWindow::~TerminalWindow() {
    m_alive.reset();
    if (m_dropSurface != nullptr && m_dropSurface == m_window.surface()) {
      m_loop.display().clearDropTarget(*m_dropSurface);
    }
    if (m_tickSurface != nullptr && m_tickSurface == m_window.surface()) {
      m_tickSurface->setFrameTickCallback(nullptr);
      m_tickSurface->setScaleChangedCallback(nullptr);
    }
  }

  void TerminalWindow::surfaceLost() {
    m_tickSurface = nullptr;
    m_dropSurface = nullptr; // the old surface died with its target
    // A row dragged between windows dies with the connection, and its finished callback never comes.
    s_dragOut.reset();
    m_sessionOffer = false;
    m_dragIcon.reset();
    m_dragImage.reset();
    m_bandStatus = nullptr;
    for (Session& session : m_views) {
      session.view->sceneDestroyed();
    }
  }

  void TerminalWindow::openUri(const std::string& uri) {
    // The opened app activates its window with this token; without one the compositor only marks it urgent.
    GError* error = nullptr;
    if (!app_launch::openUri(
            uri, [this](const std::string& appId) { return m_window.activationToken(appId); }, &error
        )) {
      kLog.warn("open {}: {}", uri, error != nullptr ? error->message : "?");
      g_clear_error(&error);
    }
  }

  SplitView::Callbacks TerminalWindow::splitCallbacks() {
    return {
        .splitOf = [this](std::uint64_t id) { return m_sessions.splitOf(id); },
        .content =
            [this](Renderer& renderer, std::uint64_t id, float width, float height) -> std::unique_ptr<Node> {
              const auto it = std::ranges::find(m_views, id, &Session::id);
              if (it == m_views.end()) {
                return std::make_unique<Node>();
              }
              Surface* surface = m_window.surface();
              const float deviceScale = surface != nullptr ? surface->effectiveBufferScale() : 1.0F;
              return it->view->build(renderer, m_window.uiScale(), deviceScale, width, height);
            },
        .caption =
            [this](std::uint64_t id) {
              const float s = m_window.uiScale();
              CaptionLead& lead = m_captionLeads[id];
              auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
              row->addChild(ui::glyph({.out = &lead.symbol, .glyphSize = Tokens::sizeSymbol * s}));
              row->addChild(ui::spinner({.out = &lead.spinner, .color = colorSpecFromRole(ColorRole::Label2),
                                         .spinnerSize = Tokens::sizeSymbol * s, .visible = false,
                                         .participatesInLayout = false}));
              const ColorSpec clear = clearColorSpec();
              Button::ButtonPalette ghost;
              ghost.normal = {.bg = clear, .border = clear, .label = colorSpecFromRole(ColorRole::Label2)};
              ghost.hover = {.bg = colorSpecFromRole(ColorRole::Fill1), .border = clear,
                             .label = colorSpecFromRole(ColorRole::Label1)};
              ghost.pressed = {.bg = colorSpecFromRole(ColorRole::Fill2), .border = clear, .label = ghost.hover.label};
              ghost.disabled = ghost.normal;
              Button* menu = nullptr;
              auto button = ui::button({.out = &menu,
                                        .glyph = std::string("dots"),
                                        .glyphSize = Tokens::spaceP12 * s,
                                        .customPalette = ghost,
                                        .tooltip = std::string(i18n::tr("terminal.session.menu")),
                                        .radius = Tokens::spaceP24 * s / 2.0F,
                                        .width = Tokens::spaceP24 * s,
                                        .height = Tokens::spaceP24 * s});
              menu->setOnClick([this, menu, id] {
                float x = 0.0F;
                float y = 0.0F;
                Node::absolutePosition(menu, x, y);
                openRowMenu(id, x, y + menu->height());
              });
              auto trail = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s});
              trail->addChild(ui::button({.glyph = std::string("arrows-maximize"),
                                          .glyphSize = Tokens::spaceP12 * s,
                                          .customPalette = ghost,
                                          .tooltip = std::string(i18n::tr("terminal.session.full-pane")),
                                          .radius = Tokens::spaceP24 * s / 2.0F,
                                          .width = Tokens::spaceP24 * s,
                                          .height = Tokens::spaceP24 * s,
                                          .onClick = [this, id] {
                                            // The cards, this button's among them, go with the change.
                                            DeferredCall::callLater([this, id, alive = std::weak_ptr<bool>(m_alive)] {
                                              if (!alive.expired()) {
                                                apply(session_event::Show{id});
                                                toggleFullPane();
                                              }
                                            });
                                          }}));
              trail->addChild(std::move(button));
              return SplitView::Caption{.lead = std::move(row), .trail = std::move(trail)};
            },
        .surface =
            [this](std::uint64_t id) {
              const auto it = std::ranges::find(m_views, id, &Session::id);
              return it != m_views.end() ? it->view->surface() : ColorSpec{};
            },
        .focus =
            [this](std::uint64_t id) {
              apply(session_event::Show{id});
              focusGrid();
            },
        .minimum = [this] { return paneMinimum(); },
        .settle =
            [this](std::uint64_t id, float width, float height) {
              if (const auto it = std::ranges::find(m_views, id, &Session::id); it != m_views.end()) {
                it->view->setSize(width, height);
              }
            },
        .ring = [this] { return m_settings.settings().focusRing; },
        .treeChanged = [this] { if (m_layoutChanged) m_layoutChanged(); },
        .drag =
            [this](std::uint64_t id, SplitView::Callbacks::DragPhase phase, float x, float y) {
              using P = SplitView::Callbacks::DragPhase;
              rowDrag(id,
                      phase == P::Move   ? StatusRow::DragPhase::Move
                      : phase == P::Drop ? StatusRow::DragPhase::Drop
                                         : StatusRow::DragPhase::Cancel,
                      x, y);
            },
    };
  }

  std::pair<float, float> TerminalWindow::paneMinimum() const {
    const float s = m_window.uiScale();
    float cellW = 0.0F;
    float cellH = 0.0F;
    for (const Session& session : m_views) {
      if (const TerminalView* view = session.view->terminal(); view != nullptr && view->cellWidth() > 0.0F) {
        cellW = view->cellWidth();
        cellH = view->cellHeight();
        break;
      }
    }
    return {Tokens::componentTerminalSplitMinColumns * cellW + 2.0F * Tokens::spaceP16 * s,
            Tokens::componentTerminalSplitMinRows * cellH + Tokens::componentWindowCaption * s +
                (Tokens::spaceP16 + Tokens::spaceP12) * s};
  }

  std::optional<ui::SplitDrop> TerminalWindow::dropTarget(std::uint64_t dragged, float sceneX, float sceneY) const {
    const auto shown = m_sessions.shown();
    if (!shown) {
      return std::nullopt;
    }
    const auto drop = m_split.dropAt(*shown, sceneX, sceneY);
    if (!drop || drop->target == dragged) {
      return std::nullopt;
    }
    return drop;
  }

  // A member re-joins elsewhere in its own split without growing it; another split must have room.
  bool TerminalWindow::splitFull(std::uint64_t dragged, std::uint64_t target) const {
    const auto* into = m_sessions.splitOf(target);
    return into != nullptr && !std::ranges::contains(*into, dragged) && into->size() >= kMaxPanes;
  }

  // A member dropped outside its sidebar block leaves the split.
  bool TerminalWindow::leavesGroup(std::uint64_t id, float sceneX, float sceneY) const {
    const auto* split = m_sessions.splitOf(id);
    if (split == nullptr) {
      return false;
    }
    const auto group = std::ranges::find(m_groups, split->front(), &std::pair<std::uint64_t, Flex*>::first);
    return group != m_groups.end() && !group->second->containsScenePoint(sceneX, sceneY);
  }

  std::optional<std::uint64_t> TerminalWindow::blockOf(const Node* child) const {
    if (!child->visible()) {
      return std::nullopt;
    }
    const auto node = [](const auto& entry) { return static_cast<const Node*>(entry.second); };
    if (const auto row = std::ranges::find(m_rows, child, node); row != m_rows.end()) {
      return row->first;
    }
    if (const auto group = std::ranges::find(m_groups, child, node); group != m_groups.end()) {
      return group->first;
    }
    return std::nullopt;
  }

  std::optional<std::uint64_t> TerminalWindow::dropBefore(std::uint64_t dragged, float sceneX, float sceneY) const {
    if (m_rowList == nullptr) {
      return std::nullopt;
    }
    float x = 0.0F;
    float y = 0.0F;
    Node::absolutePosition(m_rowList, x, y);
    if (sceneX < x || sceneX > x + m_rowList->width()) {
      return std::nullopt;
    }
    for (const auto& child : m_rowList->children()) {
      const auto block = blockOf(child.get());
      if (!block) {
        continue;
      }
      Node::absolutePosition(child.get(), x, y);
      if (sceneY >= y + child->height() / 2.0F) {
        continue;
      }
      // A group sits in list order where its earliest member is.
      const auto* split = m_sessions.splitOf(*block);
      const auto lead = std::ranges::find_if(m_sessions.sessions(), [&](const SessionInfo& session) {
        return session.id == *block || (split != nullptr && std::ranges::contains(*split, session.id));
      });
      return lead->id == dragged ? std::nullopt : std::optional(lead->id);
    }
    return std::uint64_t{0};
  }

  void TerminalWindow::showDropLine(std::optional<std::uint64_t> before) {
    if (m_dropLine == nullptr || m_rowList == nullptr) {
      return;
    }
    m_dropLine->setVisible(before.has_value());
    if (!before) {
      return;
    }
    const float s = m_window.uiScale();
    const float line = Tokens::componentTerminalSidebarDropLine * s;
    // In the gap above the block it lands before, or under the last block.
    float y = m_rowList->height();
    for (const auto& child : m_rowList->children()) {
      const auto block = blockOf(child.get());
      const auto* split = block ? m_sessions.splitOf(*block) : nullptr;
      if (block && (*block == *before || (split != nullptr && std::ranges::contains(*split, *before)))) {
        y = child->y() - Tokens::spaceP4 * s / 2.0F;
        break;
      }
    }
    float sceneX = 0.0F;
    float sceneY = 0.0F;
    Node::mapToScene(m_rowList, 0.0F, y, sceneX, sceneY);
    float localX = 0.0F;
    float localY = 0.0F;
    (void)Node::mapFromScene(m_dropLine->parent(), sceneX, sceneY, localX, localY);
    m_dropLine->setPosition(localX, localY - line / 2.0F);
    m_dropLine->setSize(m_rowList->width(), line);
  }

  bool TerminalWindow::dragOutOfWindow(std::uint64_t id, float sceneX, float sceneY) {
    const Node* root = m_rowList;
    while (root != nullptr && root->parent() != nullptr) {
      root = root->parent();
    }
    // The scene is the surface: the window plus its shadow margin on every side.
    const float margin = m_window.surface() != nullptr ? static_cast<float>(m_window.surface()->margin()) : 0.0F;
    const bool inside = root == nullptr || (sceneX >= margin && sceneY >= margin && sceneX < root->width() - margin &&
                                            sceneY < root->height() - margin);
    // A lone session of the only window has nowhere to go: no other window, and a tear-off would change nothing.
    const bool somewhere = m_sessions.sessions().size() > 1 || (m_windows ? m_windows().size() : 0) > 1;
    if (s_dragOut || inside || m_sessions.find(id) == nullptr || m_window.surface() == nullptr || !somewhere) {
      return false;
    }
    const std::string data = std::format("{}:{}", ::getpid(), id);
    // The drag image: the same chip as the in-window ghost, on its own surface.
    m_dragImage = dragChip(id);
    m_dragIcon.reset();
    if (m_dragImage != nullptr) {
      const float s = m_window.uiScale();
      m_dragIcon = m_loop.display().createDragIcon(static_cast<std::uint32_t>(std::ceil(m_dragImage->width())),
                                                   static_cast<std::uint32_t>(std::ceil(m_dragImage->height())),
                                                   std::max(1, static_cast<int>(std::ceil(s))));
    }
    if (m_dragIcon != nullptr) {
      m_dragIcon->setRenderContext(&m_loop.renderContext());
      m_dragIcon->setPrepareFrameCallback([this, raw = m_dragIcon.get()](bool, bool) {
        m_loop.renderContext().makeCurrent(raw->renderTarget());
        if (m_dragImage != nullptr) {
          m_dragImage->layout(raw->renderTarget().renderer());
        }
      });
      m_dragIcon->setSceneRoot(m_dragImage.get());
      if (!m_dragIcon->initialize()) {
        m_dragIcon.reset();
      }
    }
    if (!m_loop.display().startDrag(*m_window.surface(),
                                    {.mimeTypes = {std::string(kSessionMime)},
                                     .data = [data](const std::string& /*mime*/) { return data; },
                                     .actions = DropMove,
                                     .icon = m_dragIcon.get(),
                                     .finished =
                                         [this, id, alive = std::weak_ptr<bool>(m_alive)](std::uint32_t, bool dropped) {
                                           s_dragOut.reset();
                                           if (alive.expired()) {
                                             return;
                                           }
                                           m_dragIcon.reset();
                                           m_dragImage.reset();
                                           // Dropped on no terminal window: the row tears off into a new window.
                                           if (!dropped && m_sessions.sessions().size() > 1 && m_sessions.find(id) != nullptr) {
                                             moveToNewWindow(id);
                                           }
                                         }})) {
      m_dragIcon.reset();
      m_dragImage.reset();
      return false;
    }
    s_dragOut = DragOut{.id = id, .window = m_windowId};
    // The window system holds the pointer now: the row or pane sees no release, so its drag ends here.
    cancelDrags();
    return true;
  }

  void TerminalWindow::cancelDrags() {
    for (const auto& [id, row] : m_rows) {
      row->cancelDrag();
    }
    m_split.cancelPaneDrag();
  }

  TerminalWindow* TerminalWindow::holderOf(std::uint64_t id) const {
    for (TerminalWindow* window : m_windows ? m_windows() : std::vector<TerminalWindow*>{}) {
      if (window->m_sessions.find(id) != nullptr) {
        return window;
      }
    }
    return nullptr;
  }

  std::unique_ptr<StatusRow> TerminalWindow::dragChip(std::uint64_t id) const {
    const auto row = std::ranges::find(m_rows, id, &std::pair<std::uint64_t, StatusRow*>::first);
    const auto view = std::ranges::find(m_views, id, &Session::id);
    const SessionInfo* session = m_sessions.find(id);
    if (session == nullptr || row == m_rows.end() || view == m_views.end()) {
      return nullptr;
    }
    auto chip = std::make_unique<StatusRow>(m_window.uiScale());
    StatusRow::Data data = rowData(*session);
    data.chip = view->view->surface();
    chip->setData(data);
    chip->setSize(row->second->width(), row->second->height());
    return chip;
  }

  void TerminalWindow::markBar(std::optional<std::uint32_t> window) {
    for (const auto& [id, button] : m_barWindows) {
      button->setHoveredVisual(window == id);
    }
  }

  std::optional<std::uint32_t> TerminalWindow::barWindowAt(float sceneX, float sceneY) const {
    const auto hit = std::ranges::find_if(m_barWindows, [&](const auto& item) { return item.second->containsScenePoint(sceneX, sceneY); });
    return hit != m_barWindows.end() ? std::optional(hit->first) : std::nullopt;
  }

  std::optional<bool> TerminalWindow::rowDrag(std::uint64_t id, StatusRow::DragPhase phase, float sceneX, float sceneY,
                                             std::function<void(bool)> deferredResult) {
    if (phase == StatusRow::DragPhase::Move && dragOutOfWindow(id, sceneX, sceneY)) {
      return false;
    }
    const auto barWindow = barWindowAt(sceneX, sceneY);
    const auto aim = barWindow ? std::nullopt : dropTarget(id, sceneX, sceneY);
    const bool full = aim && splitFull(id, aim->target);
    const auto target = full ? std::nullopt : aim;
    // A raised chip of the row under the pointer, its symbol where the pointer holds it.
    const float s = m_window.uiScale();
    // A drag between windows has its own image: no ghost when it comes back here.
    if (phase == StatusRow::DragPhase::Move && !m_dragGhost && !s_dragOut) {
      if (auto ghost = dragChip(id); ghost != nullptr) {
        m_window.setDragGhost(std::move(ghost));
        m_dragGhost = true;
      }
    }
    markBar(phase == StatusRow::DragPhase::Move ? barWindow : std::nullopt);
    if (phase == StatusRow::DragPhase::Move && m_dragGhost) {
      // Over a bar item the chip rises above it, so the marked item stays in sight.
      const float lift = barWindow ? (Tokens::sizeRowTwoCompact + Tokens::sizeControlM / 2.0F + Tokens::spaceP4) * s
                                   : Tokens::sizeRowTwoCompact * s / 2.0F;
      m_window.moveDragGhost(sceneX - Tokens::spaceP16 * s, sceneY - lift);
    } else if (std::exchange(m_dragGhost, false)) {
      m_window.clearDragGhost();
    }
    if (barWindow) {
      m_split.showDropPreview({});
      showDropLine(std::nullopt);
      const TerminalWindow* fromWindow = holderOf(id);
      if (phase == StatusRow::DragPhase::Drop && fromWindow != nullptr && fromWindow->windowId() != *barWindow) {
        // Later: the move frees the row whose release runs this.
        DeferredCall::callLater([this, id, to = *barWindow, alive = std::weak_ptr<bool>(m_alive), deferredResult = std::move(deferredResult)] {
          if (alive.expired()) {
            if (deferredResult) deferredResult(false);
            return;
          }
          if (TerminalWindow* from = holderOf(id); from != nullptr && from->windowId() != to) {
            from->moveToWindow(id, to);
          }
          const TerminalWindow* current = holderOf(id);
          if (deferredResult) deferredResult(current != nullptr && current->windowId() == to);
        });
        return std::nullopt;
      }
      return false;
    }
    SplitView::DropHint hint;
    if (phase == StatusRow::DragPhase::Move && target) {
      hint = target->rect;
    } else if (phase == StatusRow::DragPhase::Move && full) {
      hint = SplitView::DropRefusal{i18n::tr("terminal.palette.split-full")};
    }
    m_split.showDropPreview(hint);
    // Off a pane, the row lands in the sidebar order; a split member only once it leaves its block. A full split
    // takes nothing, so a drop on it changes nothing.
    const bool leaves = !aim && leavesGroup(id, sceneX, sceneY);
    const auto lands = aim || (m_sessions.splitOf(id) != nullptr && !leaves) ? std::nullopt : dropBefore(id, sceneX, sceneY);
    showDropLine(phase == StatusRow::DragPhase::Move ? lands : std::nullopt);
    if (full) {
      return false;
    }
    bool movedWindow = false;
    if (phase == StatusRow::DragPhase::Drop && m_sessions.find(id) == nullptr) {
      // A row of another window moves here first, then lands where it was aimed (computed before the move).
      TerminalWindow* from = holderOf(id);
      if (from == nullptr) {
        return false;
      }
      from->moveToWindow(id, m_windowId);
      if (m_sessions.find(id) == nullptr) {
        return false;
      }
      movedWindow = true;
    }
    if (target && phase == StatusRow::DragPhase::Drop) {
      if (m_sessions.splitOf(id) != nullptr) {
        apply(session_event::Leave{id});
      }
      m_split.pendJoin({.target = target->target, .joining = id, .edge = target->edge}, target->rect);
      apply(session_event::Join{.target = target->target, .joining = id, .before = target->before});
      focusGrid();
      return true;
    } else if (phase == StatusRow::DragPhase::Drop) {
      if (leaves) {
        apply(session_event::Leave{id});
      }
      if (lands) {
        apply(session_event::Move{.id = id, .before = *lands});
      }
      return movedWindow || leaves || lands.has_value();
    }
    return false;
  }

  bool TerminalWindow::refreshCards() {
    bool changed = false;
    for (const std::uint64_t id : m_builtPanes) {
      const SessionInfo* session = m_sessions.find(id);
      const auto lead = m_captionLeads.find(id);
      if (session == nullptr || lead == m_captionLeads.end()) {
        continue;
      }
      StatusRow::Data data = rowData(*session);
      data.status = captionState(*session, data.status);
      lockSymbol(id, data);
      const ColorSpec ink = colorSpecFromRole(data.symbolDanger ? ColorRole::DangerText : ColorRole::Label2);
      changed = m_split.setCaption(id, data.name, data.status, ink) || changed;
      Glyph* symbolGlyph = lead->second.symbol;
      Spinner* spinner = lead->second.spinner;
      const bool symbol = !data.spinning && GlyphRegistry::contains(data.symbol);
      changed = changed || symbolGlyph->visible() != symbol;
      if (symbol && symbolGlyph->setGlyph(data.symbol)) {
        changed = true;
      }
      symbolGlyph->setColor(ink);
      symbolGlyph->setVisible(symbol);
      symbolGlyph->setParticipatesInLayout(symbol);
      spinner->setVisible(data.spinning);
      spinner->setParticipatesInLayout(data.spinning);
      if (data.spinning != spinner->spinning()) {
        data.spinning ? spinner->start() : spinner->stop();
      }
    }
    return changed;
  }

  bool TerminalWindow::focusPane(float dx, float dy) {
    if (!m_split.split()) {
      // The pane that fills the window makes room first: the next press goes to its neighbour.
      return visiblePanes() != m_sessions.visible() && toggleFullPane();
    }
    if (const auto best = m_split.paneInDirection(dx, dy)) {
      apply(session_event::Show{*best});
      focusGrid();
    }
    return true;
  }

  bool TerminalWindow::movePane(float dx, float dy) {
    const auto shown = m_sessions.shown();
    if (!m_split.split() || !shown) {
      return false;
    }
    if (const auto other = m_split.paneInDirection(dx, dy)) {
      m_split.swapPanes(*shown, *other);
      apply(session_event::Swap{*shown, *other});
    }
    return true;
  }

  void TerminalWindow::splitNew(std::uint32_t edge) {
    const auto target = m_sessions.shown();
    if (const auto* split = target ? m_sessions.splitOf(*target) : nullptr; !target || (split != nullptr && split->size() >= kMaxPanes)) {
      return;
    }
    const std::uint64_t id = openSession(NewShell{});
    m_split.pendJoin({.target = *target, .joining = id, .edge = edge});
    apply(session_event::Join{.target = *target, .joining = id, .before = edge == andromeda::tiling::EdgeLeft || edge == andromeda::tiling::EdgeTop});
    focusGrid();
  }

  void TerminalWindow::requestFrame() {
    m_window.noteSceneActivity(); // output, a blink or an animation: the scene moves with the terminal
    Surface* surface = m_window.surface();
    if (surface == nullptr) {
      return;
    }
    if (surface != m_tickSurface) {
      m_tickSurface = surface;
      surface->setFrameTickCallback([this](float) {
        // Hidden sessions run frame() too: it reports their exit; without a grid it draws nothing.
        for (std::size_t i = 0; i < m_views.size(); ++i) {
          m_views[i].view->frame();
        }
      }, Surface::FrameTicks::OnRequest);
      surface->setScaleChangedCallback([this](float scale) {
        for (Session& session : m_views) {
          session.view->setDeviceScale(scale);
        }
      });
    }
    surface->requestFrameTick();
  }

} // namespace term
