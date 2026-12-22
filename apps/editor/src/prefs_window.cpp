#include "prefs_window.h"

#include "app/app_window.h"
#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "design_tokens.h"
#include "i18n/i18n.h"
#include "languages.h"
#include "platform/input_events.h"
#include "render/render_target.h"
#include "text_style.h"
#include "ui/builders.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <cstdlib>
#include <format>
#include <set>

namespace editor {

  namespace {
    using Source = ResolvedIndent::Source;

    std::string tildePath(const std::filesystem::path& path) {
      const char* home = std::getenv("HOME");
      const std::string text = path.string();
      if (home != nullptr && *home != '\0' && text.starts_with(home)) return "~" + text.substr(std::string_view(home).size());
      return text;
    }

    std::vector<std::string> chordKeys(const KeyChord& chord) {
      std::vector<std::string> keys;
      const std::string label = keyChordDisplayLabel(chord);
      for (std::string_view rest = label; !rest.empty();) {
        const auto cut = rest.find(" + ");
        keys.emplace_back(rest.substr(0, cut));
        rest = cut == std::string_view::npos ? std::string_view() : rest.substr(cut + 3);
      }
      return keys;
    }

    std::string indentSummary(const Page& page) {
      return page.indent.style == IndentStyle::Tabs ? i18n::tr("editor.properties.tabs")
                                                    : i18n::tr("editor.properties.spaces", "count", page.indent.width);
    }

    std::string sourceWords(const Page& page) {
      switch (page.indent.source) {
      case Source::Document: return i18n::tr("editor.prefs.source.pick");
      case Source::EditorConfig: return ".editorconfig";
      case Source::File: return i18n::tr("editor.prefs.source.file");
      case Source::Language: return page.language;
      case Source::Default: return i18n::tr("editor.prefs.source.default");
      }
      return {};
    }

    std::unique_ptr<Node> ghostButton(std::string text, float s, std::function<void()> onClick) {
      return ui::button({.text = std::move(text),
                         .fontSize = Tokens::typeFootnote.size * s,
                         .variant = ButtonVariant::Ghost,
                         .radius = Style::scaledRadiusSm(s),
                         .height = Tokens::sizeControlS * s,
                         .onClick = std::move(onClick)});
    }

    // The labels of a choice, in the order of its values.
    std::vector<std::string> texts(std::initializer_list<const char*> keys) {
      std::vector<std::string> out;
      for (const char* key : keys) out.push_back(i18n::tr(key));
      return out;
    }

    std::string joined(const std::vector<std::string>& words) {
      std::string out;
      for (const auto& word : words) out += (out.empty() ? "" : " ") + word;
      return out;
    }

    std::vector<std::string> styleNames() { return texts({"editor.prefs.indent.spaces", "editor.properties.tabs"}); }
  } // namespace

  std::unique_ptr<Flex> keycaps(const KeyChord& chord, float s) {
    auto caps = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s});
    for (auto& key : chordKeys(chord)) caps->addChild(ui::keycap({.text = std::move(key), .scale = s}));
    return caps;
  }

  PrefsWindow::PrefsWindow(AppWindow& window, Host host)
      : m_window(window), m_host(std::move(host)), m_monoFonts(PrefsInspector::monoFamilies()),
        m_inspector(window,
                    {.title = i18n::tr("editor.prefs.title"),
                     .searchPlaceholder = i18n::tr("editor.prefs.search"),
                     .noResults = [](const std::string& query) { return i18n::tr("editor.prefs.no-results", "query", query); },
                     .groups = [this] {
                       auto out = groups();
                       auto languages = languageGroups();
                       auto keyboard = keyboardGroups();
                       std::ranges::move(languages, std::back_inserter(out));
                       std::ranges::move(keyboard, std::back_inserter(out));
                       return out;
                     },
                     .notices = [this] { return fileNotices(); },
                     .pages = [] {
                       return std::vector<PrefsInspector::Page>{
                           {.id = kLanguagesPane,
                            .title = i18n::tr("editor.prefs.languages.title"),
                            .hint = i18n::tr("editor.prefs.languages.hint")},
                           {.id = kKeyboardPane, .title = i18n::tr("editor.commands.shortcuts"), .hint = i18n::tr("editor.prefs.keyboard.hint")}};
                     },
                     .preview = [this](Renderer&, float s, float width, float height) { return preview(s, width, height); },
                     .previewKey = [this] { return m_host.settings().scheme; },
                     .firstKey = [this](const KeyboardEvent& event) { return captureKey(event); },
                     .paneChanged = [this] { m_capture = Idle{}; }}) {}

  std::string PrefsWindow::documentKey() const {
    const auto page = m_host.active();
    if (!page) return {};
    return std::format("{}\n{}\n{}\n{}\n{}", static_cast<const void*>(page.get()), page->title(), page->language,
                       indentSummary(*page), sourceWords(*page));
  }

  void PrefsWindow::documentChanged() {
    if (documentKey() != m_documentKey) {
      m_inspector.scheduleRefill();
      return;
    }
    const auto page = m_host.active();
    if (!page || !m_previewInput || page->buffer->revision() == m_previewRevision) return;
    m_previewRevision = page->buffer->revision();
    if (page->viewport) m_previewInput->reveal(page->view, page->viewport);
    else m_previewInput->reveal(page->view);
    m_window.invalidate();
  }

  void PrefsWindow::setCapture(Capture next) {
    m_capture = std::move(next);
    m_inspector.scheduleRefill();
  }

  bool PrefsWindow::captureKey(const KeyboardEvent& event) {
    if (std::holds_alternative<Idle>(m_capture)) return false;
    if (!event.pressed || event.repeat) return true;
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
      change([command](EditorSettings& x) { x.keys[command] = std::nullopt; });
      return true;
    }
    const bool modifierKey = (event.sym >= XKB_KEY_Shift_L && event.sym <= XKB_KEY_Hyper_R) ||
                             event.sym == XKB_KEY_ISO_Level3_Shift || event.sym == XKB_KEY_ISO_Level5_Shift;
    const bool functionKey = event.sym >= XKB_KEY_F1 && event.sym <= XKB_KEY_F24;
    // A plain or Shift-only key types text in the document.
    if (modifierKey || (mods & KeyMod::Super) != 0 || ((mods & (KeyMod::Ctrl | KeyMod::Alt)) == 0 && !functionKey)) return true;
    KeyChord chord{event.sym, mods};
    if (chord.sym >= 'A' && chord.sym <= 'Z') chord.sym += 'a' - 'A';
    if (chord.sym == XKB_KEY_ISO_Left_Tab) chord.sym = XKB_KEY_Tab;
    const bool letter = chord.sym >= 'a' && chord.sym <= 'z';
    if (isPrintableKey(chord.sym) && !letter) chord.modifiers &= ~KeyMod::Shift; // Ctrl+plus, not Ctrl+Shift+plus
    const AppCommand* owner = m_host.commands->holder(chord);
    if (owner != nullptr && owner->id != command && (replacing == nullptr || replacing->chord != chord)) {
      setCapture(Replacing{command, chord, owner->id});
      return true;
    }
    const std::string other = owner != nullptr && owner->id != command ? owner->id : std::string();
    setCapture(Idle{});
    change([command, chord, other](EditorSettings& x) {
      if (!other.empty()) x.keys[other] = std::nullopt;
      x.keys[command] = chord;
    });
    return true;
  }

  std::vector<PrefsInspector::Notice> PrefsWindow::fileNotices() const {
    std::vector<PrefsInspector::Notice> out;
    if (const auto& error = m_host.error()) {
      out.push_back({.title = i18n::tr("editor.prefs.error.title", "name", m_host.file.filename().string()),
                     .detail = error->line > 0 ? i18n::tr("editor.prefs.error.line", "line", error->line, "message", error->message)
                                               : i18n::tr("editor.prefs.error.detail", "message", error->message),
                     .action = i18n::tr("editor.prefs.error.show"),
                     .onAction = m_host.openFile});
    }
    return out;
  }

  std::unique_ptr<Node> PrefsWindow::schemeTiles(float s, float width) {
    const auto choices = desk::themes::themeChoices(*m_host.themes);
    const std::size_t perRow = 3;
    const float gap = Tokens::spaceP12 * s;
    const float tileW = std::floor((width - gap * static_cast<float>(perRow - 1)) / static_cast<float>(perRow));
    const float tileH = std::round(tileW * Tokens::componentTerminalThemeTileAspect);
    const std::string& current = m_host.settings().scheme;
    auto grid = ui::column({.align = FlexAlign::Start, .gap = Tokens::spaceP12 * s, .width = width});
    std::unique_ptr<Flex> row;
    const auto code = [&](const ThemePalette& colors) {
      auto swatch = ui::column({.align = FlexAlign::Start,
                                .padding = Tokens::spaceP8 * s,
                                .fill = fixedColorSpec(colors.view),
                                .radius = Style::scaledRadiusSm(s),
                                .width = tileW,
                                .height = tileH});
      // The widest sample line is 12 monospace columns of about 0.6 em.
      const float codeSize = std::min(Tokens::typeCaption.size * s, (tileW - 2.0F * Tokens::spaceP8 * s) / 7.6F);
      const auto line = [&](std::vector<std::pair<std::string, Color>> runs) {
        auto text = ui::row({.gap = 0.0F});
        for (auto& [part, color] : runs) {
          text->addChild(ui::label({.text = std::move(part),
                                    .fontSize = codeSize,
                                    .fontFamily = std::string(Tokens::fontMono),
                                    .color = fixedColorSpec(color)}));
        }
        swatch->addChild(std::move(text));
      };
      line({{"fn", colors.ansi[4]}, {" go() {", colors.label1}});
      line({{"  n = ", colors.label1}, {"4", colors.ansi[3]}, {";", colors.label1}});
      line({{"  say(", colors.label1}, {"\"hi\"", colors.ansi[2]}, {");", colors.label1}});
      return swatch;
    };
    for (std::size_t i = 0; i < choices.size(); ++i) {
      if (i % perRow == 0) {
        if (row) grid->addChild(std::move(row));
        row = ui::row({.gap = gap, .width = width});
      }
      const auto& choice = choices[i];
      row->addChild(PrefsInspector::tile(code(desk::themes::themePalette(choice.spec)), choice.name, choice.id == current, s, tileW,
                                         tileH, false, [this, id = choice.id](const InputArea::PointerData&) {
                                           change([id](EditorSettings& x) { x.scheme = id; });
                                         }));
    }
    if (choices.size() % perRow == 0) {
      grid->addChild(std::move(row));
      row = ui::row({.gap = gap, .width = width});
    }
    row->addChild(PrefsInspector::addTile(i18n::tr("editor.prefs.scheme.add"), s, tileW, tileH, [this](const InputArea::PointerData&) {
      if (m_host.openThemes) m_host.openThemes();
    }));
    grid->addChild(std::move(row));
    const auto at = std::ranges::find(choices, current, &desk::themes::ThemeChoice::id);
    std::optional<std::size_t> selected;
    if (at != choices.end()) selected = static_cast<std::size_t>(at - choices.begin());
    return m_inspector.withSelectionRing(std::move(grid),
                                         {.width = width,
                                          .tileW = tileW,
                                          .tileH = tileH,
                                          .perRow = perRow,
                                          .rows = (choices.size() + perRow) / perRow, // the Add scheme tile included
                                          .gap = gap,
                                          .rowGap = Tokens::spaceP12 * s},
                                         selected, s);
  }

  std::vector<PrefsWindow::Group> PrefsWindow::groups() const {
    const EditorSettings& now = m_host.settings();
    std::vector<Group> out;
    auto* self = const_cast<PrefsWindow*>(this);

    const auto toggle = [self](bool value, std::function<void(EditorSettings&, bool)> set) {
      return PrefsInspector::toggle(value, [self, set = std::move(set)](bool on) {
        self->change([&](EditorSettings& x) { set(x, on); });
      });
    };
    const auto stepper = [self](int value, int min, int max, std::string suffix, std::function<void(EditorSettings&, int)> set) {
      return PrefsInspector::stepper(value, min, max, std::move(suffix), [self, set = std::move(set)](int v) {
        self->change([&](EditorSettings& x) { set(x, v); });
      });
    };
    const auto segmented = [self](std::vector<std::string> labels, std::size_t selected,
                                  std::function<void(EditorSettings&, std::size_t)> set) {
      return PrefsInspector::segmented(std::move(labels), selected, [self, set = std::move(set)](std::size_t i) {
        self->change([&](EditorSettings& x) { set(x, i); });
      });
    };

    out.push_back({.pane = PrefsInspector::kMain,
                   .title = i18n::tr("editor.prefs.scheme.title"),
                   .rows = {{.label = i18n::tr("editor.prefs.scheme.title"),
                             .control = [self](float s, float w) { return self->schemeTiles(s, w); },
                             .wide = true, .keywords = i18n::tr("editor.prefs.scheme.keywords")}},
                   .bare = true,
                   .footer = i18n::tr("editor.prefs.scheme.footer")});

    {
      const std::string defaultFont = std::string(Tokens::fontMono).substr(0, std::string(Tokens::fontMono).find(','));
      const std::string current = now.font.empty() ? defaultFont : now.font;
      std::vector<std::string> fonts = m_monoFonts;
      auto at = std::ranges::find(fonts, current);
      if (at == fonts.end()) {
        fonts.push_back(i18n::tr("editor.prefs.text.font-missing", "font", current));
        at = fonts.end() - 1;
      }
      const auto selected = static_cast<std::size_t>(at - fonts.begin());
      const auto spacings = texts({"editor.prefs.text.compact", "editor.prefs.text.normal", "editor.prefs.text.roomy"});
      out.push_back(
          {PrefsInspector::kMain,
           i18n::tr("editor.prefs.text.title"),
           {{.label = i18n::tr("editor.prefs.text.font"),
             .control = PrefsInspector::select(fonts, selected,
                                               [self, fonts, defaultFont, installed = m_monoFonts.size()](std::size_t i) {
                                                 if (i >= installed) return;
                                                 self->change([&](EditorSettings& x) { x.font = fonts[i] == defaultFont ? std::string() : fonts[i]; });
                                               })},
            {.label = i18n::tr("editor.prefs.text.size"),
             .detail = i18n::tr("editor.prefs.text.size-detail"),
             .control = stepper(now.size, SettingsLimits::kFontSizeMin, SettingsLimits::kFontSizeMax, " px",
                                [](EditorSettings& x, int v) { x.size = v; }),
             .keywords = i18n::tr("editor.prefs.text.size-keywords")},
            {.label = i18n::tr("editor.prefs.text.spacing"),
             .control = segmented(spacings, static_cast<std::size_t>(now.lineSpacing),
                                  [](EditorSettings& x, std::size_t i) { x.lineSpacing = static_cast<LineSpacing>(i); }),
             .keywords = joined(spacings)},
            {.label = i18n::tr("editor.prefs.text.ligatures"),
             .detail = i18n::tr("editor.prefs.text.ligatures-detail"),
             .control = toggle(now.ligatures, [](EditorSettings& x, bool on) { x.ligatures = on; })},
            {.label = i18n::tr("editor.prefs.text.markdown"),
             .detail = i18n::tr("editor.prefs.text.markdown-detail"),
             .control = toggle(now.markdownInterfaceFont, [](EditorSettings& x, bool on) { x.markdownInterfaceFont = on; })}}});
    }

    {
      std::vector<std::string> names;
      const auto stylesOf = styleNames();
      std::string styles;
      for (const auto& [name, rule] : now.languages) {
        names.push_back(name);
        styles += " " + stylesOf[static_cast<std::size_t>(rule.style)];
      }
      out.push_back(
          {PrefsInspector::kMain,
           i18n::tr("editor.properties.indentation"),
           {{.label = i18n::tr("editor.prefs.indent.with"),
             .control = segmented(stylesOf, static_cast<std::size_t>(now.indentStyle),
                                  [](EditorSettings& x, std::size_t i) { x.indentStyle = static_cast<IndentStyle>(i); }),
             .keywords = joined(stylesOf)},
            {.label = i18n::tr("editor.prefs.indent.width"),
             .control = stepper(now.indentWidth, SettingsLimits::kIndentWidthMin, SettingsLimits::kIndentWidthMax, "",
                                [](EditorSettings& x, int v) { x.indentWidth = v; })},
            {.label = i18n::tr("editor.prefs.indent.match"),
             .detail = i18n::tr("editor.prefs.indent.match-detail"),
             .control = toggle(now.matchFile, [](EditorSettings& x, bool on) { x.matchFile = on; })},
            {.label = i18n::tr("editor.prefs.indent.editorconfig"),
             .detail = i18n::tr("editor.prefs.indent.editorconfig-detail"),
             .control = toggle(now.editorconfig, [](EditorSettings& x, bool on) { x.editorconfig = on; })},
            {.label = i18n::tr("editor.prefs.languages.title"),
             .detail = [&] {
               std::string text;
               for (const auto& name : names) text += (text.empty() ? "" : ", ") + name;
               return text;
             }(),
             .control = [self, count = names.size()](float s, float) -> std::unique_ptr<Node> {
               const float w = Tokens::sizeControlL * s;
               const float h = Tokens::sizeControlS * s;
               auto link = ui::row({.align = FlexAlign::Center,
                                    .justify = FlexJustify::End,
                                    .gap = Tokens::spaceP4 * s,
                                    .width = w,
                                    .height = h});
               link->addChild(ui::label({.text = i18n::tr("editor.prefs.languages.count", "count", count),
                                         .fontSize = Tokens::typeBody.size * s,
                                         .color = colorSpecFromRole(ColorRole::Label2)}));
               link->addChild(ui::glyph({.glyph = "chevron-right",
                                         .glyphSize = Tokens::sizeSymbolInline * s,
                                         .color = colorSpecFromRole(ColorRole::Label3)}));
               return link;
             },
             .onClick = [self] { self->m_inspector.showPane(kLanguagesPane); },
             .keywords = styles}}});
    }

    out.push_back({PrefsInspector::kMain,
                   i18n::tr("editor.prefs.editing.title"),
                   {{.label = i18n::tr("editor.prefs.editing.indent"),
                     .control = toggle(now.indentNewLines, [](EditorSettings& x, bool on) { x.indentNewLines = on; })},
                    {.label = i18n::tr("editor.prefs.editing.pairs"),
                     .control = toggle(now.closePairs, [](EditorSettings& x, bool on) { x.closePairs = on; })},
                    {.label = i18n::tr("editor.prefs.editing.trim"),
                     .control = toggle(now.trimTrailing, [](EditorSettings& x, bool on) { x.trimTrailing = on; })},
                    {.label = i18n::tr("editor.prefs.editing.newline"),
                     .control = toggle(now.finalNewline, [](EditorSettings& x, bool on) { x.finalNewline = on; })}}});

    const auto marks = texts({"editor.prefs.view.none", "editor.prefs.view.trailing", "editor.prefs.view.all"});
    Group view{PrefsInspector::kMain,
               i18n::tr("editor.prefs.view.title"),
               {{.label = i18n::tr("editor.view.line-numbers"),
                 .control = toggle(now.lineNumbers, [](EditorSettings& x, bool on) { x.lineNumbers = on; })},
                {.label = i18n::tr("editor.prefs.view.current-line"),
                 .control = toggle(now.currentLine, [](EditorSettings& x, bool on) { x.currentLine = on; })},
                {.label = i18n::tr("editor.prefs.view.brackets"),
                 .control = toggle(now.matchingBrackets, [](EditorSettings& x, bool on) { x.matchingBrackets = on; })},
                {.label = i18n::tr("editor.view.whitespace"),
                 .control = segmented(marks, static_cast<std::size_t>(now.whitespace),
                                      [](EditorSettings& x, std::size_t i) { x.whitespace = static_cast<ShowWhitespace>(i); }),
                 .keywords = joined(marks) + " " + i18n::tr("editor.prefs.view.whitespace-keywords")},
                {.label = i18n::tr("editor.view.wrap"), .control = toggle(now.wrap, [](EditorSettings& x, bool on) { x.wrap = on; })},
                {.label = i18n::tr("editor.prefs.view.guide"),
                 .control = toggle(now.guide, [](EditorSettings& x, bool on) { x.guide = on; })},
                {.label = i18n::tr("editor.view.limit-width"),
                 .detail = i18n::tr("editor.prefs.view.limit-detail"),
                 .control = toggle(now.limitWidth, [](EditorSettings& x, bool on) { x.limitWidth = on; })}}};
    if (now.guide || now.limitWidth) {
      view.rows.push_back({.label = i18n::tr("editor.prefs.view.column"),
                           .control = stepper(now.column, SettingsLimits::kColumnMin, SettingsLimits::kColumnMax, "",
                                              [](EditorSettings& x, int v) { x.column = v; })});
    }
    out.push_back(std::move(view));

    out.push_back({PrefsInspector::kMain,
                   i18n::tr("editor.prefs.files.title"),
                   {{.label = i18n::tr("editor.prefs.files.reopen"),
                     .control = toggle(now.reopen, [](EditorSettings& x, bool on) { x.reopen = on; })},
                    {.label = i18n::tr("editor.prefs.files.autosave"),
                     .detail = i18n::tr("editor.prefs.files.autosave-detail"),
                     .control = toggle(now.autosave, [](EditorSettings& x, bool on) { x.autosave = on; })},
                    {.label = i18n::tr("editor.prefs.files.ending"),
                     .control = segmented({"LF", "CRLF"}, static_cast<std::size_t>(now.newLineEnding),
                                          [](EditorSettings& x, std::size_t i) { x.newLineEnding = static_cast<LineEnding>(i); }),
                     .keywords = "LF CRLF " + i18n::tr("editor.properties.line-ending")}}});

    out.push_back(
        {PrefsInspector::kMain,
         "",
         {{.label = i18n::tr("editor.commands.shortcuts"),
           .control = [self](float s, float) -> std::unique_ptr<Node> {
             const float w = Tokens::sizeControlM * s;
             const float h = Tokens::sizeControlS * s;
             auto link = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .width = w, .height = h});
             link->addChild(ui::glyph({.glyph = "chevron-right",
                                       .glyphSize = Tokens::sizeSymbolInline * s,
                                       .color = colorSpecFromRole(ColorRole::Label3)}));
             return link;
           },
           .onClick = [self] { self->m_inspector.showPane(kKeyboardPane); },
           .keywords = i18n::tr("editor.prefs.keyboard.keywords")},
          {.label = i18n::tr("editor.prefs.file.title"),
           .detail = tildePath(m_host.file),
           .control = [self](float s, float) -> std::unique_ptr<Node> {
             return ghostButton(i18n::tr("editor.prefs.file.open"), s, [self] { self->m_host.openFile(); });
           }}}});
    return out;
  }

  std::vector<PrefsWindow::Group> PrefsWindow::languageGroups() const {
    const EditorSettings& now = m_host.settings();
    auto* self = const_cast<PrefsWindow*>(this);
    Group group{.pane = kLanguagesPane, .title = "", .rows = {}};
    for (const auto& [name, rule] : now.languages) {
      group.rows.push_back(
          {.label = name,
           .control = [self, name, rule](float s, float w) -> std::unique_ptr<Node> {
             auto box = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
             box->addChild(PrefsInspector::segmented(styleNames(), static_cast<std::size_t>(rule.style), [self, name](std::size_t i) {
               self->change([&](EditorSettings& x) {
                 if (auto it = x.languages.find(name); it != x.languages.end()) it->second.style = static_cast<IndentStyle>(i);
               });
             })(s, w));
             box->addChild(PrefsInspector::stepper(rule.width, SettingsLimits::kIndentWidthMin, SettingsLimits::kIndentWidthMax, "",
                                                   [self, name](int v) {
                                                     self->change([&](EditorSettings& x) {
                                                       if (auto it = x.languages.find(name); it != x.languages.end()) it->second.width = v;
                                                     });
                                                   })(s, w));
             return box;
           },
           .reveal = {.glyph = "x",
                      .tooltip = i18n::tr("editor.prefs.languages.remove", "language", name),
                      .onClick = [self, name] { self->change([&](EditorSettings& x) { x.languages.erase(name); }); }}});
    }
    group.rows.push_back(
        {.label = i18n::tr("editor.prefs.languages.add"),
         .control = [self](float s, float w) -> std::unique_ptr<Node> {
           auto line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
           line->addChild(ui::glyph({.glyph = "plus",
                                     .glyphSize = Tokens::sizeSymbolInline * s,
                                     .color = colorSpecFromRole(ColorRole::AccentText)}));
           line->addChild(ui::label({.text = i18n::tr("editor.prefs.languages.add"),
                                     .fontSize = Tokens::typeBody.size * s,
                                     .color = colorSpecFromRole(ColorRole::AccentText)}));
           return ui::inputArea({.cursorShape = ::CursorShape::Pointer,
                                 .width = w,
                                 .height = Tokens::sizeControlM * s,
                                 .onClick = [self](const InputArea::PointerData& at) {
                                   std::vector<std::string> available;
                                   for (const auto& language : languages()) {
                                     const std::string name(language.name);
                                     if (!self->m_host.settings().languages.contains(name)) available.push_back(name);
                                   }
                                   std::ranges::sort(available);
                                   std::vector<ContextMenuControlEntry> entries;
                                   for (std::size_t i = 0; i < available.size(); ++i) {
                                     entries.push_back({.id = static_cast<std::int32_t>(i + 1), .label = available[i]});
                                   }
                                   if (entries.empty()) return;
                                   self->m_window.openContextMenu(std::move(entries), at.sceneX, at.sceneY,
                                                                  [self, available](std::int32_t id) {
                                                                    const auto index = static_cast<std::size_t>(id - 1);
                                                                    if (index >= available.size()) return;
                                                                    self->change([&](EditorSettings& x) {
                                                                      x.languages[available[index]] = {x.indentStyle, x.indentWidth};
                                                                    });
                                                                  },
                                                                  AppWindow::ContextMenuOrigin::Button);
                                 }},
                                std::move(line));
         },
         .wide = true});
    return {std::move(group)};
  }

  std::vector<PrefsWindow::Group> PrefsWindow::keyboardGroups() const {
    auto* self = const_cast<PrefsWindow*>(this);
    const EditorSettings& now = m_host.settings();
    const CommandTable& table = *m_host.commands;
    std::vector<std::string> order;
    for (const auto& command : table.commands()) {
      if (std::ranges::find(order, command.group) == order.end()) order.push_back(command.group);
    }
    const auto labelOf = [&](const std::string& id) {
      const auto* command = table.find(id);
      return command != nullptr ? command->label : id;
    };
    std::vector<Group> out;
    for (const auto& group : order) {
      Group page{.pane = kKeyboardPane, .title = table.groupTitle(group), .rows = {}};
      for (const auto& command : table.commands()) {
        if (command.group != group) continue;
        const std::string id = command.id;
        std::string prompt;
        if (const auto* r = std::get_if<Recording>(&m_capture); r != nullptr && r->command == id) {
          prompt = i18n::tr("editor.prefs.keyboard.type");
        } else if (const auto* q = std::get_if<Replacing>(&m_capture); q != nullptr && q->command == id) {
          prompt = i18n::tr("editor.prefs.keyboard.used", "command", labelOf(q->other));
        }
        const bool active = !prompt.empty();
        const auto chord = command.shortcut;
        const bool changed = now.keys.contains(id);
        if (!active && !chord) prompt = i18n::tr("editor.prefs.keyboard.none");
        page.rows.push_back(
            {.label = command.label,
             .control = [self, id, chord, prompt, active, changed](float s, float w) -> std::unique_ptr<Node> {
               auto box = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
               if (changed && !active) {
                 box->addChild(ghostButton(i18n::tr("editor.prefs.keyboard.reset"), s, [self, id] {
                   self->m_capture = Idle{};
                   self->change([&](EditorSettings& x) { x.keys.erase(id); });
                 }));
               }
               if (!prompt.empty()) {
                 box->addChild(ui::label({.text = prompt,
                                          .fontSize = Tokens::typeBody.size * s,
                                          .color = colorSpecFromRole(active ? ColorRole::AccentText : ColorRole::Label2),
                                          .maxWidth = w * 0.6F,
                                          .maxLines = 1,
                                          .ellipsize = TextEllipsize::End}));
               } else {
                 box->addChild(keycaps(*chord, s));
               }
               return box;
             },
             .onClick = [self, id] { self->setCapture(Recording{id}); },
             .keywords = chord ? keyChordDisplayLabel(*chord) : std::string()});
      }
      out.push_back(std::move(page));
    }
    return out;
  }

  std::unique_ptr<Node> PrefsWindow::preview(float s, float width, float height) const {
    const EditorSettings& settings = m_host.settings();
    auto page = m_host.active();
    if (!page) page = std::make_shared<Page>();
    const auto scheme = m_host.scheme();
    const auto style = textStyle(settings, scheme, *page, s);
    const float radius = Style::scaledRadius(Tokens::radiusR16, s);
    const float gutterWidth = settings.lineNumbers ? 52.0F * s : 0.0F;
    const float footerHeight = 40.0F * s;
    const float bodyHeight = std::max(0.0F, height - footerHeight);
    auto card = ui::column({.align = FlexAlign::Stretch,
                            .fill = style.themed ? fixedColorSpec(style.palette.view) : colorSpecFromRole(ColorRole::View),
                            .radius = radius,
                            .clipChildren = true,
                            .width = width,
                            .height = height});
    card->setClipRadii(Radii{radius, radius, radius, radius});

    const std::weak_ptr<bool> alive = m_alive;
    auto* self = const_cast<PrefsWindow*>(this);
    const Selection selection = page->view;
    auto field = std::make_unique<desk::text::DocumentInput>(page->buffer, selection, true);
    auto* input = field.get();
    if (page->viewport) field->reveal(selection, page->viewport);
    else field->reveal(selection);
    auto* surface = m_window.surface();
    ScaledRenderer measure(m_host.context(), surface ? surface->renderTarget().contentScale() : 1.0F);
    const float advance = characterAdvance(style, measure);
    const auto layout = fieldLayout(style, settings, advance, width, gutterWidth);
    field->setSize(std::max(0.0F, width - layout.spacer), bodyHeight);
    field->setFlexGrow(1.0F);
    styleField(*field, style, settings, *page, [alive, self, input] {
      if (alive.expired()) return;
      input->refreshMarkup();
      self->m_window.invalidate();
    });
    self->m_previewInput = input;
    self->m_previewRevision = page->buffer->revision();
    self->m_documentKey = documentKey();
    field->setHorizontalPadding(layout.padding);
    auto numbers = fieldChrome(style, settings, layout, advance, gutterWidth, bodyHeight);
    field->onViewport([alive, self, input, document = page->buffer, update = std::move(numbers.update)] {
      if (alive.expired()) return;
      auto* target = self->m_window.surface();
      ScaledRenderer renderer(self->m_host.context(), target ? target->renderTarget().contentScale() : 1.0F);
      update(*input, *document, renderer);
    });
    auto body = ui::row({.align = FlexAlign::Stretch, .clipChildren = true, .width = width, .height = bodyHeight});
    body->addChild(ui::node({.width = layout.spacer}));
    body->addChild(std::move(field));
    auto gutter = std::move(numbers.node);
    gutter->setParticipatesInLayout(false);
    gutter->setSize(gutterWidth, bodyHeight);
    gutter->setPosition(layout.gutterX, 0.0F);
    body->addChild(std::move(gutter));
    card->addChild(std::move(body));

    std::string name = settings.scheme;
    for (const auto& choice : desk::themes::themeChoices(*m_host.themes)) {
      if (choice.id == settings.scheme) name = choice.name;
    }
    const std::string fontName = settings.font.empty()
                                     ? std::string(Tokens::fontMono).substr(0, std::string(Tokens::fontMono).find(','))
                                     : settings.font;
    const float meta = Tokens::typeFootnote.size * s;
    auto footer = ui::row({.align = FlexAlign::Center,
                           .gap = Tokens::spaceP8 * s,
                           .paddingH = Tokens::spaceP16 * s,
                           .width = width,
                           .height = footerHeight});
    const float dot = Tokens::spaceP8 * s;
    footer->addChild(ui::column({.fill = fixedColorSpec(style.palette.accent), .radius = dot / 2.0F, .width = dot, .height = dot}));
    footer->addChild(ui::label({.text = name, .fontSize = meta, .fontWeight = FontWeight::SemiBold,
                                .color = fixedColorSpec(style.palette.label1)}));
    footer->addChild(ui::label({.text = "·  " + fontName + " " + std::to_string(settings.size) + "  ·  " +
                                        i18n::tr("editor.prefs.source.summary", "indent", indentSummary(*page), "source", sourceWords(*page)) + "  ·  " + page->title(),
                                .fontSize = meta,
                                .fontWeight = FontWeight::Medium,
                                .color = fixedColorSpec(style.palette.label2),
                                .maxLines = 1,
                                .ellipsize = TextEllipsize::End,
                                .flexGrow = 1.0F}));
    card->addChild(std::move(footer));
    return card;
  }

} // namespace editor
