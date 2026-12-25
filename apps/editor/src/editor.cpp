#include "editor.h"
#include "languages.h"
#include "lines.h"
#include "prefs_window.h"
#include "search.h"
#include "syntax.h"
#include "text_style.h"
#include <utility>

#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "core/input/key_symbols.h"
#include "core/log.h"
#include "protocols/async_file_writer.h"
#include "protocols/uri.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "system/launch_context.h"
#include "ui/builders.h"
#include "ui/controls/alert.h"
#include "ui/controls/find_bar.h"
#include "ui/controls/markdown_view.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/safe_regex.h"

#include <charconv>
#include <glib.h>

namespace editor {
  namespace {
    constexpr Logger kLog("editor");
    constexpr std::size_t kMaxCounted=1'000'000;

    std::string isolatedId() {
      const std::unique_ptr<gchar,decltype(&g_free)> uuid(g_uuid_string_random(),g_free);
      return std::string(Editor::id)+".Wait_"+uuid.get();
    }
  }

  Editor::Editor(WaitRequest* wait)
      : DeskApp({.id=wait ? isolatedId() : id,
                 .name="Text Editor",.singleInstance=wait==nullptr}),m_wait(wait) {
    i18n::Service::instance().addDomain("editor", ANDROMEDA_TRANSLATIONS_DIR);
  }

  Editor::~Editor() { loop().removeSource(&m_dirs); }

  void Editor::startup() {
    loop().addSource(&m_dirs);
    m_chooser = std::make_unique<desk::FileChooser>(bus());
    loadSettings();
    m_configChanged = m_config.changed().connect([this] { loadSettings(); apply(); });
    const auto themed = [this] {
      applyLook();
      if (m_window) m_window->requestRebuild();
    };
    m_themesChanged = m_themes.changed().connect(themed);
    m_paletteChanged = paletteChanged().connect(themed);
    setupCommands();
    apply();
  }

  void Editor::loadSettings() {
    if (!m_config.exists()) {
      m_settings = EditorSettings{};
      m_settingsError.reset();
      return;
    }
    auto parsed = parseSettings(m_config.text());
    if (auto* error = std::get_if<SettingsError>(&parsed)) {
      kLog.warn("{}:{}: {}", m_config.path().string(), error->line, error->message);
      m_settingsError = std::move(*error);
      return;
    }
    m_settings = std::get<EditorSettings>(std::move(parsed));
    m_settingsError.reset();
  }

  void Editor::change(const std::function<void(EditorSettings&)>& edit) {
    EditorSettings next = m_settings;
    edit(next);
    if (next == m_settings) return;
    m_settings = std::move(next);
    // A file with an error is the user's unfinished edit: the change holds until they fix it, never over it.
    if (!m_settingsError) m_config.write(writeSettings(m_settings, m_config.text()));
    apply();
  }

  void Editor::apply() {
    applyKeys();
    if (m_session) m_session->setSettings(m_settings);
    applyLook();
    redraw();
  }

  void Editor::applyKeys() {
    auto& table = commands();
    for (const auto& [command, chord] : m_settings.keys) table.setShortcut(command, std::nullopt);
    for (const auto& command : m_keyed) table.setShortcut(command, std::nullopt);
    for (const auto& [command, chord] : m_settings.keys) {
      if (chord && !table.setShortcut(command, chord))
        kLog.warn("{}: {} is taken by another command", command, keyChordDisplayLabel(*chord));
    }
    // After the user's chords: a default whose chord the user gave another command stays unbound.
    for (const auto& command : m_keyed) {
      if (!m_settings.keys.contains(command)) table.resetShortcut(command);
    }
    m_keyed.clear();
    for (const auto& entry : m_settings.keys) m_keyed.insert(entry.first);
  }

  void Editor::applyLook() {
    m_scheme = desk::themes::resolveTheme(m_settings.scheme, m_themes);
    if (m_prefs) m_prefs->refresh();
    if (m_window) m_window->setMainFill(mainFill());
  }

  ColorSpec Editor::mainFill() const {
    return isThemed(m_scheme) ? fixedColorSpec(desk::themes::themePalette(m_scheme).view) : colorSpecFromRole(ColorRole::View);
  }

  void Editor::zoom(int step) {
    change([step](EditorSettings& x) {
      x.size = step == 0 ? EditorSettings{}.size
                         : std::clamp(x.size + step, SettingsLimits::kFontSizeMin, SettingsLimits::kFontSizeMax);
    });
  }

  bool Editor::inPreferences() const { return m_prefsWindow != nullptr && activeWindow() == m_prefsWindow; }

  void Editor::openThemesFolder() {
    std::error_code ec;
    std::filesystem::create_directories(m_themes.dir(), ec);
    GError* error = nullptr;
    const std::string uri = uri::fileUri(m_themes.dir().string());
    const auto mint = [this](const std::string& appId) {
      return m_prefsWindow != nullptr ? m_prefsWindow->activationToken(appId) : std::string{};
    };
    if (!app_launch::openUri(uri, mint, &error)) {
      kLog.warn("open {}: {}", uri, error != nullptr ? error->message : "?");
      g_clear_error(&error);
    }
  }

  void Editor::openSettingsFile() {
    if (!m_session || !m_window) return;
    const Path path = m_config.path();
    m_window->activate(m_prefsWindow != nullptr ? m_prefsWindow->activationToken() : std::string{});
    if (m_config.exists()) {
      m_session->open(path);
      return;
    }
    andromeda::writeFileAsync(path, writeSettings(m_settings, ""), {},
                              [weak = std::weak_ptr<Session>(m_session), path](bool ok) {
                                if (const auto session = weak.lock(); session && ok) session->open(path);
                              });
  }

  void Editor::openPreferences(const std::string& token) {
    if (m_prefsWindow == nullptr) {
      m_prefsWindow = &addWindow({.appId = id, .title = i18n::tr("editor.prefs.title"), .stateKey = "preferences", .width = 1120, .height = 660,
                                  .minWidth = 560, .minHeight = 400});
      m_prefs = std::make_unique<PrefsWindow>(
          *m_prefsWindow,
          PrefsWindow::Host{.settings = [this]() -> const EditorSettings& { return m_settings; },
                            .change = [this](const auto& edit) { change(edit); },
                            .error = [this]() -> const std::optional<SettingsError>& { return m_settingsError; },
                            .active = [this] { return m_session ? m_session->active() : Tab{}; },
                            .scheme = [this] { return m_scheme; },
                            .context = [this]() -> RenderContext& { return loop().renderContext(); },
                            .themes = &m_themes,
                            .commands = &commands(),
                            .file = m_config.path(),
                            .openThemes = [this] { openThemesFolder(); },
                            .openFile = [this] { openSettingsFile(); }});
      if (!m_prefsWindow->open()) return;
    }
    m_prefsWindow->activate(token);
  }

  AppWindow& Editor::createWindow() {
    if (m_window) return *m_window;
    auto& w = addWindow({.appId=id, .title=info().name, .width=1280, .height=800, .minWidth=760, .minHeight=480,
                         .sidebarWidth=Tokens::componentSidebarWidth, .material=AppWindow::Material::GlassSidebar,
                         .contentCard=true, .moreMenu=true,
                         .moreTop={"file.new", "file.open", "file.save", "go.commands", "app.preferences"}, .sidebarToggle=true});
    m_window = &w;
    m_syncing = false;
    w.setMainFill(mainFill());
    m_session = std::make_shared<Session>(state().path().parent_path() / "drafts",state(),&editor::outline);
    m_session->setSettings(m_settings);
    m_session->redraw = [this] { redraw(); };
    m_session->update = [this] { update(); };
    m_session->outlineChanged=[this] { scheduleSync(); };
    m_session->finish = [this] { m_window->finishClose(); };
    m_session->conflict = [this](Tab t, Path path, auto version) { conflict(t, path, version); };
    w.setFirstKeyHandler([this](const KeyboardEvent& key) {
      if (!key.pressed || key.preedit) return false;
      if (key.sym==XKB_KEY_Escape) {
        if (m_panel!=Panel::None) return commands().run("view.dismiss");
        for (auto* focus=static_cast<Node*>(m_window->input().focusedArea()); focus; focus=focus->parent()) {
          if (focus==m_chip) {
            if (auto* field=focusedField()) m_window->input().setFocus(field->inputArea());
            return true;
          }
        }
      }
      if (key.sym==XKB_KEY_F9) return commands().run("view.toggle-sidebar");
      return false;
    });
    m_session->confirm = [this](Tab t, auto respond) { askClose(std::move(t), std::move(respond)); };
    m_session->chooseSave = [this](Tab t, Done done) { choose(true, std::move(t), std::move(done)); };
    w.setCloseGuard([this] { remember(); return m_session->requestExit(); });
    w.setContentBuilder([this](Renderer&, float width, float height) { return content(width, height); });
    w.setSidebarBuilder([this](Renderer&, float width, float height) { return sidebar(width, height); });
    w.setHeaderAccessoryBuilder([this] { return tools(m_window->uiScale()); });
    w.setContentSizeCallback([this](float width, float height) { resizeContent(width, height); });
    w.setContentSlide([this](float shown, float) { return slideContent(shown); });
    w.setLayoutCallback([this] {
      layoutChip();
      layoutPalette();
      if (std::exchange(m_renumber,false)) {
        number(false);
        number(true);
        m_window->invalidate();
      }
      if (std::exchange(m_hoverStale,false)) m_window->input().syncPointerHover();
      if (!m_focus) return;
      m_focus = false;
      if (m_palette) {
        m_window->input().setFocus(m_palette->ui->focusArea());
        return;
      }
      if (std::exchange(m_focusMetadata,false) && m_position && m_chip && m_chip->visible()) {
        m_window->input().setKeyboardFocus(m_position->inputArea());
        return;
      }
      if (Input* field=m_prompt ? m_prompt : focusedField()) m_window->input().setFocus(field->inputArea());
    });
    if (m_wait) m_session->startWait(*m_wait);
    else m_session->restore();
    return w;
  }

  void Editor::windowClosed(AppWindow& window) {
    if (&window == m_prefsWindow) {
      m_prefs.reset();
      m_prefsWindow = nullptr;
      return;
    }
    m_chipDelay.stop(); m_lastStatus.clear();
    m_built.reset();
    m_search.reset();
    m_session.reset();
    m_window = nullptr;
    m_findTool = nullptr;
    forgetContent();
    forgetSidebar();
    if (m_prefsWindow != nullptr) closeWindow(*m_prefsWindow);
  }

  void Editor::rememberPane(const Tab& page,desk::text::DocumentInput* input,bool second) {
    if (!page || page!=m_built || !input || input->composing() || !m_session) return;
    if (m_linePreview && second==m_secondary) return;
    const auto view=input->selection();
    if (!page->buffer->text().boundary(view.caret) || !page->buffer->text().boundary(view.anchor)) return;
    auto& stored=second ? page->other : page->view;
    auto& viewport=second ? page->otherViewport : page->viewport;
    if (stored!=view || viewport!=input->viewport()) {
      stored=view;
      viewport=input->viewport();
      m_session->viewChanged();
    }
    auto& shown=m_panes[second ? 1 : 0];
    shown.view=stored;
    shown.viewport=viewport;
  }

  void Editor::remember() {
    rememberPane(m_built,m_primary,false);
    rememberPane(m_built,m_second,true);
  }

  void Editor::open(const std::vector<std::string>& uris, const std::string& token) {
    const bool fresh = !m_window;
    auto& w = createWindow();
    remember();
    for (const auto& target : uris) {
      const Path path = target.contains("://") ? Path(uri::pathFromFileUri(target).value_or("")) : std::filesystem::absolute(target);
      if (!path.empty()) m_session->open(path);
    }
    if (fresh) w.open();
    w.activate(token);
  }

  void Editor::update() {
    if (!m_window) return;
    const auto t = m_session->active();
    m_window->setTitle(t ? t->title() : info().name);
    if (!m_wait && t && !t->path.empty() && !t->modified && t->path!=m_lastFile) {
      m_lastFile=t->path;
      auto recent=state().get("/recent",std::vector<std::string>{});
      std::erase(recent,t->path.string());
      recent.insert(recent.begin(),t->path.string());
      if (recent.size()>10) recent.resize(10);
      state().set("/recent",recent);
    }
    const auto attention=t ? t->attention(m_settings.autosave) : std::string{};
    if (!attention.empty()) {
      const bool alert=t->failed || t->paused(m_settings.autosave) || !t->conflictPath.empty() || t->autosave==Autosave::Failed;
      m_window->setCaption({.symbol=t->readOnly ? "lock" : alert ? "alert-circle" : t->modified ? (t->persisted==t->sequence ? "shield-check" : "clock") : "",
                            .state=attention, .danger=t->failed});
    } else {
      m_window->setCaption({});
    }
    if (m_prefs) m_prefs->documentChanged();
    // What the sidebar rows show of the active document.
    const auto status=t ? attention+'\n'+t->path.string()+(t->modified ? '*' : ' ') : std::string{};
    if (m_lastStatus != status) {
      m_lastStatus=status;
      scheduleSync();
    }
  }

  void Editor::redraw() {
    if (!m_window) return;
    update();
    scheduleSync();
  }

  void Editor::focusText() {
    m_focus=true;
    scheduleSync();
  }

  void Editor::scheduleSync() {
    if (!m_window || std::exchange(m_syncing,true)) return;
    DeferredCall::callLaterIfAlive(m_session,[this] {
      m_syncing=false;
      if (!m_window || !m_column) return; // the first build shows the state as it is then
      m_window->updateInPlace([this](Renderer&) { sync(); });
    });
  }

  void Editor::choose(bool save, Tab target, Done done) {
    if (!m_window) {
      if (done) done(false);
      return;
    }
    remember();
    auto t = target ? target : m_session->active();
    if (save && !t) return;
    if (save) m_session->prompting(t, true);
    m_window->exportHandle([this, weak = std::weak_ptr<Session>(m_session), t, save, done](const std::string& parent) {
      if (weak.expired()) return;
      auto picked = [weak, t, save, done](std::optional<Path> path) {
        auto session = weak.lock();
        if (!session) return;
        if (save) session->prompting(t, false);
        if (!path) {
          if (done) done(false);
          return;
        }
        if (save) session->saveChosen(t, *path, done);
        else session->open(*path);
      };
      if (save) m_chooser->saveFile(parent, i18n::tr("editor.choose.save-title"),
                                    t->path.empty() ? t->title() + ".txt" : t->title(), picked);
      else m_chooser->openFile(parent, i18n::tr("editor.choose.open-title"), picked);
    });
  }

  void Editor::saveActive() {
    remember();
    if (auto t = m_session->active()) {
      if (t->readOnly || t->path.empty()) choose(true);
      else m_session->write(t, t->path, t->original);
    }
  }

  void Editor::askClose(Tab page, std::function<void(Session::Answer)> respond) {
    if (!m_window) return;
    using Answer = Session::Answer;
    const auto reply = [this, respond = std::move(respond)](Answer answer) {
      return [this, respond, answer] {
        m_window->dismissSheet();
        respond(answer);
      };
    };
    m_window->presentAlert({.title=i18n::tr("editor.save.title","name",page->title()), .titleEllipsize=TextEllipsize::Middle,
      .body=i18n::tr(m_wait ? "editor.save.body-wait" : "editor.save.body"),
      .buttons={{i18n::tr("editor.commands.save"), ButtonVariant::Primary, reply(Answer::Save)},
                {i18n::tr("editor.save.discard"), ButtonVariant::Destructive, reply(Answer::Discard)},
                {i18n::tr("editor.save.cancel"), ButtonVariant::Default, reply(Answer::Cancel)}}},
      reply(Answer::Cancel));
  }

  void Editor::conflict(Tab page, Path path, std::optional<Version> latest) {
    if (!latest || !page->comparison) {
      page->notice=conflictNotice(!latest);
      redraw();
      return;
    }
    m_window->presentAlert({.title=i18n::tr("editor.conflict.title"), .body=i18n::tr("editor.conflict.body","name",path.filename().string()),
      .buttons={{i18n::tr("editor.save.cancel"), ButtonVariant::Default, [this] { m_window->dismissSheet(); }},
                {i18n::tr("editor.commands.save-as"), ButtonVariant::Default, [this] { m_window->dismissSheet(); choose(true); }},
                {i18n::tr("editor.conflict.replace-file"), ButtonVariant::Destructive, [this, page, path, latest] {
                   m_window->dismissSheet();
                   m_session->write(page, path, latest);
                }}}, .scale=m_window->uiScale()}, [] {});
  }

  void Editor::setupCommands() {
    const auto add = [this](const char* name, const char* label, const char* group, std::uint32_t sym,
                             std::uint32_t modifiers, std::function<void()> run, bool document = true) {
      commands().add({.id=name, .label=i18n::tr(std::string("editor.commands.")+label), .group=group,
        .shortcut=sym ? std::optional<KeyChord>{{sym,modifiers}} : std::nullopt,
        .enabled=[this, document] { return m_session && !inPreferences() && (!document || m_session->active()); }, .run=std::move(run)});
    };
    constexpr auto ctrl = KeyMod::Ctrl, shift = KeyMod::Shift;
    const auto always = [this](const char* name, const char* label, const char* group, std::optional<KeyChord> shortcut,
                               std::optional<KeyChord> alternate, std::function<void()> run) {
      commands().add({.id=name, .label=i18n::tr(std::string("editor.commands.")+label), .group=group, .shortcut=shortcut,
        .enabled=[this] { return m_session != nullptr; }, .run=std::move(run), .alternate=alternate});
    };
    always("window.close","close-window","Window",std::nullopt,std::nullopt,[this]{
      if (auto* window=activeWindow()) closeWindow(*window);
    });
    always("app.preferences","preferences","File",KeyChord{XKB_KEY_comma,ctrl},std::nullopt,[this]{
      auto* window=activeWindow();
      openPreferences(window ? window->activationToken() : std::string{});
    });
    always("view.zoom-in","zoom-in","View",KeyChord{XKB_KEY_plus,ctrl},KeyChord{XKB_KEY_equal,ctrl},[this]{ zoom(1); });
    always("view.zoom-out","zoom-out","View",KeyChord{XKB_KEY_minus,ctrl},std::nullopt,[this]{ zoom(-1); });
    always("view.zoom-reset","zoom-reset","View",KeyChord{'0',ctrl},std::nullopt,[this]{ zoom(0); });
    if (!m_wait) add("file.new","new-draft","File",'n',ctrl,[this]{ remember(); m_session->create(); },false);
    if (!m_wait) add("file.open","open","File",'o',ctrl,[this]{ choose(false); },false);
    if (!m_wait) add("file.project","project","File",0,0,[this] {
      remember();
      m_window->exportHandle([this,weak=std::weak_ptr<Session>(m_session)](const std::string& parent) {
        if (weak.expired() || !m_chooser) return;
        m_chooser->chooseFolder(parent,i18n::tr("editor.choose.project-title"),[weak](std::optional<Path> root){
          if (const auto session=weak.lock(); session && root) session->chooseProject(*root);
        });
      });
    },false);
    add("file.save","save","File",'s',ctrl,[this]{ saveActive(); });
    add("file.save-as","save-as","File",'s',ctrl|shift,[this]{ choose(true); });
    add("file.close","close","File",'w',ctrl,[this]{ remember(); m_session->requestClose(m_session->active()); });
    add("view.toggle-sidebar","toggle-sidebar","View",XKB_KEY_F9,0,[this]{ m_window->toggleSidebar(); },false);
    add("view.next","next","View",XKB_KEY_Tab,ctrl,[this] {
      remember();
      const auto& tabs = m_session->tabs();
      auto next = std::ranges::find(tabs, m_session->active());
      if (next != tabs.end() && ++next != tabs.end()) m_session->focus(*next);
      else m_session->focus(tabs.front());
    });
    add("view.previous","previous","View",XKB_KEY_Tab,ctrl|shift,[this] {
      remember();
      const auto& tabs = m_session->tabs();
      const auto current = std::ranges::find(tabs, m_session->active());
      if (current != tabs.end() && current != tabs.begin()) m_session->focus(*std::prev(current));
      else m_session->focus(tabs.back());
    });
    add("view.split","split","View",0,0,[this] {
      remember();
      auto t = m_session->active();
      t->comparison.reset();
      if (t->split && t->secondary) {
        std::swap(t->view,t->other);
        std::swap(t->viewport,t->otherViewport);
      }
      t->secondary=false;
      t->split = !t->split;
      t->preview = false;
      m_session->viewChanged();
      redraw();
    });
    add("view.preview","preview","View",0,0,[this] {
      remember();
      auto t = m_session->active();
      t->comparison.reset();
      if (t->split && t->secondary) {
        t->view=t->other;
        t->viewport=t->otherViewport;
      }
      t->preview = !t->preview;
      t->secondary=t->split=false;
      m_session->viewChanged();
      redraw();
    });
    add("edit.undo","undo","Edit",'z',ctrl,[this]{ if (auto* input=focusedField()) input->history(false); });
    add("edit.redo","redo","Edit",'z',ctrl|shift,[this]{ if (auto* input=focusedField()) input->history(true); });
    add("edit.find","find","Edit",'f',ctrl,[this]{ show(Panel::Find,m_query); });
    add("edit.replace","replace","Edit",'h',ctrl,[this]{ show(Panel::Replace,m_query); });
    add("edit.next-occurrence","next-occurrence","Edit",'d',ctrl,[this]{
      if (auto* input=focusedField()) input->selectNext();
    });
    add("edit.comment","comment","Edit",XKB_KEY_slash,ctrl,[this]{ changeLine(0); });
    add("edit.up","move-up","Edit",XKB_KEY_Up,KeyMod::Alt,[this]{ changeLine(-1); });
    add("edit.down","move-down","Edit",XKB_KEY_Down,KeyMod::Alt,[this]{ changeLine(1); });
    add("go.line","go-line","Go",'g',ctrl,[this]{ show(Panel::Quick,":"); });
    add("go.quick","quick-open","Go",'p',ctrl,[this]{ show(Panel::Quick); },false);
    add("go.commands","palette","Go",'p',ctrl|shift,[this]{ show(Panel::Commands); },false);
    add("view.metadata","properties","View",0,0,[this]{
      m_chipDelay.stop();
      m_focusMetadata = true;
      show(Panel::None);
    });
    add("view.shortcuts","shortcuts","View",0,0,[this]{ show(Panel::Keys); },false);
    add("view.dismiss","dismiss","View",XKB_KEY_Escape,0,[this]{
      if (m_panel!=Panel::None) show(Panel::None);
      else if (auto* input=focusedField()) input->clearMatches();
    },false);
  }

  void Editor::changeLine(int direction) {
    remember();
    auto t = m_session->active();
    if (!t || t->readOnly) return;
    const auto& language=languageNamed(t->language);
    if (editLine(*t->buffer,t->activeView(),direction,language.commentOpen,language.commentClose)) {
      t->activeViewport().reset();
      t->rebasePeer();
      m_session->edit(t);
      redraw();
    }
  }

  void Editor::show(Panel panel, std::string query) {
    remember();
    if (m_palette) m_palette->ui->detach();
    m_panel = panel;
    m_query = std::move(query);
    m_queryShown = false;
    m_focus = true;
    redraw();
  }

  void Editor::find(bool reverse, bool replace, bool all) {
    auto page = m_session->active();
    if (!page || m_query.empty() || !m_primary || (replace && page->readOnly)) return;
    remember();
    const auto spec=findPattern();
    if (!SafeRegex::compile(spec.source,spec.caseless)) {
      // An open find bar says it where the count stands.
      if (!m_findBar) { page->notice = i18n::tr("editor.find.invalid"); redraw(); }
      return;
    }
    struct Outcome { Found state = Found::None; Selection hit; std::vector<Selection> matches; };
    constexpr std::size_t kMaxEdits=10000;
    const auto token=std::make_shared<int>(0);
    m_search=token;
    const auto selected=page->activeView();
    const auto revision=page->buffer->revision();
    BlockingPool::instance().run<Outcome>(token,
        [text=page->buffer->text(),spec,selected,reverse,replace,all,alive=std::weak_ptr<int>(token)] {
          const Stop stop=[&alive] { return alive.expired(); };
          Outcome out;
          if (all && replace) {
            auto found=findAll(text,spec,kMaxEdits,stop);
            out.state=found.state;
            out.matches=std::move(found.ranges);
          } else {
            const auto found=findNext(text,spec,selected,reverse,replace,stop);
            out.state=found.state;
            out.hit=found.range;
          }
          return out;
        },
        [this,page,alive=std::weak_ptr<int>(token),revision,selected,replace,all](Outcome out) {
          if (!m_search || alive.lock()!=m_search) return;
          m_search.reset();
          if (!m_window || !m_primary || m_session->active()!=page || page->buffer->revision()!=revision ||
              page->activeView()!=selected || out.state==Found::Stopped) return;
          if (out.state!=Found::Hit) {
            if (!m_findBar) {
              page->notice = i18n::tr(out.state==Found::None ? "editor.find.none" : "editor.find.limit");
              redraw();
            }
            return;
          }
          auto& focused=page->activeView();
          if (replace) {
            if (out.matches.size()>kMaxEdits) { page->notice=i18n::tr("editor.find.too-many"); redraw(); return; }
            // Preserve the independent pane's offsets between matches. Treating Replace All as a
            // single whole-buffer edit would land every inactive selection at end-of-file.
            if (all ? page->buffer->replaceMany(out.matches,m_replacement,focused)
                    : page->buffer->replace(out.hit,m_replacement,focused)) {
              page->rebasePeer();
              m_session->edit(page);
            }
          } else focused=out.hit;
          page->activeViewport().reset();
          const bool second=m_second && page->secondary;
          showView(second);
          if (replace && m_second) showView(!second);
          if (replace) scheduleSync(); // the preview follows the text
          m_window->invalidate();
        });
  }

  Pattern Editor::findPattern() const {
    std::string pattern = m_query;
    if (!m_regex) {
      auto* escaped = g_regex_escape_string(pattern.c_str(), -1);
      pattern = escaped;
      g_free(escaped);
    }
    if (m_word) pattern = "\\b(?:" + pattern + ")\\b";
    return {std::move(pattern),!m_case};
  }

  void Editor::syncFind() {
    const auto page=m_built;
    const auto marks=[this] {
      number(false,false);
      number(true,false);
      m_window->invalidate();
    };
    if (!m_findBar || !page || m_query.empty()) {
      m_scan.reset();
      m_findKey.reset();
      if (std::exchange(m_found,std::nullopt)) marks();
      showFindCount();
      return;
    }
    const FindKey key{page,page->buffer->revision(),m_query,m_case,m_word,m_regex};
    if (m_findKey==key) { showFindCount(); return; }
    m_findKey=key;
    const auto token=std::make_shared<int>(0);
    m_scan=token;
    // The pattern compiles on the worker too: its JIT costs milliseconds.
    struct Scan { bool invalid=false; All all; };
    BlockingPool::instance().run<Scan>(token,
        [text=page->buffer->text(),spec=findPattern(),alive=std::weak_ptr<int>(token)] {
          if (!SafeRegex::compile(spec.source,spec.caseless)) return Scan{.invalid=true,.all={}};
          return Scan{.all=findAll(text,spec,kMaxCounted,[&alive] { return alive.expired(); })};
        },
        [this,key,marks,alive=std::weak_ptr<int>(token)](Scan scan) {
          if (!m_scan || alive.lock()!=m_scan) return;
          m_scan.reset();
          auto& all=scan.all;
          if (all.state==Found::Stopped || !m_window) return;
          // A list of 100k matches takes milliseconds to free: a worker drops it.
          if (m_found && !m_found->ranges.empty())
            BlockingPool::instance().run([old=std::make_shared<std::vector<Selection>>(std::move(m_found->ranges))]{});
          m_found=FindMatches{.key=key,.ranges=std::move(all.ranges),.invalid=scan.invalid,
                              .tooComplex=all.state==Found::Limit};
          marks();
          showFindCount();
        });
    showFindCount();
  }

  void Editor::showFindCount() {
    if (!m_findBar) return;
    // Another document's count says nothing here; the same one's stays until the newer scan ends.
    if (!m_found || !m_built || m_found->key.page!=m_built) { m_findBar->setCount(std::nullopt); return; }
    ui::FindCount count;
    if (m_found->invalid) count.problem=ui::FindCount::Problem::InvalidPattern;
    else if (m_found->tooComplex) count.problem=ui::FindCount::Problem::TooComplex;
    count.more=m_found->ranges.size()>kMaxCounted;
    count.total=std::min(m_found->ranges.size(),kMaxCounted);
    if (m_found->key.revision==m_built->buffer->revision()) {
      const auto view=m_built->activeView();
      const auto hit=std::ranges::lower_bound(m_found->ranges,view.start(),{},&Selection::start);
      if (hit!=m_found->ranges.end() && hit->start()==view.start() && hit->end()==view.end())
        count.current=static_cast<std::size_t>(hit-m_found->ranges.begin())+1;
    }
    m_findBar->setCount(count);
  }

  std::optional<std::size_t> Editor::lineTarget(const Tab& t) const {
    if (!t || m_panel!=Panel::Quick || !m_query.starts_with(':')) return {};
    std::size_t line=0;
    const auto* end=m_query.data()+m_query.size();
    const auto parsed=std::from_chars(m_query.data()+1,end,line);
    if (parsed.ec!=std::errc{} || parsed.ptr!=end || !line || line>t->buffer->text().lines()) return {};
    return t->buffer->text().lineStart(line-1);
  }
}
