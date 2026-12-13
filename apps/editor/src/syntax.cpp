#include "syntax.h"

#include "ui/palette.h"
#include "core/blocking_pool.h"

#include <array>
#include <chrono>

#include <cmath>
#include <format>
#include <glib.h>

#include <tree_sitter/api.h>
extern "C" const TSLanguage* tree_sitter_c();
extern "C" const TSLanguage* tree_sitter_cpp();
extern "C" const TSLanguage* tree_sitter_rust();
extern "C" const TSLanguage* tree_sitter_python();

namespace {
  const TSLanguage* grammar(std::string_view language) {
    if (language=="C++") return tree_sitter_cpp();
    if (language=="C") return tree_sitter_c();
    if (language=="Rust") return tree_sitter_rust();
    if (language=="Python") return tree_sitter_python();
    return nullptr;
  }

  std::optional<ColorRole> role(TSNode node) {
    const std::string_view name=ts_node_type(node);
    if (name.contains("comment")) return ColorRole::Label2;
    if (name.contains("string") || name=="char_literal") return ColorRole::Success;
    if (name.contains("number") || name=="integer" || name=="float") return ColorRole::Warning;
    if (name=="primitive_type" || name=="type_identifier" || name=="namespace_identifier")
      return ColorRole::AccentText;
    if (name=="identifier" || name=="field_identifier") {
      const auto parent=ts_node_parent(node);
      if (!ts_node_is_null(parent)) {
        const std::string_view kind=ts_node_type(parent);
        if (kind=="call_expression" || kind=="function_declarator" || kind=="function_definition")
          return ColorRole::AccentText;
      }
    }
    if (!ts_node_is_named(node) && !name.empty() && (g_ascii_isalpha(name.front()) || name.front()=='#'))
      return ColorRole::AccentText;
    return std::nullopt;
  }

  std::string colorTag(ColorRole which) {
    const auto c=colorForRole(which);
    auto channel=[](float value){ return std::clamp(std::lround(value*255),0L,255L); };
    return std::format("<span foreground=\"#{:02x}{:02x}{:02x}\">",channel(c.r),channel(c.g),channel(c.b));
  }

  void escaped(std::string& out,std::string_view bytes) {
    if(bytes.empty()) return;
    std::unique_ptr<gchar, decltype(&g_free)> safe(
        g_markup_escape_text(bytes.data(), static_cast<gssize>(bytes.size())),g_free);
    out += safe.get();
  }

  TSPoint point(std::string_view text) {
    return {static_cast<std::uint32_t>(std::count(text.begin(),text.end(),'\n')),
            static_cast<std::uint32_t>(text.size()-(text.rfind('\n')+1))};
  }

  // Resolve token roles on the UI thread; the worker never consults mutable theme state.
  constexpr std::array roles{ColorRole::Label2, ColorRole::Success, ColorRole::Warning, ColorRole::AccentText};
  using Tags=std::array<std::string,roles.size()>;
  Tags tags() {
    Tags colors;
    std::ranges::transform(roles,colors.begin(),colorTag);
    return colors;
  }

  struct Parse {
    std::string_view bytes;
    std::chrono::steady_clock::time_point deadline;
  };

  const char* read(void* payload,std::uint32_t offset,TSPoint,std::uint32_t* length) {
    const auto bytes=static_cast<const Parse*>(payload)->bytes;
    *length=offset<bytes.size() ? static_cast<std::uint32_t>(bytes.size()-offset) : 0;
    return bytes.data()+std::min<std::size_t>(offset,bytes.size());
  }

  bool expired(TSParseState* state) {
    return std::chrono::steady_clock::now()>=static_cast<const Parse*>(state->payload)->deadline;
  }

  class Highlighter {
  public:
    explicit Highlighter(const TSLanguage* language) {
      m_ready=ts_parser_set_language(m_parser.get(),language);

    }

    std::string highlight(std::string_view bytes,const Tags& colors,bool background) {
      if (!m_ready || bytes.empty() || bytes.size()>16384) return {};
      if (m_tree && bytes!=m_previous) {
        const auto n=std::min(m_previous.size(),bytes.size());
        std::size_t start=0,tail=0;
        while (start<n && bytes[start]==m_previous[start]) ++start;
        while (start && start<bytes.size() && (bytes[start]&0xc0)==0x80) --start;
        while (tail<n-start && bytes[bytes.size()-tail-1]==m_previous[m_previous.size()-tail-1]) ++tail;
        while (tail && (bytes[bytes.size()-tail]&0xc0)==0x80) --tail;
        const TSInputEdit edit{
          .start_byte=static_cast<std::uint32_t>(start),
          .old_end_byte=static_cast<std::uint32_t>(m_previous.size()-tail),
          .new_end_byte=static_cast<std::uint32_t>(bytes.size()-tail),
          .start_point=point(bytes.substr(0,start)),
          .old_end_point=point(std::string_view(m_previous).substr(0,m_previous.size()-tail)),
          .new_end_point=point(bytes.substr(0,bytes.size()-tail))};
        ts_tree_edit(m_tree.get(),&edit);
      }
      if (!m_tree || bytes!=m_previous) {
        const auto parse=[&] {
          Parse source{bytes,std::chrono::steady_clock::now()+std::chrono::microseconds(background ? 30000 : 1200)};
          return ts_parser_parse_with_options(m_parser.get(),m_tree.get(),TSInput{&source,read,TSInputEncodingUTF8,nullptr},
              TSParseOptions{&source,expired});
        };
        auto* tree=parse();
        // A wall-clock slice can expire while this worker is descheduled. Tree-sitter
        // resumes the same parse with the same tree/input. Permit one continuation on
        // the worker only; never retry a timeout synchronously on the UI thread.
        if (!tree && background) tree=parse();
        m_tree.reset(tree);
        if(!m_tree) { ts_parser_reset(m_parser.get()); return {}; }
        m_previous=bytes;
      }
      std::string out;
      std::size_t offset=0;
      auto cursor=ts_tree_cursor_new(ts_tree_root_node(m_tree.get()));
      for (;;) {
        const auto node=ts_tree_cursor_current_node(&cursor);
        const auto which=role(node);
        const auto start=ts_node_start_byte(node),end=ts_node_end_byte(node);
        if (which && start>=offset && end>start && end<=bytes.size()) {
          escaped(out,bytes.substr(offset,start-offset));
          out+=colors[static_cast<std::size_t>(std::ranges::find(roles,*which)-roles.begin())];
          escaped(out,bytes.substr(start,end-start));
          out+="</span>";
          offset=end;
        } else if (ts_tree_cursor_goto_first_child(&cursor)) continue;
        while (!ts_tree_cursor_goto_next_sibling(&cursor)) {
          if (ts_tree_cursor_goto_parent(&cursor)) continue;
          ts_tree_cursor_delete(&cursor);
          if (!offset) return {};
          escaped(out,bytes.substr(offset));
          return out;
        }
      }
    }
  private:
    std::unique_ptr<TSParser, decltype(&ts_parser_delete)> m_parser{ts_parser_new(),ts_parser_delete};
    std::unique_ptr<TSTree, decltype(&ts_tree_delete)> m_tree{nullptr,ts_tree_delete};
    std::string m_previous;
    bool m_ready=false;
  };
  struct Decoration : std::enable_shared_from_this<Decoration> {
    std::shared_ptr<Highlighter> parser;
    std::function<void()> ready;
    std::string cached,markup;
    Tags colors;
    bool busy=false;

    std::string draw(std::string_view text) {
      if (text.empty() || text.size()>16384) return {};
      const auto paletteTags=tags();
      if (text==cached && paletteTags==colors) return markup;
      if (busy) return {};
      if (text.size()<=1536) {
        auto result=parser->highlight(text,paletteTags,false);
        if (!result.empty()) {
          cached=text;
          colors=paletteTags;
          markup=std::move(result);
          return markup;
        }
      }
      busy=true;
      BlockingPool::instance().run([weak=weak_from_this(),syntaxParser=parser,page=std::string(text),paletteTags]() mutable {
        if (weak.expired()) return;
        auto painted=syntaxParser->highlight(page,paletteTags,true);
        DeferredCall::callLater([weak,page=std::move(page),paletteTags,painted=std::move(painted)]() mutable {
          if (const auto owner=weak.lock()) {
            owner->busy=false;
            owner->cached=std::move(page);
            owner->colors=std::move(paletteTags);
            owner->markup=std::move(painted);
            // The widget asks again with its *current* bytes, so stale colours can never replace an edit.
            owner->ready();
          }
        });
      });
      return {};
    }
  };
}

namespace editor {
  desk::text::DocumentInput::Markup syntax(std::string_view language, std::function<void()> ready) {
    if (const auto* spec=grammar(language)) {
      auto state=std::make_shared<Decoration>();
      state->parser=std::make_shared<Highlighter>(spec);
      state->ready=std::move(ready);
      return [state](std::string_view text){return state->draw(text);};
    }
    return {};
  }
}
