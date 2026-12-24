#include "page.h"

#include "page_marks.h"

#include "core/input/cursor_shape.h"
#include "core/input/key_modifiers.h"
#include "core/input/key_symbols.h"
#include "core/text_clipboard.h"
#include "i18n/i18n.h"
#include "notes/note.h"
#include "protocols/uri.h"
#include "render/core/async_texture_cache.h"
#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"
#include "time/time_format.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/signal.h"
#include "ui/style.h"
#include "ui/text/document_input.h"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <format>
#include <glib.h>
#include <limits>
#include <utility>

namespace notes {

  namespace {

    using desk::text::DocumentInput;
    using Date = std::chrono::year_month_day;

    Date today() {
      const std::time_t now = std::time(nullptr);
      std::tm local{};
      localtime_r(&now, &local);
      return Date(
          std::chrono::year(local.tm_year + 1900), std::chrono::month(static_cast<unsigned>(local.tm_mon + 1)),
          std::chrono::day(static_cast<unsigned>(local.tm_mday))
      );
    }

    std::string timeText(const marks::When& when, const Date& now) {
      const auto days = (std::chrono::sys_days(when.date) - std::chrono::sys_days(now)).count();
      const std::string clock =
          when.time ? std::format("{:02}:{:02}", when.time->count() / 60, when.time->count() % 60) : std::string();
      if (days == 0) {
        return when.time ? clock : i18n::tr("notes.page.today");
      }
      std::tm tm{};
      tm.tm_year = static_cast<int>(when.date.year()) - 1900;
      tm.tm_mon = static_cast<int>(static_cast<unsigned>(when.date.month())) - 1;
      tm.tm_mday = static_cast<int>(static_cast<unsigned>(when.date.day()));
      tm.tm_wday = static_cast<int>(std::chrono::weekday(std::chrono::sys_days(when.date)).c_encoding());
      std::string out = formatStrftime(days > 0 && days < 7 ? "%a" : "%-d %b", tm);
      return when.time ? out + " " + clock : out;
    }

    TextSpan typeSpan(const Tokens::Type& type, float scale) {
      TextSpan out;
      out.size = type.size * scale;
      out.weight = static_cast<FontWeight>(type.weight);
      out.tracking = type.tracking;
      out.lineHeight = type.line * scale;
      return out;
    }

    std::uint32_t packed(float r, float g, float b, float a) {
      const auto byte = [](float v) { return static_cast<std::uint32_t>(std::lround(std::clamp(v, 0.0F, 1.0F) * 255.0F)); };
      return (byte(r) << 24U) | (byte(g) << 16U) | (byte(b) << 8U) | byte(a);
    }

    // Without a trailing separator, so that relative paths come out whole.
    std::filesystem::path normal(const std::filesystem::path& path) {
      std::filesystem::path out = path.lexically_normal();
      return out.has_filename() ? out : out.parent_path();
    }

    constexpr const char* kFull = "notes.page.full";
    constexpr const char* kNotCopied = "notes.page.copy-failed";

  } // namespace

  class PageView;

  // A line of a note, and a byte of it, where files go: taken when the user picks, drops or pastes them.
  struct Place {
    std::uint64_t note = 0;
    std::size_t line = 0;
    std::string content;
    std::size_t column = 0;
    bool end = false; // the empty line after the last line break
  };

  struct PageState : std::enable_shared_from_this<PageState> {
    PageEvents events;
    std::filesystem::path root; // the Notes folder
    std::shared_ptr<desk::text::Document> document = std::make_shared<desk::text::Document>();
    std::filesystem::path folder;
    std::uint64_t note = 0;
    bool editable = false;
    float scale = 1.0F;
    std::size_t room = desk::notes::kMaxEditableBytes;
    // Where the last view stood, for the next one.
    desk::text::Selection selection;
    std::optional<desk::text::Viewport> viewport;
    bool focusWanted = false;
    PageView* view = nullptr;
    // The bytes show() gave when they are no UTF-8 text: the document holds a readable copy, read-only.
    std::optional<std::string> raw;
    const char* notice = nullptr; // the quiet line's words, until the next edit

    // The file a relative or absolute target names, when it lies below the Notes folder.
    [[nodiscard]] std::optional<std::filesystem::path> fileOf(std::string_view target) const {
      const auto path = desk::notes::targetPath(target);
      if (!path) {
        return std::nullopt;
      }
      std::filesystem::path file = normal(folder / *path);
      const std::filesystem::path below = file.lexically_relative(root);
      if (below.empty() || below == "." || *below.begin() == "..") {
        return std::nullopt;
      }
      return file;
    }

    // The bytes of line `line` without its ending.
    [[nodiscard]] std::string lineText(std::size_t line) const {
      const desk::text::Snapshot& text = document->text();
      const std::size_t start = text.lineStart(line);
      const std::size_t next = line + 1 < text.lines() ? text.lineStart(line + 1) : text.size();
      std::string out = text.read(start, next - start);
      while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) {
        out.pop_back();
      }
      return out;
    }

    [[nodiscard]] Files filesFor(std::size_t byte) {
      const desk::text::Snapshot& text = document->text();
      Place place;
      place.note = note;
      place.line = text.lineAt(std::min(byte, text.size()));
      place.content = lineText(place.line);
      place.column = std::min(byte - text.lineStart(place.line), place.content.size());
      place.end = place.content.empty() && place.line + 1 == text.lines();
      return [state = weak_from_this(), place](std::vector<desk::notes::Attachment> files) {
        if (const auto alive = state.lock()) {
          alive->add(place, std::move(files));
        }
      };
    }

    void add(const Place& place, std::vector<desk::notes::Attachment> files) {
      if (files.empty() || !events.copy) {
        return;
      }
      events.copy(std::move(files), [state = weak_from_this(), place](const Copied& copied) {
        if (const auto alive = state.lock()) {
          alive->arrived(place, copied);
        }
      });
    }

    void say(const char* words); // on the quiet line
    void arrived(const Place& place, const Copied& copied);
    void insert(const Place& place, const std::vector<std::filesystem::path>& files);

    static std::vector<marks::Attached>
    named(const std::vector<std::filesystem::path>& files, const std::filesystem::path& root, const std::filesystem::path& folder) {
      std::filesystem::path below = normal(folder).lexically_relative(root);
      if (below == ".") {
        below.clear();
      }
      std::vector<marks::Attached> out;
      out.reserve(files.size());
      for (const std::filesystem::path& file : files) {
        out.push_back(marks::attached(file, below));
      }
      return out;
    }

    // The same change as insert() makes, as line edits of a note that is not on the page.
    static std::vector<desk::notes::LineEdit> lineEdits(const Place& place, const std::vector<marks::Attached>& files) {
      marks::Dropped dropped = marks::dropped(place.content, place.column, files);
      std::vector<desk::notes::LineEdit> edits;
      if (place.end) {
        // No line of the note is this one: everything goes to its end.
        if (!dropped.content.empty()) {
          edits.emplace_back(desk::notes::AddLine{std::nullopt, std::move(dropped.content)});
        }
        for (std::string& line : dropped.after) {
          edits.emplace_back(desk::notes::AddLine{std::nullopt, std::move(line)});
        }
        return edits;
      }
      desk::notes::LineRef after{place.content, place.line};
      if (dropped.content != place.content) {
        edits.emplace_back(desk::notes::ChangeLine{after, dropped.content});
        after.content = std::move(dropped.content);
      }
      for (std::string& line : dropped.after) {
        edits.emplace_back(desk::notes::AddLine{after, line});
        after = {std::move(line), after.index + 1};
      }
      return edits;
    }
  };

  // The scene of one window build: the field, what is drawn over it for the marks, and the tools.
  class PageView final : public Node {
  public:
    explicit PageView(std::shared_ptr<PageState> state) : m_state(std::move(state)) {
      setClipChildren(true);
      m_paletteConn = paletteChanged().connect([this] {
        m_spans.reset();
        markLayoutDirty();
      });
      m_state->view = this;
      reload();
    }

    ~PageView() override {
      if (m_state->view == this) {
        handOver();
        m_state->view = nullptr;
      }
    }

    // Where this view stands, for the next one.
    void handOver() {
      m_state->selection = m_field->selection();
      m_state->viewport = m_field->viewport();
      m_state->focusWanted = m_state->focusWanted || m_field->inputArea()->focused();
    }

    // A new field: another note, or another scale.
    void reload() {
      if (m_field != nullptr) {
        m_state->focusWanted = m_state->focusWanted || m_field->inputArea()->focused();
        (void)removeChild(m_field);
        m_field = nullptr;
      }
      if (m_tools != nullptr) {
        (void)removeChild(m_tools);
        m_tools = nullptr;
      }
      m_checks.clear();
      m_bullets.clear();
      m_keys.clear();
      m_links.clear();
      m_chips.clear();
      m_pictures.clear();
      m_hint = nullptr;
      if (m_quiet != nullptr) {
        (void)removeChild(m_quiet);
        m_quiet = nullptr;
      }
      m_spans.reset();
      m_padding = -1.0F; // the new field has none yet

      const float s = m_state->scale;
      auto field = std::make_unique<DocumentInput>(m_state->document, m_state->selection, !m_state->editable);
      m_field = field.get();
      m_field->setFontSize(Tokens::typeReading.size * s);
      m_field->setSpans([this](std::string_view page, std::size_t first) { return spansFor(page, first); });
      setRoom();
      // With nothing of the page's own open, Escape leaves the text, and the window takes the next one.
      m_field->onCommand([this](std::uint32_t symbol, std::uint32_t modifiers) {
        pasting(symbol, modifiers);
        auto* dispatcher = InputDispatcher::owning(this);
        if (!KeySymbol::isEscape(symbol) || modifiers != 0 || m_field->composing() || dispatcher == nullptr) {
          return false;
        }
        dispatcher->setFocus(nullptr);
        return true;
      });
      m_field->setEditFilter([this](const DocumentInput::EditKey& key, const desk::text::Snapshot&, desk::text::Selection view) {
        return filter(key, view);
      });
      m_field->onEdit([this] {
        showNotice(nullptr);
        if (m_state->events.edited) {
          m_state->events.edited();
        }
      });
      m_field->onViewport([this] {
        if (!m_laying) {
          sync();
        }
      });
      addChild(std::move(field));
      // Again, now that the marks are known: the caret leaves a concealed one.
      m_field->reveal(m_state->selection, m_state->viewport);
      if (m_state->editable) {
        buildTools();
      }
      if (m_state->notice != nullptr) {
        buildNotice();
      }
      markLayoutDirty();
    }

    void focus() {
      m_state->focusWanted = true;
      applyFocus();
    }

    [[nodiscard]] DocumentInput& field() { return *m_field; }

    void setRoom() { m_field->setByteLimit(m_state->room, [this] { showNotice(kFull); }); }

    // Whether the times were read on an earlier day.
    [[nodiscard]] bool stale() const { return m_today != today(); }

    // The text or what its targets name changed under the field.
    void reread() {
      m_spans.reset();
      markLayoutDirty();
    }

    // One quiet line over the text's end; gone with the next edit.
    void showNotice(const char* words) {
      if (words == m_state->notice && (words == nullptr) == (m_quiet == nullptr)) {
        return;
      }
      m_state->notice = words;
      if (m_quiet != nullptr) {
        (void)removeChild(m_quiet);
        m_quiet = nullptr;
      }
      if (words != nullptr) {
        buildNotice();
      }
      markLayoutDirty();
    }

    // The document byte nearest to a point of the scene, in the loaded text.
    [[nodiscard]] std::size_t byteAt(float sceneX, float sceneY) {
      float x = 0.0F;
      float y = 0.0F;
      (void)Node::mapFromScene(m_field, sceneX, sceneY, x, y);
      (void)spansFor(m_field->value(), m_field->firstByte());
      const std::size_t base = m_field->firstByte();
      const std::string& page = m_field->value();
      const auto below = std::ranges::find_if(m_lines, [&](const marks::Line& line) {
        const auto stop = m_field->visibleAt(base + line.end);
        return stop && y < stop->y + stop->height;
      });
      if (below == m_lines.end()) {
        return base + page.size();
      }
      std::size_t best = below->end;
      std::pair<float, float> distance{std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
      for (std::size_t at = below->first; at <= below->end; ++at) {
        if (at < page.size() && (static_cast<unsigned char>(page[at]) & 0xC0U) == 0x80U) {
          continue;
        }
        if (const auto stop = m_field->visibleAt(base + at)) {
          const std::pair<float, float> here{
              std::max({0.0F, stop->y - y, y - stop->y - stop->height}), std::abs(stop->x - x)
          };
          if (here < distance) {
            distance = here;
            best = at;
          }
        }
      }
      return base + best;
    }

    [[nodiscard]] bool takes(float sceneX, float sceneY) const {
      return m_state->editable && containsScenePoint(sceneX, sceneY);
    }

  private:
    // Ctrl+V or Shift+Insert with no text to paste: the window looks for a picture.
    void pasting(std::uint32_t symbol, std::uint32_t modifiers) {
      const bool ctrl = (modifiers & KeyMod::Ctrl) != 0;
      const bool chord = (ctrl && (symbol == 'v' || symbol == 'V'))
          || (!ctrl && (modifiers & KeyMod::Shift) != 0 && KeySymbol::isInsert(symbol));
      if (!chord || !m_state->editable || m_field->composing() || !m_state->events.pastePicture) {
        return;
      }
      if (auto* clipboard = Input::textClipboard(); clipboard != nullptr && clipboard->clipboardText()) {
        return;
      }
      m_state->events.pastePicture(m_state->filesFor(m_field->selection().caret));
    }

    struct Check {
      InputArea* area = nullptr;
      Box* ring = nullptr;
      Glyph* tick = nullptr;
      std::size_t line = 0;
    };
    struct Key {
      InputArea* area = nullptr; // the margin
      InputArea* row = nullptr;  // the line itself, under everything on it
      Box* words = nullptr;      // where the tip stands beside
      Box* bar = nullptr;
      std::size_t line = 0;
      bool key = false;
      bool overMargin = false;
      bool overRow = false;
    };
    struct LinkArea {
      InputArea* area = nullptr;
      std::string target;
    };
    struct Chip {
      Box* back = nullptr;
      Label* label = nullptr;
    };
    struct Picture {
      Box* back = nullptr;
      Image* image = nullptr;
      std::string path;
    };

    void doLayout(Renderer& renderer) override {
      m_laying = true;
      const float s = m_state->scale;
      const float margin = Tokens::componentNoteMargin * s;
      const float column = std::max(0.0F, std::min(Tokens::componentPageColumn * s, width() - 2.0F * margin));
      if (m_renderer != &renderer || m_textScale != renderer.textScale() || m_column != column || m_today != today()) {
        m_renderer = &renderer;
        m_textScale = renderer.textScale();
        m_column = column;
        m_today = today();
        m_spans.reset();
      }

      const float top = std::max(0.0F, Tokens::componentNoteTop * s - Style::spaceSm);
      m_field->setPosition(0.0F, top);
      m_field->setSize(width(), std::max(0.0F, height() - top));
      const float padding = Input::paddingForTextWidth(width(), width() - 2.0F * margin);
      if (m_padding != padding) {
        m_padding = padding;
        m_field->setHorizontalPadding(padding);
      }
      m_field->setTextWidthLimit(column);
      float covered =
          m_tools != nullptr ? (Tokens::componentNoteToolsHeight + Tokens::componentNoteToolsBottom) * s + Tokens::spaceP8 : 0.0F;
      LayoutSize quiet{};
      if (m_quiet != nullptr) {
        quiet = m_quiet->measure(renderer, LayoutConstraints{});
        covered += quiet.height + Tokens::spaceP8;
      }
      m_field->setBottomRightClearance(width(), covered);
      if (!m_spans) {
        m_field->refreshMarkup();
      }
      m_field->layout(renderer);
      sync();

      if (m_tools != nullptr) {
        const LayoutSize size = m_tools->measure(renderer, LayoutConstraints{});
        m_tools->setSize(size.width, size.height);
        m_tools->setRadius(Style::pillRadius(size.width, size.height));
        m_tools->setPosition(margin, height() - size.height - Tokens::componentNoteToolsBottom * s);
        m_tools->layout(renderer);
      }
      if (m_quiet != nullptr) {
        m_quiet->setSize(quiet.width, quiet.height);
        m_quiet->setRadius(Style::pillRadius(quiet.width, quiet.height));
        m_quiet->setPosition(margin, height() - covered);
        m_quiet->layout(renderer);
      }
      m_laying = false;
      applyFocus();
    }

    void applyFocus() {
      if (!m_state->focusWanted) {
        return;
      }
      if (auto* dispatcher = InputDispatcher::owning(this)) {
        m_state->focusWanted = false;
        dispatcher->setFocus(m_field->inputArea());
      }
    }

    marks::Look look() {
      const float s = m_state->scale;
      marks::Look out;
      out.body = typeSpan(Tokens::typeReading, s);
      out.title = typeSpan(Tokens::typeLarge, s);
      out.section = typeSpan(Tokens::typeTitle2, s);
      out.listLine = Tokens::componentNoteRow * s;
      out.pictureLine = (Tokens::componentNotePictureHeight + Tokens::componentNotePictureGap) * s;
      // A hair short of the column: a blank of exactly its width may wrap.
      out.pictureWidth = std::max(0.0F, m_column - 1.0F);
      out.indent = Tokens::componentNoteIndent * s;
      out.chipGap = Tokens::componentNoteChipGap * s;
      out.afterTitle = Tokens::spaceP16 * s;
      out.beforeSection = Tokens::spaceP20 * s;
      out.afterSection = Tokens::spaceP8 * s;
      const Color faint = resolveColorSpec(colorSpecFromRole(ColorRole::Label2), this);
      const Color ink = resolveColorSpec(colorSpecFromRole(ColorRole::Label1), this);
      out.doneInk = packed(faint.r, faint.g, faint.b, ink.a > 0.0F ? faint.a / ink.a : faint.a);
      const Color accent = resolveColorSpec(colorSpecFromRole(ColorRole::AccentText), this);
      out.linkInk = packed(accent.r, accent.g, accent.b, ink.a > 0.0F ? accent.a / ink.a : accent.a);
      out.chipWidth = [this](const marks::When& when) { return chipWidth(timeText(when, m_today)); };
      return out;
    }

    float chipWidth(const std::string& text) {
      if (m_renderer == nullptr) {
        return 0.0F;
      }
      const float s = m_state->scale;
      TextFont font;
      font.weight = FontWeight::SemiBold;
      font.features = "tnum";
      return std::ceil(m_renderer->measureText(text, Tokens::typeFootnote.size * s, font).width)
          + 2.0F * Tokens::componentNoteChipPadding * s;
    }

    std::shared_ptr<const TextSpans> spansFor(std::string_view page, std::size_t first) {
      const auto revision = m_state->document->revision();
      if (m_spans && first == m_spanFirst && revision == m_spanRevision && page == m_spanText) {
        return m_spans;
      }
      const desk::text::Snapshot& text = m_state->document->text();
      const std::size_t start = text.lineStart(text.lineAt(first));
      std::string_view fence = marks::fenceAfter(text.read(0, start), {});
      fence = marks::fenceAfter(text.read(start, first - start), fence);
      m_spanText = page;
      m_spanFirst = first;
      m_spanRevision = revision;
      m_lines = marks::parse(m_spanText, fence, start != first, [this](std::string_view target) {
        return m_state->fileOf(target).has_value();
      });
      m_spans = std::make_shared<const TextSpans>(marks::spans(m_lines, look()));
      return m_spans;
    }

    std::optional<DocumentInput::Replacement> filter(const DocumentInput::EditKey& key, desk::text::Selection view) {
      if (!m_state->editable) {
        return std::nullopt;
      }
      const std::size_t base = m_field->firstByte();
      (void)spansFor(m_field->value(), base);
      const marks::Cursor at{view.anchor - base, view.caret - base};
      const std::string& page = m_field->value();
      std::optional<marks::Edit> edit;
      switch (key.kind) {
      case DocumentInput::EditKey::Kind::Text:
        edit = marks::typed(page, m_lines, at, key.text);
        break;
      case DocumentInput::EditKey::Kind::Enter:
        edit = marks::enter(page, m_lines, at);
        break;
      case DocumentInput::EditKey::Kind::Backspace:
        edit = marks::backspace(page, m_lines, at);
        break;
      case DocumentInput::EditKey::Kind::Delete:
        edit = marks::del(page, m_lines, at);
        break;
      }
      if (!edit) {
        return std::nullopt;
      }
      return replacement(base, std::move(*edit));
    }

    static DocumentInput::Replacement replacement(std::size_t base, marks::Edit edit) {
      return {
          {base + edit.first, base + edit.last},
          std::move(edit.text),
          {base + edit.anchor, base + edit.caret}
      };
    }

    // An edit by a tool or a click; `make` sees the loaded page and the selection cut to it.
    template <typename Make> void act(Make make) {
      if (!m_state->editable || m_field->composing()) {
        return;
      }
      const std::size_t base = m_field->firstByte();
      (void)spansFor(m_field->value(), base);
      const auto view = m_field->selection();
      const std::size_t size = m_field->value().size();
      const bool inside = view.start() >= base && view.end() <= base + size;
      const auto cut = [&](std::size_t at) { return std::min(at > base ? at - base : 0, size); };
      std::optional<marks::Edit> edit = make(m_field->value(), m_lines, marks::Cursor{cut(view.anchor), cut(view.caret)});
      if (!edit) {
        return;
      }
      auto change = replacement(base, std::move(*edit));
      if (!inside) {
        // A selection elsewhere in the note stays where it is, moved by what the edit added above it.
        const auto moved = [&](std::size_t at) {
          return at <= change.range.start() ? at : at + change.text.size() - (change.range.end() - change.range.start());
        };
        change.after = {moved(view.anchor), moved(view.caret)};
      }
      (void)m_field->apply(change);
      focus();
    }

    void buildTools() {
      const float s = m_state->scale;
      auto row = ui::row({
          .align = FlexAlign::Center,
          .gap = Tokens::componentNoteToolsGap * s,
          .paddingV = (Tokens::componentNoteToolsHeight - Tokens::componentNoteToolsTarget) * 0.5F * s,
          .paddingH = Tokens::spaceP8 * s,
          .fill = colorSpecFromRole(ColorRole::Popover),
          .border = colorSpecFromRole(ColorRole::Separator),
          .borderWidth = Tokens::spaceP2 * 0.5F * s,
      });
      row->setElevation(&Tokens::elevationE3, s);
      const auto tool = [this, &row, s](const char* glyph, const char* name, std::function<void()> action) {
        const float target = Tokens::componentNoteToolsTarget * s;
        Button* button = nullptr;
        row->addChild(ui::button({
            .out = &button,
            .glyph = std::string(glyph),
            .glyphSize = Tokens::componentNoteToolsSymbol * s,
            .variant = ButtonVariant::Ghost,
            .tooltip = i18n::tr(name),
            .padding = 0.0F,
            .radius = Style::pillRadius(target, target),
            .width = target,
            .height = target,
            .onClick = std::move(action),
        }));
        return button;
      };
      Button* key = tool("align-left-2", "notes.page.tool-key", [this] {
        act([](std::string_view page, const std::vector<marks::Line>& lines, marks::Cursor at) {
          return marks::toggleKey(page, lines, marks::lineAt(lines, at.caret), at);
        });
      });
      key->setGlyphColor(colorSpecFromRole(ColorRole::AccentText));
      tool("check", "notes.page.tool-check", [this] {
        act([](std::string_view page, const std::vector<marks::Line>& lines, marks::Cursor at) {
          return marks::toggleList(page, lines, at, marks::LineKind::Check);
        });
      });
      tool("list", "notes.page.tool-list", [this] {
        act([](std::string_view page, const std::vector<marks::Line>& lines, marks::Cursor at) {
          return marks::toggleList(page, lines, at, marks::LineKind::Bullet);
        });
      });
      tool("photo", "notes.page.tool-picture", [this] {
        if (m_state->events.pickPictures) {
          m_state->events.pickPictures(m_state->filesFor(m_field->selection().caret));
        }
      });
      tool("pencil", "notes.page.tool-highlight", [this] {
        act([](std::string_view page, const std::vector<marks::Line>& lines, marks::Cursor at) {
          return marks::toggleHighlight(page, lines, at);
        });
      });
      m_tools = static_cast<Flex*>(addChild(std::move(row)));
    }

    void buildNotice() {
      const float s = m_state->scale;
      auto line = ui::row({
          .paddingV = Tokens::spaceP8 * s,
          .paddingH = Tokens::spaceP12 * s,
          .fill = colorSpecFromRole(ColorRole::Popover),
          .border = colorSpecFromRole(ColorRole::Separator),
          .borderWidth = Tokens::spaceP2 * 0.5F * s,
      });
      line->addChild(ui::label({
          .text = i18n::tr(m_state->notice),
          .fontSize = Tokens::typeFootnote.size * s,
          .color = colorSpecFromRole(ColorRole::Label2),
      }));
      m_quiet = static_cast<Flex*>(addChild(std::move(line)));
    }

    // Over the field's own pointer area, so that a scroll over them still moves the text.
    template <typename T> T* overlay(std::unique_ptr<T> node) {
      return static_cast<T*>(m_field->inputArea()->addChild(std::move(node)));
    }

    Check& check(std::size_t index) {
      while (m_checks.size() <= index) {
        const std::size_t slot = m_checks.size();
        Check made;
        made.area = overlay(std::make_unique<InputArea>());
        made.area->setCursorShape(CursorShape::Pointer);
        made.ring = static_cast<Box*>(made.area->addChild(std::make_unique<Box>()));
        made.tick = static_cast<Glyph*>(made.area->addChild(std::make_unique<Glyph>()));
        made.tick->setGlyph("check");
        made.area->setOnClick([this, slot](const InputArea::PointerData&) {
          act([line = m_checks[slot].line](std::string_view page, const std::vector<marks::Line>& lines, marks::Cursor at) {
            return marks::toggleDone(page, lines, line, at);
          });
        });
        m_checks.push_back(made);
      }
      return m_checks[index];
    }

    Key& key(std::size_t index) {
      while (m_keys.size() <= index) {
        const std::size_t slot = m_keys.size();
        Key made;
        made.area = overlay(std::make_unique<InputArea>());
        made.area->setCursorShape(CursorShape::Pointer);
        made.bar = static_cast<Box*>(made.area->addChild(std::make_unique<Box>()));
        made.area->setOnClick([this, slot](const InputArea::PointerData&) {
          act([line = m_keys[slot].line](std::string_view page, const std::vector<marks::Line>& lines, marks::Cursor at) {
            return marks::toggleKey(page, lines, line, at);
          });
        });
        // Takes no button: a press goes on to the text.
        made.row = overlay(std::make_unique<InputArea>());
        made.row->setZIndex(-1);
        made.row->setAcceptedButtons(0);
        made.row->setCursorShape(CursorShape::Text);
        made.words = static_cast<Box*>(made.row->addChild(std::make_unique<Box>()));
        made.words->setFill(clearColorSpec());
        for (InputArea* area : {made.area, made.row}) {
          const bool margin = area == made.area;
          area->setTooltipPlacement(TooltipPlacement::Right);
          area->setTooltipAnchorNode(made.words);
          area->setOnEnter([this, slot, margin](const InputArea::PointerData&) { hover(m_keys[slot], margin, true); });
          area->setOnLeave([this, slot, margin] { hover(m_keys[slot], margin, false); });
        }
        m_keys.push_back(made);
      }
      return m_keys[index];
    }

    static void hover(Key& mark, bool margin, bool over) {
      (margin ? mark.overMargin : mark.overRow) = over;
      paint(mark);
    }

    static void paint(Key& mark) {
      mark.bar->setFill(colorSpecFromRole(ColorRole::Accent, mark.key ? 1.0F : Tokens::componentNoteMarkHover));
      mark.bar->setVisible(mark.key || mark.overMargin || mark.overRow);
    }

    LinkArea& link(std::size_t index) {
      while (m_links.size() <= index) {
        const std::size_t slot = m_links.size();
        LinkArea made;
        made.area = overlay(std::make_unique<InputArea>());
        made.area->setCursorShape(CursorShape::Pointer);
        made.area->setOnClick([this, slot](const InputArea::PointerData&) { open(m_links[slot].target); });
        m_links.push_back(std::move(made));
      }
      return m_links[index];
    }

    void open(const std::string& target) {
      if (!m_state->events.openLink) {
        return;
      }
      if (desk::notes::webAddress(target)) {
        m_state->events.openLink(target);
      } else if (const auto file = m_state->fileOf(target)) {
        m_state->events.openLink(uri::fileUri(file->string()));
      }
    }

    Box& bullet(std::size_t index) {
      while (m_bullets.size() <= index) {
        m_bullets.push_back(decoration(std::make_unique<Box>()));
      }
      return *m_bullets[index];
    }

    // Drawn over the text and not there for the pointer.
    template <typename T> T* decoration(std::unique_ptr<T> node) {
      node->setHitTestVisible(false);
      return overlay(std::move(node));
    }

    Chip& chip(std::size_t index) {
      while (m_chips.size() <= index) {
        Chip made;
        made.back = decoration(std::make_unique<Box>());
        made.label = decoration(std::make_unique<Label>());
        made.label->setFontWeight(FontWeight::SemiBold);
        made.label->setFontFeatures("tnum");
        m_chips.push_back(made);
      }
      return m_chips[index];
    }

    Picture& picture(std::size_t index) {
      while (m_pictures.size() <= index) {
        Picture made;
        made.back = decoration(std::make_unique<Box>());
        made.image = decoration(std::make_unique<Image>());
        made.image->setFit(ImageFit::Cover);
        m_pictures.push_back(std::move(made));
      }
      return m_pictures[index];
    }

    // Puts what the marks of the lines on screen stand for over and under the text.
    void sync() {
      if (m_renderer == nullptr || m_field == nullptr) {
        return;
      }
      (void)spansFor(m_field->value(), m_field->firstByte());
      const float s = m_state->scale;
      const float textX = Tokens::componentNoteMargin * s;
      const std::size_t base = m_field->firstByte();
      const float bottom = m_field->height();
      const auto shown = [bottom](const Input::Underlay& rect) { return rect.y + rect.height > 0.0F && rect.y < bottom; };
      const auto rects = [&](std::size_t first, std::size_t last) { return m_field->rects(base + first, base + last); };
      // The first row of a range, when it is on screen.
      const auto row = [&](std::size_t first, std::size_t last) -> std::optional<Input::Underlay> {
        const auto found = rects(first, last);
        if (found.empty() || !shown(found.front())) {
          return std::nullopt;
        }
        return found.front();
      };
      const auto centred = [](const Input::Underlay& in, float height) { return in.y + std::round((in.height - height) * 0.5F); };

      std::size_t checks = 0;
      std::size_t bullets = 0;
      std::size_t keys = 0;
      std::size_t chips = 0;
      std::size_t pictures = 0;
      std::size_t links = 0;
      std::vector<Input::Underlay> under;

      for (std::size_t i = 0; i < m_lines.size(); ++i) {
        const marks::Line& line = m_lines[i];
        if (line.first == line.next || line.code) {
          continue;
        }
        const float nest = Tokens::componentNoteIndent * s * static_cast<float>(line.level);
        if (line.kind == marks::LineKind::Check) {
          if (const auto at = row(line.first, line.words)) {
            const float size = Tokens::componentCheckSize * s;
            Check& mark = check(checks++);
            mark.line = i;
            mark.area->setVisible(true);
            mark.area->setEnabled(m_state->editable);
            mark.area->setPosition(at->x + nest, centred(*at, size));
            mark.area->setFrameSize(size, size);
            mark.ring->setFrameSize(size, size);
            mark.ring->setRadius(Style::pillRadius(size, size));
            mark.ring->setFill(line.done ? colorSpecFromRole(ColorRole::Accent) : clearColorSpec());
            if (line.done) {
              mark.ring->setBorder(clearColorSpec(), 0.0F);
            } else {
              mark.ring->setBorder(colorSpecFromRole(ColorRole::Label3), Tokens::componentNoteCheckStroke * s);
            }
            mark.tick->setVisible(line.done);
            mark.tick->setGlyphSize(Tokens::spaceP12 * s);
            mark.tick->setColor(colorSpecFromRole(ColorRole::OnAccent));
            mark.tick->measure(*m_renderer);
            mark.tick->setPosition(std::round((size - mark.tick->width()) * 0.5F), std::round((size - mark.tick->height()) * 0.5F));
          }
        } else if (line.kind == marks::LineKind::Bullet) {
          if (const auto at = row(line.first, line.words)) {
            const float size = Tokens::componentNoteBullet * s;
            Box& dot = bullet(bullets++);
            dot.setVisible(true);
            dot.setFill(colorSpecFromRole(ColorRole::AccentText));
            dot.setPosition(at->x + nest + std::round((Tokens::componentCheckSize * s - size) * 0.5F), centred(*at, size));
            dot.setFrameSize(size, size);
            dot.setRadius(Style::pillRadius(size, size));
          }
        }

        if (!line.blank && line.pictures.empty() && line.kind != marks::LineKind::Heading) {
          if (const auto at = row(line.first, line.next)) {
            const float barHeight = Tokens::componentNoteMarkHeight * s;
            const float barWidth = Tokens::componentNoteMarkWidth * s;
            const float hit = Tokens::componentNoteMarkHit * s;
            Key& mark = key(keys++);
            mark.line = i;
            mark.key = line.key;
            mark.area->setVisible(true);
            mark.area->setEnabled(m_state->editable);
            mark.area->setPosition(textX - hit, at->y);
            mark.area->setFrameSize(hit, at->height);
            mark.bar->setPosition(hit - Tokens::componentNoteMarkMargin * s, std::round((at->height - barHeight) * 0.5F));
            mark.bar->setFrameSize(barWidth, barHeight);
            mark.bar->setRadius(Style::pillRadius(barWidth, barHeight));
            const auto last = rects(line.first, line.next).back();
            mark.row->setVisible(true);
            mark.row->setEnabled(m_state->editable);
            mark.row->setPosition(textX - hit, at->y);
            mark.row->setFrameSize(hit + m_column, last.y + last.height - at->y);
            // The words and a time after them: the tip stands to their right.
            const std::size_t wordsEnd = line.whenMark ? std::max(line.shownEnd, line.whenMark->end) : line.shownEnd;
            float right = at->x;
            for (const auto& words : rects(line.words, wordsEnd)) {
              right = std::max(right, words.x + words.width);
            }
            mark.words->setPosition(at->x - (textX - hit), 0.0F);
            mark.words->setFrameSize(right - at->x + Tokens::spaceP24 * s, at->height);
            const std::string tip =
                line.key || !m_state->editable ? std::string() : i18n::tr("notes.page.make-key");
            mark.area->setTooltip(tip);
            mark.row->setTooltip(tip);
            paint(mark);
          }
        }

        for (const marks::Link& drawn : line.links) {
          for (const auto& at : rects(drawn.words.begin, drawn.words.end)) {
            if (shown(at)) {
              LinkArea& area = link(links++);
              area.target = m_field->value().substr(drawn.target.begin, drawn.target.end - drawn.target.begin);
              area.area->setVisible(true);
              area.area->setPosition(at.x, at.y);
              area.area->setFrameSize(at.width, at.height);
            }
          }
        }

        if (line.whenMark && line.when) {
          if (const auto at = row(line.whenMark->begin, line.whenMark->end)) {
            const bool due = !line.done && std::chrono::sys_days(line.when->date) <= std::chrono::sys_days(m_today);
            const std::string text = timeText(*line.when, m_today);
            const float width = chipWidth(text);
            const float height = Tokens::componentNoteChipHeight * s;
            const float gap = line.whenMark->begin >= line.shownEnd ? Tokens::componentNoteChipGap * s : 0.0F;
            Chip& drawn = chip(chips++);
            drawn.back->setVisible(true);
            drawn.back->setFill(
                due ? colorSpecFromRole(
                          ColorRole::Warning,
                          isResolvedLightTheme() ? Tokens::componentNoteDueTintLight : Tokens::componentNoteDueTintDark
                      )
                    : colorSpecFromRole(ColorRole::Fill2)
            );
            drawn.back->setPosition(at->x + gap, centred(*at, height));
            drawn.back->setFrameSize(width, height);
            drawn.back->setRadius(Style::pillRadius(width, height));
            drawn.label->setVisible(true);
            drawn.label->setFontSize(Tokens::typeFootnote.size * s);
            drawn.label->setColor(colorSpecFromRole(due ? ColorRole::Warning : ColorRole::Label2));
            (void)drawn.label->setText(text);
            drawn.label->measure(*m_renderer);
            drawn.label->setPosition(
                at->x + gap + std::round((width - drawn.label->width()) * 0.5F), centred(*at, drawn.label->height())
            );
          }
        }

        if (!line.pictures.empty()) {
          if (const auto at = row(line.first, line.end)) {
            const auto count = static_cast<float>(line.pictures.size());
            const float gap = Tokens::componentNotePictureGap * s;
            const float each = std::max(0.0F, std::floor((m_column - gap * (count - 1.0F)) / count));
            const float height = Tokens::componentNotePictureHeight * s;
            float x = textX;
            for (const marks::Range& target : line.pictures) {
              place(picture(pictures++), m_field->value().substr(target.begin, target.end - target.begin), x, at->y, each, height);
              x += each + gap;
            }
          }
        }

        for (const marks::Range& highlight : line.highlights) {
          const float outset = Tokens::componentNoteHighlightOutset * s;
          const float height = Tokens::componentNoteHighlightHeight * s;
          for (const auto& at : rects(highlight.begin, highlight.end)) {
            if (shown(at)) {
              under.push_back({
                  .x = at.x - outset,
                  .y = centred(at, height),
                  .width = at.width + 2.0F * outset,
                  .height = height,
                  .fill = colorSpecFromRole(ColorRole::Accent, Tokens::componentNoteHighlight),
                  .radius = Style::scaledRadius(Tokens::radiusR4, s),
              });
            }
          }
        }
        if (line.done && line.words < line.shownEnd) {
          const float stroke = std::max(1.0F, std::round(s));
          for (const auto& at : rects(line.words, line.shownEnd)) {
            if (shown(at)) {
              under.push_back({
                  .x = at.x,
                  .y = centred(at, stroke) + stroke,
                  .width = at.width,
                  .height = stroke,
                  .fill = colorSpecFromRole(ColorRole::Label2),
              });
            }
          }
        }
      }

      for (std::size_t i = checks; i < m_checks.size(); ++i) {
        m_checks[i].area->setVisible(false);
      }
      for (std::size_t i = bullets; i < m_bullets.size(); ++i) {
        m_bullets[i]->setVisible(false);
      }
      for (std::size_t i = keys; i < m_keys.size(); ++i) {
        m_keys[i].area->setVisible(false);
        m_keys[i].row->setVisible(false);
      }
      for (std::size_t i = links; i < m_links.size(); ++i) {
        m_links[i].area->setVisible(false);
      }
      for (std::size_t i = chips; i < m_chips.size(); ++i) {
        m_chips[i].back->setVisible(false);
        m_chips[i].label->setVisible(false);
      }
      for (std::size_t i = pictures; i < m_pictures.size(); ++i) {
        m_pictures[i].back->setVisible(false);
        m_pictures[i].image->setVisible(false);
      }
      m_field->setUnderlays(std::move(under));
      syncHint();
    }

    void place(Picture& slot, const std::string& target, float x, float y, float width, float height) {
      const float s = m_state->scale;
      const std::string path = (m_state->folder / desk::notes::targetPath(target).value_or("")).string();

      const float radius = Style::scaledRadius(Tokens::radiusR12, s);
      slot.back->setVisible(true);
      slot.back->setFill(colorSpecFromRole(ColorRole::Fill2));
      slot.back->setPosition(x, y);
      slot.back->setFrameSize(width, height);
      slot.back->setRadius(radius);
      slot.image->setVisible(true);
      slot.image->setRadius(radius);
      slot.image->setPosition(x, y);
      slot.image->setSize(width, height);
      auto* cache = m_renderer->asyncTextures();
      if (cache != nullptr && slot.path != path) {
        slot.path = path;
        (void)slot.image->setSourceFileAsync(*m_renderer, *cache, path, static_cast<int>(std::ceil(std::max(width, height))), true);
      }
    }

    // "Write, or drop a file here" on the empty line at the note's end.
    void syncHint() {
      const std::size_t base = m_field->firstByte();
      const std::size_t end = base + m_field->value().size();
      std::optional<TextCursorStop> stop;
      if (m_state->editable && !m_field->composing() && end == m_state->document->text().size() && !m_lines.empty()
          && m_lines.back().first == m_lines.back().next) {
        stop = m_field->visibleAt(end);
      }
      if (!stop) {
        if (m_hint != nullptr) {
          m_hint->setVisible(false);
        }
        return;
      }
      if (m_hint == nullptr) {
        m_hint = decoration(std::make_unique<Label>());
        (void)m_hint->setText(i18n::tr("notes.page.placeholder"));
        m_hint->setColor(colorSpecFromRole(ColorRole::Label3));
      }
      m_hint->setVisible(true);
      m_hint->setFontSize(Tokens::typeReading.size * m_state->scale);
      m_hint->setMaxWidth(m_column);
      m_hint->measure(*m_renderer);
      m_hint->setPosition(Tokens::componentNoteMargin * m_state->scale, stop->y + std::round((stop->height - m_hint->height()) * 0.5F));
    }

    std::shared_ptr<PageState> m_state;
    DocumentInput* m_field = nullptr;
    Flex* m_tools = nullptr;
    Renderer* m_renderer = nullptr;
    float m_textScale = 1.0F;
    float m_column = 0.0F;
    float m_padding = -1.0F;
    Date m_today = today();
    bool m_laying = false;

    std::vector<Check> m_checks;
    std::vector<Box*> m_bullets;
    std::vector<Key> m_keys;
    std::vector<LinkArea> m_links;
    std::vector<Chip> m_chips;
    std::vector<Picture> m_pictures;
    Label* m_hint = nullptr;
    Flex* m_quiet = nullptr;

    // The loaded page's lines and spans, made again when its text or look changes.
    std::vector<marks::Line> m_lines;
    std::shared_ptr<const TextSpans> m_spans;
    std::string m_spanText;
    std::size_t m_spanFirst = 0;
    std::uint64_t m_spanRevision = 0;

    Signal<>::ScopedConnection m_paletteConn;
  };

  void PageState::say(const char* words) {
    if (view != nullptr) {
      view->showNotice(words);
    } else {
      notice = words;
    }
  }

  void PageState::arrived(const Place& place, const Copied& copied) {
    if (!copied) {
      say(kNotCopied);
      return;
    }
    if (note == place.note && editable) {
      insert(place, *copied);
    } else if (events.change) {
      events.change(place.note, [place, files = *copied, root = root](const std::filesystem::path& now) {
        return lineEdits(place, named(files, root, now));
      });
    }
  }

  void PageState::insert(const Place& place, const std::vector<std::filesystem::path>& files) {
    const desk::text::Snapshot& text = document->text();
    // The line it was, wherever it stands now; else the one at its place.
    std::size_t line = std::min(place.line, text.lines() - 1);
    if (place.end) {
      line = text.lines() - 1;
    } else if (lineText(line) != place.content) {
      const std::string all = text.read();
      std::optional<std::size_t> found;
      std::size_t index = 0;
      for (std::size_t start = 0; start <= all.size(); ++index) {
        const std::size_t newline = std::min(all.find('\n', start), all.size());
        std::string_view content(all.data() + start, newline - start);
        if (content.ends_with('\r')) {
          content.remove_suffix(1);
        }
        const auto away = [&](std::size_t at) { return at > place.line ? at - place.line : place.line - at; };
        if (content == place.content && (!found || away(index) < away(*found))) {
          found = index;
        }
        start = newline + 1;
      }
      line = found.value_or(line);
    }

    const std::string content = lineText(line);
    const std::size_t start = text.lineStart(line);
    const std::size_t end = start + content.size();
    const std::vector<marks::Attached> added = named(files, root, folder);
    const marks::Dropped dropped = marks::dropped(content, std::min(place.column, content.size()), added);
    const std::string_view eol = text.read(0, text.lines() > 1 ? text.lineStart(1) : 0).ends_with("\r\n") ? "\r\n" : "\n";

    std::string insertion = dropped.content.substr(dropped.column);
    for (const std::string& next : dropped.after) {
      insertion += eol;
      insertion += next;
    }
    // The text goes on below a picture.
    const std::string& last = dropped.after.empty() ? dropped.content : dropped.after.back();
    if (line + 1 == text.lines() && last.starts_with("![")) {
      insertion += eol;
    }
    const std::size_t from = start + dropped.column;
    if (text.size() - (end - from) + insertion.size() > room) {
      say(kFull);
      return;
    }

    const desk::text::Selection before = view != nullptr ? view->field().selection() : selection;
    std::optional<desk::text::Viewport> shownAt = view != nullptr ? view->field().viewport() : viewport;
    const bool tookLine = dropped.content != content && dropped.inserted == 0;
    const auto moved = [&](std::size_t at) {
      if (at < from) {
        return at;
      }
      if (at > end) {
        return at - (end - from) + insertion.size();
      }
      // The caret of an empty line that was filled goes past what filled it.
      if (tookLine) {
        return last.starts_with("![") ? from + insertion.size() : start + dropped.content.size();
      }
      return at + dropped.inserted;
    };
    desk::text::Selection undo = before;
    if (!document->replace({from, end}, insertion, undo)) {
      return;
    }
    selection = {moved(before.anchor), moved(before.caret)};
    if (shownAt) {
      shownAt->first = document->rebase({shownAt->first, shownAt->first}).caret;
    }
    viewport = shownAt;
    if (view != nullptr) {
      view->field().reveal(selection, shownAt);
    }
    if (events.edited) {
      events.edited();
    }
  }

  Page::Page(std::filesystem::path notesFolder, PageEvents events) : m_state(std::make_shared<PageState>()) {
    m_state->root = normal(notesFolder);
    m_state->folder = m_state->root;
    m_state->events = std::move(events);
  }

  Page::~Page() { m_state->events = {}; }

  std::unique_ptr<Node> Page::build(float width, float height) {
    // The last build's view may still be alive: it hands over where it stands.
    if (PageView* last = m_state->view) {
      last->handOver();
    }
    auto view = std::make_unique<PageView>(m_state);
    view->setSize(width, height);
    return view;
  }

  void Page::resize(float width, float height) {
    if (m_state->view != nullptr) {
      m_state->view->setSize(width, height);
      m_state->view->markLayoutDirty();
    }
  }

  void Page::setScale(float scale) {
    if (m_state->scale == scale) {
      return;
    }
    const float ratio = scale / m_state->scale;
    m_state->scale = scale;
    if (m_state->view != nullptr) {
      m_state->view->handOver();
    }
    if (m_state->viewport) {
      m_state->viewport->scroll *= ratio;
    }
    if (m_state->view != nullptr) {
      m_state->view->reload();
    }
  }

  void Page::show(std::string body, std::filesystem::path folder, bool editable, std::uint64_t note) {
    m_state->raw.reset();
    m_state->notice = nullptr;
    if (!g_utf8_validate(body.data(), static_cast<gssize>(body.size()), nullptr)) {
      char* readable = g_utf8_make_valid(body.data(), static_cast<gssize>(body.size()));
      m_state->raw = std::exchange(body, std::string(readable));
      g_free(readable);
      editable = false;
    }
    m_state->document = std::make_shared<desk::text::Document>(std::move(body));
    m_state->folder = normal(folder);
    m_state->note = note;
    m_state->editable = editable;
    m_state->selection = {};
    m_state->viewport.reset();
    if (m_state->view != nullptr) {
      m_state->view->reload();
    }
  }

  void Page::adopt(std::string body) {
    if (m_state->raw || !g_utf8_validate(body.data(), static_cast<gssize>(body.size()), nullptr)) {
      show(std::move(body), m_state->folder, m_state->editable, m_state->note);
      return;
    }
    desk::text::Document& document = *m_state->document;
    const std::string old = document.text().read();
    if (body == old) {
      return;
    }
    const std::size_t common = std::min(old.size(), body.size());
    std::size_t first = 0;
    while (first < common && old[first] == body[first]) {
      ++first;
    }
    while (first > 0 && !document.text().boundary(first)) {
      --first;
    }
    std::size_t tail = 0;
    while (tail < common - first && old[old.size() - tail - 1] == body[body.size() - tail - 1]) {
      ++tail;
    }
    while (tail > 0 && !document.text().boundary(old.size() - tail)) {
      --tail;
    }

    PageView* view = m_state->view;
    const auto selection = view != nullptr ? view->field().selection() : m_state->selection;
    std::optional<desk::text::Viewport> viewport = view != nullptr ? view->field().viewport() : m_state->viewport;
    auto before = selection;
    if (!document.replace({first, old.size() - tail}, std::string_view(body).substr(first, body.size() - first - tail), before)) {
      return;
    }
    m_state->selection = document.rebase(selection);
    if (viewport) {
      viewport->first = document.rebase({viewport->first, viewport->first}).caret;
    }
    m_state->viewport = viewport;
    if (view != nullptr) {
      view->field().reveal(m_state->selection, viewport);
    }
  }

  void Page::moved(std::filesystem::path folder) {
    m_state->folder = normal(folder);
    if (m_state->view != nullptr) {
      m_state->view->reread();
    }
  }

  void Page::setRoom(std::size_t bytes) {
    m_state->room = bytes;
    if (m_state->view != nullptr) {
      m_state->view->setRoom();
    }
  }

  void Page::refresh() {
    if (m_state->view != nullptr && m_state->view->stale()) {
      m_state->view->reread();
    }
  }

  bool Page::takesFiles(float sceneX, float sceneY) const {
    return m_state->view != nullptr && m_state->view->takes(sceneX, sceneY);
  }

  Files Page::filesAt(float sceneX, float sceneY) {
    if (!takesFiles(sceneX, sceneY)) {
      return {};
    }
    return m_state->filesFor(m_state->view->byteAt(sceneX, sceneY));
  }

  std::string Page::body() const { return m_state->raw ? *m_state->raw : m_state->document->text().read(); }

  void Page::focus() {
    if (m_state->view != nullptr) {
      m_state->view->focus();
    } else {
      m_state->focusWanted = true;
    }
  }

} // namespace notes
