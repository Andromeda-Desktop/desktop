#include "syntax.h"
#include "highlight_queries.h"
#include "languages.h"

#include "ui/palette.h"
#include "core/blocking_pool.h"
#include "core/log.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <format>
#include <future>
#include <map>
#include <mutex>
#include <span>
#include <unordered_map>
#include <glib.h>

#include <tree_sitter/api.h>
extern "C" const TSLanguage* tree_sitter_c();
extern "C" const TSLanguage* tree_sitter_cpp();
extern "C" const TSLanguage* tree_sitter_rust();
extern "C" const TSLanguage* tree_sitter_python();
extern "C" const TSLanguage* tree_sitter_json();
extern "C" const TSLanguage* tree_sitter_toml();
extern "C" const TSLanguage* tree_sitter_yaml();
extern "C" const TSLanguage* tree_sitter_bash();
extern "C" const TSLanguage* tree_sitter_javascript();
extern "C" const TSLanguage* tree_sitter_typescript();
extern "C" const TSLanguage* tree_sitter_tsx();
extern "C" const TSLanguage* tree_sitter_html();
extern "C" const TSLanguage* tree_sitter_css();
extern "C" const TSLanguage* tree_sitter_markdown();
extern "C" const TSLanguage* tree_sitter_markdown_inline();
extern "C" const TSLanguage* tree_sitter_go();
extern "C" const TSLanguage* tree_sitter_lua();
extern "C" const TSLanguage* tree_sitter_make();
extern "C" const TSLanguage* tree_sitter_diff();
extern "C" const TSLanguage* tree_sitter_ini();

namespace {
  Logger kLog("editor");

  // `id` is the name injections use ("markdown_inline", "javascript"); `language` the editor's name for it.
  struct Grammar {
    std::string_view language, id;
    const TSLanguage* (*parser)();
  };
  constexpr std::array grammars{
      Grammar{"C", "c", tree_sitter_c}, Grammar{"C++", "cpp", tree_sitter_cpp},
      Grammar{"Python", "python", tree_sitter_python}, Grammar{"Rust", "rust", tree_sitter_rust},
      Grammar{"JSON", "json", tree_sitter_json}, Grammar{"TOML", "toml", tree_sitter_toml},
      Grammar{"YAML", "yaml", tree_sitter_yaml}, Grammar{"Shell", "bash", tree_sitter_bash},
      Grammar{"JavaScript", "javascript", tree_sitter_javascript},
      Grammar{"TypeScript", "typescript", tree_sitter_typescript}, Grammar{"TSX", "tsx", tree_sitter_tsx},
      Grammar{"HTML", "html", tree_sitter_html}, Grammar{"CSS", "css", tree_sitter_css},
      Grammar{"Markdown", "markdown", tree_sitter_markdown},
      Grammar{"Markdown inline", "markdown_inline", tree_sitter_markdown_inline}, Grammar{"Go", "go", tree_sitter_go},
      Grammar{"Lua", "lua", tree_sitter_lua}, Grammar{"Makefile", "make", tree_sitter_make},
      Grammar{"Diff", "diff", tree_sitter_diff}, Grammar{"INI", "ini", tree_sitter_ini}};
  constexpr std::size_t kNone = grammars.size();

  std::size_t grammarIndex(std::string_view language) {
    return static_cast<std::size_t>(std::ranges::find(grammars, language, &Grammar::language) - grammars.begin());
  }

  // An injection's tag: a grammar id, else any name, extension or interpreter the editor knows.
  std::size_t injectedIndex(std::string_view tag) {
    if (const auto* byId = std::ranges::find(grammars, tag, &Grammar::id); byId != grammars.end())
      return static_cast<std::size_t>(byId - grammars.begin());
    const auto name = editor::languageForTag(tag);
    return name.empty() ? kNone : grammarIndex(name);
  }

  // What a vocabulary name paints. Keep leaves the colour under it; a style adds to the styles under it.
  enum class Ink : std::uint8_t { Text, Comment, String, Number, Accent, Type, Inserted, Deleted, Keep };
  enum Style : std::uint8_t { Bold = 1, Italic = 2, Strike = 4 };
  // The built-in themes' colour of each ink (Text paints nothing), and the ANSI slot a package gives it.
  constexpr std::array inkRoles{ColorRole::Label2, ColorRole::Success, ColorRole::Warning, ColorRole::AccentText,
                                ColorRole::AccentText, ColorRole::Success, ColorRole::DangerText};
  constexpr std::array<std::size_t, inkRoles.size()> inkAnsi{8, 2, 3, 4, 6, 2, 1};
  struct Slot {
    std::string_view name;
    Ink ink;
    std::uint8_t style = 0;
  };
  constexpr std::array kVocabulary{
      Slot{"comment", Ink::Comment}, Slot{"string", Ink::String}, Slot{"string.escape", Ink::String},
      Slot{"string.special", Ink::String}, Slot{"character", Ink::String}, Slot{"number", Ink::Number},
      Slot{"boolean", Ink::Number}, Slot{"constant", Ink::Number}, Slot{"constant.builtin", Ink::Number},
      Slot{"keyword", Ink::Accent}, Slot{"operator", Ink::Text}, Slot{"punctuation", Ink::Text},
      Slot{"punctuation.bracket", Ink::Text}, Slot{"punctuation.delimiter", Ink::Text},
      Slot{"punctuation.special", Ink::Text}, Slot{"type", Ink::Type}, Slot{"type.builtin", Ink::Type},
      Slot{"constructor", Ink::Type}, Slot{"module", Ink::Accent}, Slot{"function", Ink::Accent},
      Slot{"function.builtin", Ink::Accent}, Slot{"function.method", Ink::Accent},
      Slot{"function.macro", Ink::Accent}, Slot{"variable", Ink::Text}, Slot{"variable.builtin", Ink::Accent},
      Slot{"variable.parameter", Ink::Text}, Slot{"property", Ink::Accent}, Slot{"label", Ink::Accent},
      Slot{"attribute", Ink::Accent}, Slot{"tag", Ink::Accent}, Slot{"markup.heading", Ink::Accent},
      Slot{"markup.strong", Ink::Keep, Bold}, Slot{"markup.italic", Ink::Keep, Italic},
      Slot{"markup.strikethrough", Ink::Keep, Strike}, Slot{"markup.link", Ink::Accent},
      Slot{"markup.link.url", Ink::Accent}, Slot{"markup.raw", Ink::String}, Slot{"markup.list", Ink::Text},
      Slot{"markup.quote", Ink::Text}, Slot{"diff.plus", Ink::Inserted}, Slot{"diff.minus", Ink::Deleted},
      Slot{"diff.delta", Ink::Accent}};
  constexpr std::uint16_t kNoSlot = 0xffff;

  std::string colorTag(const Color& c) {
    auto channel = [](float value) { return std::clamp(std::lround(value * 255), 0L, 255L); };
    return std::format(" foreground=\"#{:02x}{:02x}{:02x}{:02x}\"", channel(c.r), channel(c.g), channel(c.b),
                       channel(c.a));
  }

  void escaped(std::string& out, std::string_view bytes) {
    if (bytes.empty()) return;
    std::unique_ptr<gchar, decltype(&g_free)> safe(
        g_markup_escape_text(bytes.data(), static_cast<gssize>(bytes.size())), g_free);
    out += safe.get();
  }

  TSPoint point(std::string_view text) {
    return {static_cast<std::uint32_t>(std::count(text.begin(), text.end(), '\n')),
            static_cast<std::uint32_t>(text.size() - (text.rfind('\n') + 1))};
  }

  // Resolve inks on the UI thread; the worker never consults mutable theme state.
  using Tags = std::array<std::string, inkRoles.size()>;
  Tags tags(const desk::themes::ThemeSpec& scheme) {
    Tags colors;
    if (std::holds_alternative<desk::themes::ThemePackage>(scheme)) {
      const auto palette = desk::themes::themePalette(scheme);
      std::ranges::transform(inkAnsi, colors.begin(), [&](std::size_t slot) { return colorTag(palette.ansi[slot]); });
      return colors;
    }
    const auto theme = std::get<desk::themes::Theme>(scheme);
    std::ranges::transform(inkRoles, colors.begin(),
                           [theme](ColorRole role) { return colorTag(desk::themes::themeColor(theme, role)); });
    return colors;
  }

  // One compiled query with its text predicates and #set! properties. Immutable once built: the worker and the UI
  // thread share it, each with its own cursor.
  class Query {
  public:
    enum class Kind : std::uint8_t { Highlights, Injections, Outline };

    Query(const TSLanguage* language, std::string_view source, Kind kind) {
      std::uint32_t offset = 0;
      TSQueryError error = TSQueryErrorNone;
      m_query.reset(ts_query_new(language, source.data(), static_cast<std::uint32_t>(source.size()), &offset, &error));
      if (!m_query) {
        const auto line = std::count(source.begin(), source.begin() + std::min<std::size_t>(offset, source.size()), '\n');
        m_error = std::format("error {} at line {}", static_cast<int>(error), line + 1);
        return;
      }
      for (std::uint32_t i = 0; i < ts_query_capture_count(m_query.get()); ++i) {
        std::uint32_t length = 0;
        const char* chars = ts_query_capture_name_for_id(m_query.get(), i, &length);
        const std::string_view name(chars, length);
        const auto* slot = std::ranges::find(kVocabulary, name, &Slot::name);
        m_slots.push_back(slot == kVocabulary.end() ? kNoSlot
                                                    : static_cast<std::uint16_t>(slot - kVocabulary.begin()));
        const bool known = kind == Kind::Highlights ? slot != kVocabulary.end()
                           : kind == Kind::Injections ? name == "injection.content" || name == "injection.language"
                                                      : name == "item" || name == "name";
        if (!known && !name.starts_with('_') && m_error.empty())
          m_error = std::format("@{} is not in the vocabulary", name);
      }
      for (std::uint32_t pattern = 0; pattern < ts_query_pattern_count(m_query.get()); ++pattern)
        m_patterns.push_back(compile(pattern));
    }

    [[nodiscard]] const std::string& error() const { return m_error; }
    [[nodiscard]] const TSQuery* get() const { return m_query.get(); }
    [[nodiscard]] std::uint16_t slot(std::uint32_t capture) const { return m_slots[capture]; }
    [[nodiscard]] std::string_view captureName(std::uint32_t capture) const {
      std::uint32_t length = 0;
      return {ts_query_capture_name_for_id(m_query.get(), capture, &length), length};
    }
    [[nodiscard]] std::string_view property(std::uint32_t pattern, std::string_view key) const {
      for (const auto& [name, value] : m_patterns[pattern].properties)
        if (name == key) return value.empty() ? std::string_view("true") : std::string_view(value);
      return {};
    }

    [[nodiscard]] bool accepts(const TSQueryMatch& match, std::string_view bytes) const {
      const auto each = [&](std::uint32_t capture, auto&& test) {
        for (std::uint16_t i = 0; i < match.capture_count; ++i) {
          const auto& c = match.captures[i];
          if (c.index != capture) continue;
          const auto start = ts_node_start_byte(c.node), end = ts_node_end_byte(c.node);
          if (end > bytes.size() || !test(bytes.substr(start, end - start))) return false;
        }
        return true;
      };
      for (const auto& p : m_patterns[match.pattern_index].predicates) {
        const bool ok = each(p.capture, [&](std::string_view value) {
          switch (p.test) {
          case Test::Eq:
            if (p.other) {
              bool same = true;
              (void)each(*p.other, [&](std::string_view peer) { same = same && peer == value; return true; });
              return same;
            }
            return value == p.values.front();
          case Test::Match:
            return g_regex_match_full(p.regex.get(), value.data(), static_cast<gssize>(value.size()), 0,
                                      static_cast<GRegexMatchFlags>(0), nullptr, nullptr) != 0;
          case Test::AnyOf:
            return std::ranges::find(p.values, value) != p.values.end();
          }
          return true;
        });
        if (ok == p.negated) return false;
      }
      return true;
    }

  private:
    enum class Test : std::uint8_t { Eq, Match, AnyOf };
    struct Predicate {
      Test test;
      bool negated;
      std::uint32_t capture;
      std::optional<std::uint32_t> other;
      std::vector<std::string> values;
      std::shared_ptr<GRegex> regex;
    };
    struct Pattern {
      std::vector<Predicate> predicates;
      std::vector<std::pair<std::string, std::string>> properties;
    };

    Pattern compile(std::uint32_t pattern) {
      std::uint32_t count = 0;
      const auto* steps = ts_query_predicates_for_pattern(m_query.get(), pattern, &count);
      Pattern out;
      for (std::uint32_t at = 0; at < count;) {
        auto end = at;
        while (end < count && steps[end].type != TSQueryPredicateStepTypeDone) ++end;
        const std::span args(steps + at, end - at);
        at = end + 1;
        if (args.empty() || args[0].type != TSQueryPredicateStepTypeString) continue;
        const auto text = [&](const TSQueryPredicateStep& step) {
          std::uint32_t length = 0;
          const char* chars = ts_query_string_value_for_id(m_query.get(), step.value_id, &length);
          return std::string(chars, length);
        };
        const auto name = text(args[0]);
        if (name == "set!") {
          if (args.size() >= 2 && args[1].type == TSQueryPredicateStepTypeString)
            out.properties.emplace_back(text(args[1]), args.size() >= 3 ? text(args[2]) : std::string());
          continue;
        }
        if (name == "is?" || name == "is-not?" || name == "offset!") continue;
        Predicate p{.test = Test::Eq, .negated = name.starts_with("not-"), .capture = 0};
        const std::string_view test = p.negated ? std::string_view(name).substr(4) : std::string_view(name);
        if (args.size() < 3 || args[1].type != TSQueryPredicateStepTypeCapture) {
          fail(std::format("#{} needs a capture and a value", name));
          continue;
        }
        p.capture = args[1].value_id;
        for (const auto& arg : args.subspan(2)) {
          if (arg.type == TSQueryPredicateStepTypeCapture) p.other = arg.value_id;
          else p.values.push_back(text(arg));
        }
        if (test == "eq?" && (p.other || p.values.size() == 1)) {
          out.predicates.push_back(std::move(p));
        } else if (test == "match?" && p.values.size() == 1) {
          GError* error = nullptr;
          p.regex.reset(g_regex_new(p.values.front().c_str(), G_REGEX_OPTIMIZE, static_cast<GRegexMatchFlags>(0),
                                    &error), g_regex_unref);
          if (!p.regex) {
            fail(std::format("#match? {} does not compile: {}", p.values.front(), error ? error->message : ""));
            g_clear_error(&error);
            continue;
          }
          p.test = Test::Match;
          out.predicates.push_back(std::move(p));
        } else if (test == "any-of?" && !p.other) {
          p.test = Test::AnyOf;
          out.predicates.push_back(std::move(p));
        } else {
          fail(std::format("#{} is not a predicate the editor evaluates", name));
        }
      }
      return out;
    }

    void fail(std::string message) {
      if (m_error.empty()) m_error = std::move(message);
    }

    std::unique_ptr<TSQuery, decltype(&ts_query_delete)> m_query{nullptr, ts_query_delete};
    std::vector<std::uint16_t> m_slots;
    std::vector<Pattern> m_patterns;
    std::string m_error;
  };

  struct Queries {
    std::unique_ptr<Query> highlights, injections;
    std::string error;
  };

  // Compiled once per grammar, on whichever thread first needs it; the UI thread asks ready() and never compiles.
  struct Compiled {
    std::once_flag once;
    std::atomic<bool> ready{false};
    Queries queries;
    std::once_flag outlineOnce; // apart from the highlights: neither waits on the other's compile
    std::unique_ptr<Query> outline;
    std::atomic<bool> outlineReady{false};
  };
  std::array<Compiled, grammars.size()> compiled;

  bool hasOutline(std::size_t index) {
    const auto* source = std::ranges::find(editor::queries::queries, grammars[index].language,
                                           &editor::queries::Queries::language);
    return source != std::end(editor::queries::queries) && !source->outline.empty();
  }

  // Null when the language has no outline.scm or it does not compile (logged once).
  const Query* outlineQuery(std::size_t index) {
    auto& entry = compiled[index];
    std::call_once(entry.outlineOnce, [&] {
      const auto& grammar = grammars[index];
      if (hasOutline(index)) {
        const auto* source = std::ranges::find(editor::queries::queries, grammar.language,
                                               &editor::queries::Queries::language);
        auto query = std::make_unique<Query>(grammar.parser(), source->outline, Query::Kind::Outline);
        if (query->error().empty()) entry.outline = std::move(query);
        else kLog.warn("{} has no outline: outline.scm: {}", grammar.language, query->error());
      }
      entry.outlineReady = true;
    });
    return entry.outline.get();
  }

  const Queries& queriesFor(std::size_t index) {
    auto& entry = compiled[index];
    std::call_once(entry.once, [&] {
      const auto started = std::chrono::steady_clock::now();
      const auto& grammar = grammars[index];
      const auto* source = std::ranges::find(editor::queries::queries, grammar.language,
                                             &editor::queries::Queries::language);
      auto& out = entry.queries;
      if (source == std::end(editor::queries::queries)) {
        out.error = std::format("{} has no queries", grammar.language);
      } else {
        out.highlights = std::make_unique<Query>(grammar.parser(), source->highlights, Query::Kind::Highlights);
        if (!out.highlights->error().empty()) out.error = "highlights.scm: " + out.highlights->error();
        if (!source->injections.empty()) {
          out.injections = std::make_unique<Query>(grammar.parser(), source->injections, Query::Kind::Injections);
          if (!out.injections->error().empty() && out.error.empty())
            out.error = "injections.scm: " + out.injections->error();
        }
      }
      if (!out.error.empty()) {
        kLog.warn("{} draws plain: {}", grammar.language, out.error);
        out.highlights.reset();
        out.injections.reset();
      }
      kLog.debug("{} queries compiled in {:.2f} ms", grammar.language,
                 std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
      entry.ready.store(true, std::memory_order_release);
    });
    return entry.queries;
  }

  bool ready(std::size_t index) { return compiled[index].ready.load(std::memory_order_acquire); }

  struct Parse {
    std::string_view bytes;
    std::chrono::steady_clock::time_point deadline;
  };

  const char* read(void* payload, std::uint32_t offset, TSPoint, std::uint32_t* length) {
    const auto bytes = static_cast<const Parse*>(payload)->bytes;
    *length = offset < bytes.size() ? static_cast<std::uint32_t>(bytes.size() - offset) : 0;
    return bytes.data() + std::min<std::size_t>(offset, bytes.size());
  }

  bool expired(TSParseState* state) {
    return std::chrono::steady_clock::now() >= static_cast<const Parse*>(state->payload)->deadline;
  }

  using Tree = std::unique_ptr<TSTree, decltype(&ts_tree_delete)>;
  struct ParserDelete {
    void operator()(TSParser* parser) const { ts_parser_delete(parser); }
  };
  using Parser = std::unique_ptr<TSParser, ParserDelete>;
  using Clock = std::chrono::steady_clock;

  TSTree* parse(TSParser* parser, const TSTree* old, std::string_view bytes, Clock::time_point deadline,
                bool background) {
    Parse source{bytes, deadline};
    const auto once = [&] {
      return ts_parser_parse_with_options(parser, old, TSInput{&source, read, TSInputEncodingUTF8, nullptr},
                                          TSParseOptions{&source, expired});
    };
    auto* tree = once();
    // A wall-clock slice can expire while this worker is descheduled. Tree-sitter
    // resumes the same parse with the same tree/input. Permit one continuation on
    // the worker only; never retry a timeout synchronously on the UI thread.
    if (!tree && background) {
      source.deadline = Clock::now() + std::chrono::microseconds(30000);
      tree = once();
    }
    if (!tree) ts_parser_reset(parser);
    return tree;
  }

  struct Hit {
    std::uint32_t start, end;
    std::uint16_t depth;
    std::uint32_t pattern;
    std::uint16_t slot;
  };

  // The ranges of a content node, less its named children's unless the pattern includes them: anonymous children are
  // the content's own tokens (Markdown's inline delimiters).
  void contentRanges(TSNode node, bool includeChildren, std::vector<TSRange>& out) {
    TSRange next{ts_node_start_point(node), ts_node_end_point(node), ts_node_start_byte(node), ts_node_end_byte(node)};
    if (!includeChildren) {
      for (std::uint32_t i = 0; i < ts_node_named_child_count(node); ++i) {
        const auto child = ts_node_named_child(node, i);
        if (ts_node_start_byte(child) > next.start_byte)
          out.push_back({next.start_point, ts_node_start_point(child), next.start_byte, ts_node_start_byte(child)});
        next.start_byte = std::max(next.start_byte, ts_node_end_byte(child));
        next.start_point = ts_node_end_point(child);
      }
    }
    if (next.end_byte > next.start_byte) out.push_back(next);
  }

  // The one edit that turns `before` into `after`: the bytes between their common prefix and suffix.
  TSInputEdit textEdit(std::string_view before, std::string_view after) {
    const auto n = std::min(before.size(), after.size());
    std::size_t start = 0, tail = 0;
    while (start < n && after[start] == before[start]) ++start;
    while (start && start < after.size() && (after[start] & 0xc0) == 0x80) --start;
    while (tail < n - start && after[after.size() - tail - 1] == before[before.size() - tail - 1]) ++tail;
    while (tail && (after[after.size() - tail] & 0xc0) == 0x80) --tail;
    return {.start_byte = static_cast<std::uint32_t>(start),
            .old_end_byte = static_cast<std::uint32_t>(before.size() - tail),
            .new_end_byte = static_cast<std::uint32_t>(after.size() - tail),
            .start_point = point(after.substr(0, start)),
            .old_end_point = point(before.substr(0, before.size() - tail)),
            .new_end_point = point(after.substr(0, after.size() - tail))};
  }

  // Parses `bytes` in one host grammar plus the layers its injections name, and paints them in one order.
  class Highlighter {
  public:
    explicit Highlighter(std::size_t index) : m_index(index) {
      m_ready = ts_parser_set_language(parser(index), grammars[index].parser());
    }

    // nullopt: the deadline passed (the caller retries on the worker); an empty vector: nothing to paint.
    std::optional<std::vector<Hit>> hits(std::string_view bytes, Clock::time_point deadline, bool background) {
      if (!m_ready) return std::vector<Hit>{};
      if (m_tree && bytes != m_previous) edit(bytes);
      if (!m_tree || bytes != m_previous) {
        m_tree.reset(parse(parser(m_index), m_tree.get(), bytes, deadline, background));
        if (!m_tree) return std::nullopt;
        m_previous = bytes;
      }
      std::vector<Hit> out;
      const TSRange whole{{0, 0}, {UINT32_MAX, UINT32_MAX}, 0, UINT32_MAX};
      m_used.clear();
      if (!layer(m_index, ts_tree_root_node(m_tree.get()), bytes, {&whole, 1}, 0, deadline, background, out))
        return std::nullopt;
      m_layers = std::move(m_used);
      std::ranges::sort(out, [](const Hit& a, const Hit& b) {
        return std::tie(a.start, b.end, a.depth, a.pattern) < std::tie(b.start, a.end, b.depth, b.pattern);
      });
      // On one range only the last colour (last pattern, deepest layer) paints; every style-only hit adds its style.
      std::vector<Hit> kept;
      for (std::size_t group = 0; group < out.size();) {
        auto end = group + 1;
        while (end < out.size() && out[end].start == out[group].start && out[end].end == out[group].end) ++end;
        auto colour = end;
        for (auto i = group; i < end; ++i)
          if (kVocabulary[out[i].slot].ink != Ink::Keep) colour = i;
        for (auto i = group; i < end; ++i)
          if (i == colour || kVocabulary[out[i].slot].ink == Ink::Keep) kept.push_back(out[i]);
        group = end;
      }
      return kept;
    }

    // The first layer whose queries do not compile, since construction.
    [[nodiscard]] const std::string& broken() const { return m_broken; }

  private:
    static constexpr std::uint16_t kMaxDepth = 3;

    TSParser* parser(std::size_t index) {
      auto& slot = m_parsers[index];
      if (!slot) slot.reset(ts_parser_new());
      return slot.get();
    }

    void edit(std::string_view bytes) {
      const auto change = textEdit(m_previous, bytes);
      ts_tree_edit(m_tree.get(), &change);
    }

    // `within`: the layer's own ranges, sorted; an injection inside it parses and paints only there.
    bool layer(std::size_t index, TSNode root, std::string_view bytes, std::span<const TSRange> within,
               std::uint16_t depth, Clock::time_point deadline, bool background, std::vector<Hit>& out) {
      const auto& queries = queriesFor(index);
      if (!queries.highlights) {
        if (m_broken.empty()) m_broken = std::format("{}: {}", grammars[index].language, queries.error);
        return true;
      }
      using Cursor = std::unique_ptr<TSQueryCursor, decltype(&ts_query_cursor_delete)>;
      Cursor cursor(ts_query_cursor_new(), ts_query_cursor_delete);
      ts_query_cursor_exec(cursor.get(), queries.highlights->get(), root);
      TSQueryMatch match;
      while (ts_query_cursor_next_match(cursor.get(), &match)) {
        if (!queries.highlights->accepts(match, bytes)) continue;
        for (std::uint16_t i = 0; i < match.capture_count; ++i) {
          const auto& c = match.captures[i];
          const auto start = ts_node_start_byte(c.node), end = ts_node_end_byte(c.node);
          const auto slot = queries.highlights->slot(c.index);
          if (slot != kNoSlot && end > start && end <= bytes.size())
            out.push_back({start, end, depth, match.pattern_index, slot});
        }
      }
      if (!queries.injections || depth + 1 >= kMaxDepth) return true;

      // Combined patterns gather every match's ranges into one parse per language.
      std::map<std::pair<std::uint32_t, std::size_t>, std::vector<TSRange>> combined;
      std::vector<std::pair<std::size_t, std::vector<TSRange>>> separate;
      const auto& injections = *queries.injections;
      ts_query_cursor_exec(cursor.get(), injections.get(), root);
      while (ts_query_cursor_next_match(cursor.get(), &match)) {
        if (!injections.accepts(match, bytes)) continue;
        auto tag = injections.property(match.pattern_index, "injection.language");
        std::vector<TSNode> content;
        for (std::uint16_t i = 0; i < match.capture_count; ++i) {
          const auto& c = match.captures[i];
          const auto name = injections.captureName(c.index);
          if (name == "injection.content") {
            content.push_back(c.node);
          } else if (name == "injection.language") {
            const auto start = ts_node_start_byte(c.node), end = ts_node_end_byte(c.node);
            if (end <= bytes.size()) tag = bytes.substr(start, end - start);
          }
        }
        const auto target = tag.empty() ? kNone : injectedIndex(tag);
        if (target == kNone || content.empty()) continue;
        const bool include = !injections.property(match.pattern_index, "injection.include-children").empty();
        std::vector<TSRange> ranges;
        for (const auto node : content) contentRanges(node, include, ranges);
        if (ranges.empty()) continue;
        if (!injections.property(match.pattern_index, "injection.combined").empty()) {
          auto& all = combined[{match.pattern_index, target}];
          all.insert(all.end(), ranges.begin(), ranges.end());
        } else {
          separate.emplace_back(target, std::move(ranges));
        }
      }
      for (auto& [key, ranges] : combined) separate.emplace_back(key.second, std::move(ranges));
      for (auto& [target, content] : separate) {
        const auto ranges = intersect(content, within);
        if (ranges.empty()) continue;
        auto key = layerKey(target, ranges, bytes);
        const auto base = ranges.front().start_byte;
        if (const auto known = m_layers.find(key); known != m_layers.end()) {
          for (auto hit : known->second)
            out.push_back({hit.start + base, hit.end + base, static_cast<std::uint16_t>(hit.depth + depth), hit.pattern,
                           hit.slot});
          m_used.insert_or_assign(std::move(key), known->second);
          continue;
        }
        // The UI thread never compiles: a page that injects a language not yet compiled goes to the worker.
        if (!background && !::ready(target)) return false;
        auto* injected = parser(target);
        if (!ts_parser_set_language(injected, grammars[target].parser()) ||
            !ts_parser_set_included_ranges(injected, ranges.data(), static_cast<std::uint32_t>(ranges.size())))
          continue;
        Tree tree(parse(injected, nullptr, bytes, deadline, background), ts_tree_delete);
        ts_parser_set_included_ranges(injected, nullptr, 0);
        if (!tree) return false;
        const auto first = out.size();
        if (!layer(target, ts_tree_root_node(tree.get()), bytes, ranges, static_cast<std::uint16_t>(depth + 1),
                   deadline, background, out))
          return false;
        clip(out, first, ranges);
        std::vector<Hit> relative(out.begin() + static_cast<std::ptrdiff_t>(first), out.end());
        for (auto& hit : relative) {
          hit.start -= base;
          hit.end -= base;
          hit.depth = static_cast<std::uint16_t>(hit.depth - depth);
        }
        m_used.insert_or_assign(std::move(key), std::move(relative));
      }
      return true;
    }

    // An injected layer's hits depend only on its language, its ranges' bytes and layout (columns for grammars that
    // read indentation): the key, so an edit reparses only the layers whose text changed.
    static std::string layerKey(std::size_t target, std::span<const TSRange> ranges, std::string_view bytes) {
      std::string key(1, static_cast<char>(target));
      const auto base = ranges.front().start_byte;
      for (const auto& range : ranges) {
        const std::uint32_t layout[] = {range.start_byte - base, range.start_point.column,
                                        range.end_byte - range.start_byte};
        key.append(reinterpret_cast<const char*>(layout), sizeof layout);
        key += bytes.substr(range.start_byte, range.end_byte - range.start_byte);
      }
      return key;
    }

    // The parts of `content` (any order, may overlap) inside `within` (sorted, disjoint), sorted and disjoint as
    // ts_parser_set_included_ranges requires.
    static std::vector<TSRange> intersect(std::vector<TSRange>& content, std::span<const TSRange> within) {
      std::ranges::sort(content, {}, &TSRange::start_byte);
      std::vector<TSRange> out;
      auto parent = within.begin();
      for (const auto& range : content) {
        while (parent != within.end() && parent->end_byte <= range.start_byte) ++parent;
        for (auto p = parent; p != within.end() && p->start_byte < range.end_byte; ++p) {
          TSRange piece = range;
          if (p->start_byte > piece.start_byte) piece.start_byte = p->start_byte, piece.start_point = p->start_point;
          if (p->end_byte < piece.end_byte) piece.end_byte = p->end_byte, piece.end_point = p->end_point;
          if (!out.empty() && piece.start_byte < out.back().end_byte) {
            piece.start_byte = out.back().end_byte;
            piece.start_point = out.back().end_point;
          }
          if (piece.end_byte > piece.start_byte) out.push_back(piece);
        }
      }
      return out;
    }

    // A layer paints only its own text: a node that spans a gap in its ranges (an emphasis across a quote marker)
    // paints each piece.
    static void clip(std::vector<Hit>& out, std::size_t first, std::span<const TSRange> ranges) {
      std::vector<Hit> pieces;
      for (auto i = first; i < out.size(); ++i) {
        const auto hit = out[i];
        auto range = std::ranges::upper_bound(ranges, hit.start, {}, &TSRange::end_byte);
        for (; range != ranges.end() && range->start_byte < hit.end; ++range) {
          const auto start = std::max(hit.start, range->start_byte), end = std::min(hit.end, range->end_byte);
          if (end > start) pieces.push_back({start, end, hit.depth, hit.pattern, hit.slot});
        }
      }
      out.resize(first);
      out.insert(out.end(), pieces.begin(), pieces.end());
    }

    std::size_t m_index;
    std::string m_broken;
    // Injected layers' hits, relative to their first range: the last finished pass's, and this pass's.
    std::unordered_map<std::string, std::vector<Hit>> m_layers, m_used;
    std::array<Parser, grammars.size()> m_parsers;
    Tree m_tree{nullptr, ts_tree_delete};
    std::string m_previous;
    bool m_ready = false;
  };

  // `styles` masks the styles the view may draw: a label decoration keeps glyph advances, and bold or italic change
  // them in a proportional font.
  std::string markup(std::span<const Hit> hits, std::string_view bytes, const Tags& colors, std::uint8_t styles) {
    std::vector<Ink> ink(bytes.size(), Ink::Text);
    std::vector<std::uint8_t> style(bytes.size(), 0);
    for (const auto& hit : hits) {
      const auto& slot = kVocabulary[hit.slot];
      if (slot.ink != Ink::Keep) std::fill(ink.begin() + hit.start, ink.begin() + hit.end, slot.ink);
      if (const auto drawn = slot.style & styles)
        for (auto at = hit.start; at < hit.end; ++at) style[at] |= drawn;
    }
    std::string out;
    for (std::size_t at = 0; at < bytes.size();) {
      auto end = at;
      while (end < bytes.size() && ink[end] == ink[at] && style[end] == style[at]) ++end;
      const auto run = bytes.substr(at, end - at);
      if (ink[at] == Ink::Text && style[at] == 0) {
        escaped(out, run);
      } else {
        out += "<span";
        if (ink[at] != Ink::Text) out += colors[static_cast<std::size_t>(ink[at]) - 1];
        if (style[at] & Bold) out += " weight=\"bold\"";
        if (style[at] & Italic) out += " style=\"italic\"";
        if (style[at] & Strike) out += " strikethrough=\"true\"";
        out += '>';
        escaped(out, run);
        out += "</span>";
      }
      at = end;
    }
    return out;
  }

  // `hits` of `before`, moved onto `after`: hits past the changed bytes shift by the length change, a hit around them
  // stretches over the new bytes, and a hit inside them is dropped.
  std::vector<Hit> shift(std::span<const Hit> hits, std::string_view before, std::string_view after) {
    const auto n = std::min(before.size(), after.size());
    std::size_t prefix = 0, suffix = 0;
    while (prefix < n && before[prefix] == after[prefix]) ++prefix;
    while (prefix && prefix < after.size() && (after[prefix] & 0xc0) == 0x80) --prefix;
    while (suffix < n - prefix && before[before.size() - suffix - 1] == after[after.size() - suffix - 1]) ++suffix;
    while (suffix && (after[after.size() - suffix] & 0xc0) == 0x80) --suffix;
    const auto oldEnd = before.size() - suffix, newEnd = after.size() - suffix;
    const auto moveStart = [&](std::size_t at) { return at < prefix ? at : at >= oldEnd ? at - oldEnd + newEnd : newEnd; };
    const auto moveEnd = [&](std::size_t at) { return at <= prefix ? at : at > oldEnd ? at - oldEnd + newEnd : newEnd; };
    std::vector<Hit> out;
    for (auto hit : hits) {
      const auto start = moveStart(hit.start), end = moveEnd(hit.end);
      if (end <= start) continue;
      hit.start = static_cast<std::uint32_t>(start);
      hit.end = static_cast<std::uint32_t>(end);
      out.push_back(hit);
    }
    return out;
  }

  struct Decoration : std::enable_shared_from_this<Decoration> {
    std::size_t index = kNone;
    std::shared_ptr<Highlighter> parser;
    std::function<void()> ready;
    // The last painted page, its hits and markup; and the latest text drawn with those hits while the worker paints it.
    std::string cached, markup;
    std::vector<Hit> hits;
    std::string staleText, staleMarkup, failed;
    Tags colors, staleColors;
    desk::themes::ThemeSpec scheme = desk::themes::Theme::System;
    // A package's colours derive from its anchors: kept until the desktop switches between light and dark.
    std::optional<Tags> packageTags;
    bool packageLight = false;

    Tags palette() {
      if (!std::holds_alternative<desk::themes::ThemePackage>(scheme)) return tags(scheme);
      if (!packageTags || packageLight != isResolvedLightTheme()) {
        packageLight = isResolvedLightTheme();
        packageTags = tags(scheme);
      }
      return *packageTags;
    }
    std::uint8_t styles = Bold | Italic | Strike;
    bool busy = false;

    struct Painted {
      std::vector<Hit> hits;
      std::string markup;
    };

    static Painted paint(Highlighter& highlighter, std::string_view text, const Tags& colors, std::uint8_t styles,
                         bool background) {
      const auto deadline = Clock::now() + std::chrono::microseconds(background ? 30000 : 1200);
      auto found = highlighter.hits(text, deadline, background);
      if (!found) return {};
      auto drawn = ::markup(*found, text, colors, styles);
      return {std::move(*found), std::move(drawn)};
    }

    // While the worker paints `text`, the last page's colours follow the edit, so typing never flashes plain.
    std::string stale(std::string_view text, const Tags& paletteTags) {
      if (hits.empty()) return {};
      if (text != staleText || paletteTags != staleColors) {
        staleText = text;
        staleColors = paletteTags;
        staleMarkup = ::markup(shift(hits, cached, text), text, paletteTags, styles);
      }
      return staleMarkup;
    }

    std::string draw(std::string_view text) {
      if (text.empty() || text.size() > 16384) return {};
      const auto paletteTags = palette();
      if (text == cached && paletteTags == colors) return markup;
      if (busy || text == failed) return stale(text, paletteTags);
      // Queries compile on the worker: the first page of a language never waits for them here.
      if (text.size() <= 1536 && ::ready(index)) {
        if (auto result = paint(*parser, text, paletteTags, styles, false); !result.markup.empty()) {
          cached = text;
          colors = paletteTags;
          hits = std::move(result.hits);
          markup = std::move(result.markup);
          return markup;
        }
      }
      busy = true;
      BlockingPool::instance().run(
          [weak = weak_from_this(), syntaxParser = parser, page = std::string(text), paletteTags, styles = styles]() mutable {
            if (weak.expired()) return;
            auto painted = paint(*syntaxParser, page, paletteTags, styles, true);
            DeferredCall::callLater([weak, page = std::move(page), paletteTags, painted = std::move(painted)]() mutable {
              if (const auto owner = weak.lock()) {
                owner->busy = false;
                if (painted.markup.empty()) {
                  // Past its deadline: the page keeps the last colours, shifted, until the next edit tries again.
                  owner->failed = std::move(page);
                  owner->ready();
                  return;
                }
                owner->cached = std::move(page);
                owner->colors = std::move(paletteTags);
                owner->hits = std::move(painted.hits);
                owner->markup = std::move(painted.markup);
                // The widget asks again with its *current* bytes, so stale colours can never replace an edit.
                owner->ready();
              }
            });
          });
      return stale(text, paletteTags);
    }
  };
}

namespace editor {
  desk::text::DocumentInput::Markup syntax(std::string_view language, bool fixedPitch, std::function<void()> ready,
                                           desk::themes::ThemeSpec scheme) {
    const auto index = grammarIndex(language);
    if (index == kNone) return {};
    if (::ready(index) && !queriesFor(index).highlights) return {};
    auto state = std::make_shared<Decoration>();
    state->index = index;
    state->scheme = std::move(scheme);
    if (!fixedPitch) state->styles = Strike;
    state->parser = std::make_shared<Highlighter>(index);
    state->ready = std::move(ready);
    return [state](std::string_view text) { return state->draw(text); };
  }

  std::expected<std::vector<Highlight>, std::string> highlights(std::string_view language, std::string_view text) {
    const auto index = grammarIndex(language);
    if (index == kNone) return std::unexpected(std::format("{} has no grammar", language));
    Highlighter highlighter(index);
    const auto hits = highlighter.hits(text, Clock::time_point::max(), true);
    if (!highlighter.broken().empty()) return std::unexpected(highlighter.broken());
    if (!hits) return std::unexpected("parse did not finish");
    std::vector<Highlight> out;
    for (const auto& hit : *hits) out.push_back({hit.start, hit.end, kVocabulary[hit.slot].name});
    return out;
  }

  std::optional<Outline> outline(std::string_view language, std::string_view text) {
    constexpr std::size_t maxSymbols = 512, maxLabel = 256;
    const auto index = grammarIndex(language);
    if (index == kNone) return Outline{};
    if (!hasOutline(index)) return Outline{};
    // The first outline of a language compiles its query (C++: ~100 ms) while the text parses.
    std::future<const Query*> compiling;
    if (!compiled[index].outlineReady) compiling = std::async(std::launch::async, outlineQuery, index);
    // The last document outlined keeps its tree: the next outline of it after an edit reparses only the change
    // (1 MB of C++: ~7 ms, against ~400 ms from scratch). One tree, whichever document was last.
    struct Last {
      std::mutex lock;
      Parser parser{ts_parser_new()};
      std::size_t index = kNone;
      std::string text;
      Tree tree{nullptr, ts_tree_delete};
    };
    static Last last;
    const std::scoped_lock hold(last.lock);
    if (last.index != index) {
      last.tree.reset();
      if (!ts_parser_set_language(last.parser.get(), grammars[index].parser())) {
        last.index = kNone;
        return Outline{};
      }
      last.index = index;
    }
    if (last.tree) {
      const auto change = textEdit(last.text, text);
      ts_tree_edit(last.tree.get(), &change);
    }
    Tree parsed(parse(last.parser.get(), last.tree.get(), text, Clock::now() + std::chrono::seconds(5), false),
                ts_tree_delete);
    last.tree = std::move(parsed);
    if (!last.tree) return std::nullopt;
    last.text = text;
    const auto* query = compiling.valid() ? compiling.get() : outlineQuery(index);
    if (query == nullptr) return Outline{};
    const auto& tree = last.tree;
    std::uint32_t nameCapture = UINT32_MAX;
    for (std::uint32_t i = 0; i < ts_query_capture_count(query->get()); ++i)
      if (query->captureName(i) == "name") nameCapture = i;
    const std::unique_ptr<TSQueryCursor, decltype(&ts_query_cursor_delete)> cursor(ts_query_cursor_new(),
                                                                                   ts_query_cursor_delete);
    ts_query_cursor_exec(cursor.get(), query->get(), ts_tree_root_node(tree.get()));
    std::map<std::size_t, std::string> lines; // by the line's first non-blank: one row per line, in text order
    TSQueryMatch match;
    std::uint32_t captured;
    // Captures come in text order, so the first maxSymbols lines found are the ones kept and the rest go unvisited.
    while (lines.size() < maxSymbols && ts_query_cursor_next_capture(cursor.get(), &match, &captured)) {
      const auto& name = match.captures[captured];
      if (name.index != nameCapture || !query->accepts(match, text)) continue;
      const std::size_t at = std::min<std::size_t>(ts_node_start_byte(name.node), text.size());
      const auto before = text.substr(0, at).rfind('\n');
      auto first = before == std::string_view::npos ? 0 : before + 1;
      while (first < at && (text[first] == ' ' || text[first] == '\t')) ++first;
      if (lines.contains(first)) continue;
      auto line = text.substr(first, text.find('\n', first) - first);
      if (line.ends_with('\r')) line.remove_suffix(1);
      if (line.size() > maxLabel) {
        auto cut = maxLabel;
        while (cut > 0 && (static_cast<unsigned char>(line[cut]) & 0xc0) == 0x80) --cut;
        line = line.substr(0, cut);
      }
      lines.emplace(first, line);
    }
    Outline out;
    for (auto& [offset, label] : lines) out.emplace_back(std::move(label), offset);
    return out;
  }
}
