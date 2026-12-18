#include "editor.h"
#include "languages.h"
#include "prefs_window.h"
#include "syntax.h"
#include "text_style.h"
#include "typing.h"

#include "app/prefs_inspector.h"
#include "core/deferred_call.h"
#include "ui/builders.h"
#include "render/render_target.h"
#include "ui/controls/markdown_view.h"
#include "ui/controls/flex.h"
#include "ui/controls/selection_list.h"
#include "ui/controls/status_row.h"
#include "ui/style.h"

#include <charconv>
#include <format>
#include "core/input/key_symbols.h"
#include <glib.h>

namespace editor {
  namespace {
    std::string folded(std::string_view value) {
      const std::unique_ptr<gchar, decltype(&g_free)> result(
          g_utf8_casefold(value.data(), static_cast<gssize>(value.size())), g_free);
      return result.get();
    }

    std::unique_ptr<Button> item(std::string title, float scale, std::function<void()> action, bool selected = false) {
      return ui::button({.text=std::move(title), .fontSize=Tokens::typeBody.size * scale, .selected=selected,
                        .contentAlign=ButtonContentAlign::Start,
                        .variant=selected ? ButtonVariant::Tonal : ButtonVariant::Ghost, .onClick=std::move(action)});
    }

    std::unique_ptr<StatusRow> listRow(float scale, StatusRow::Data data, std::function<void()> action) {
      auto row = std::make_unique<StatusRow>(scale);
      row->setOneLine(data.status.empty());
      row->setData(data);
      row->setOnClick(std::move(action));
      return row;
    }

    std::string previewSource(const Snapshot& text) {
      // Never feed a multi-megabyte Markdown file into the preview's scene builder.
      auto n = std::min<std::size_t>(text.size(), 64 * 1024);
      while (!text.boundary(n)) --n;
      return text.read(0,n) + (n == text.size() ? "" : "\n\n*Preview clipped*");
    }

    // The typing edit of a key at `view`, as a replacement of document bytes. A caret more than 64 KB into its line
    // (minified text) or a selection that large is typed plainly.
    std::optional<desk::text::DocumentInput::Replacement> typed(const desk::text::DocumentInput::EditKey& key,
                                                                const Snapshot& text, Selection view,
                                                                const EditorSettings& settings,
                                                                const ResolvedIndent& indent) {
      using Kind = desk::text::DocumentInput::EditKey::Kind;
      constexpr std::size_t kReach = 64 * 1024;
      const auto lineStart = text.lineStart(text.lineAt(view.start()));
      if (view.start() - lineStart > kReach || view.end() - view.start() > kReach) return std::nullopt;
      const auto before = text.read(lineStart, view.start() - lineStart);
      const auto selected = text.read(view.start(), view.end() - view.start());
      const auto after = text.read(view.end(), 8);
      const TypingRule rule{.indentNewLines = settings.indentNewLines, .closePairs = settings.closePairs,
                            .style = indent.style, .width = indent.width};
      const auto edit = typingEdit(key.kind == Kind::Enter ? TypingKey::Enter
                                   : key.kind == Kind::Backspace ? TypingKey::Backspace : TypingKey::Text,
                                   key.text, {before, selected, after}, rule);
      if (!edit) return std::nullopt;
      const auto first = view.start() - edit->eraseBefore;
      return desk::text::DocumentInput::Replacement{{first, view.end() + edit->eraseAfter}, edit->text,
                                                    {first + edit->anchor, first + edit->caret}};
    }

    std::string position(const Snapshot& text, const Selection view,bool terse=false) {
      const auto line = text.lineAt(view.caret);
      const auto col=1+text.characterAt(view.caret)-text.characterAt(text.lineStart(line));
      return terse ? std::format("{}:{}",line+1,col) : std::format("Ln {}, Col {}",line+1,col);
    }
  }

  std::unique_ptr<Node> Editor::actionButton(std::string text, std::string glyph, std::string command) {
    const auto* action = commands().find(command);
    return ui::button({.text=std::move(text), .glyph=std::move(glyph),
                       .controlHeight=Style::controlHeight * m_window->uiScale(), .enabled=commands().isEnabled(command),
                       .variant=ButtonVariant::Ghost, .tooltip=action ? action->label : command,
                       .onClick=[this, command] { commands().run(command); }});
  }

  std::unique_ptr<Node> Editor::tools(float scale) {
    auto row = ui::row({.align=FlexAlign::Center, .justify=FlexJustify::End, .gap=Style::spaceXs*scale});
    row->addChild(actionButton("", "search", "edit.find"));
    return row;
  }

  std::unique_ptr<Node> Editor::empty(float width, float height) {
    const auto s = m_window->uiScale();
    auto col = ui::column({.align=FlexAlign::Center, .justify=FlexJustify::Center,
                           .gap=Style::spaceLg*s, .width=width, .height=height});
    col->addChild(ui::label({.text="Text Editor", .fontSize=Tokens::typeTitle1.size*s}));
    if (m_wait) return col;
    auto row = ui::row({.gap=Style::spaceSm*s});
    row->addChild(actionButton("New draft", "plus", "file.new"));
    row->addChild(actionButton("Open…", "folder-open", "file.open"));
    col->addChild(std::move(row));
    const auto recent=state().get("/recent",std::vector<std::string>{});
    if (!recent.empty()) col->addChild(ui::label({.text="Recent files", .color=colorSpecFromRole(ColorRole::Label2)}));
    for (std::size_t i=0;i<std::min<std::size_t>(4,recent.size());++i) {
      const Path file(recent[i]);
      col->addChild(item(file.filename().string(),s,[this,file]{ m_session->open(file); }));
    }
    if (!m_session->warning.empty()) col->addChild(ui::label({.text=m_session->warning, .maxWidth=width}));
    return col;
  }

  std::unique_ptr<Node> Editor::sidebar(float width, float height) {
    const auto s = m_window->uiScale();
    const auto gap = Style::spaceSm*s;
    auto side = ui::column({.align=FlexAlign::Stretch, .gap=gap, .padding=gap, .clipChildren=true, .width=width,
                            .height=height});
    side->addChild(ui::searchCapsule({.placeholder=m_sidebar==3 ? "Search text" : "Quick open",
         .keycap=m_sidebar==3 ? "" : "Ctrl P", .scale=s, .value=m_sidebar==3 ? m_filter : std::string{},
         .onChange=[this](const std::string& query) { if (m_sidebar==3) m_filter=query; },
         .onSubmit=[this](const std::string& query) {
           if (m_sidebar==3) { remember(); m_filter=query; m_session->review(m_filter,m_substitute,m_folder); }
           else show(Panel::Quick,query);
         }}));
    side->addChild(ui::segmented({.options=std::vector<ui::SegmentedOption>{{"Open"},{"Folder"},{"Outline"},{"Search"}},
        .selectedIndex=m_sidebar, .fontSize=Tokens::typeFootnote.size, .scale=s, .compact=true,
        .onChange=[this](std::size_t i){ remember(); m_sidebar=i; m_window->requestRebuild(); }}));
    auto scroll = ui::scrollView({.flexGrow=1.0F});
    auto rows = ui::column({.align=FlexAlign::Stretch,.gap=Style::spaceXs*s,.width=width-2*gap});
    auto t = m_session->active();
    if (m_sidebar == 0) {
      auto header=ui::row({.align=FlexAlign::Center,.gap=gap,.paddingH=gap});
      header->addChild(ui::label({.text="Open documents",.fontSize=Tokens::typeFootnote.size*s,
                                  .color=colorSpecFromRole(ColorRole::Label2), .flexGrow=1.0F}));
      if (!m_wait) header->addChild(actionButton("","plus","file.new"));
      rows->addChild(std::move(header));
      auto list = std::make_unique<SelectionList>(s);
      Node* selected = nullptr;
      for (const auto& tab : m_session->tabs()) {
        auto row = listRow(s, {.symbol=!tab->conflictPath.empty() ? "alert-circle" : tab->language=="Markdown" ? "markdown" :
            (tab->language=="Plain text" || tab->language=="Log") ? "file-text" : "file-code",
            .symbolDanger=tab->failed || !tab->conflictPath.empty(), .name=tab->title(), .status=tab->status(m_settings.autosave), .selected=tab==t},
            [this,tab]{ remember(); m_session->focus(tab); });
        row->setActions({{.glyph="x", .tooltip="Close document",
                          .onClick=[this,tab]{ remember(); m_session->requestClose(tab); }}});
        if (tab==t) selected=row.get();
        list->addChild(std::move(row));
      }
      list->setSelected(selected,false);
      rows->addChild(std::move(list));
    } else if (m_sidebar == 1) {
      rows->addChild(actionButton("Choose folder…","folder-open","file.project"));
      if (auto project=m_session->project) {
        const auto root=project->root;
        auto list = std::make_unique<SelectionList>(s);
        Node* selected = nullptr;
        if (project->limited) rows->addChild(ui::label({.text="Partial listing. Choose a smaller folder to search.",.maxWidth=width-2*gap}));
        else if (project->pending) rows->addChild(ui::label({.text="Reading folder…",.maxWidth=width-2*gap}));
        else list->addChild(listRow(s,{.symbol="folder",.name=root.filename().string()},
                                    [this,root]{ remember(); m_session->chooseProject(root); }));
        for (const auto& path : project->files) {
          const bool open=t && path==t->path;
          auto row=listRow(s,{.symbol="file-text",.name=path.lexically_relative(root).string(),.selected=open},
                           [this,path,root]{ remember(); m_session->open(path,0,{},root); });
          if (open) selected=row.get();
          list->addChild(std::move(row));
        }
        list->setSelected(selected,false);
        rows->addChild(std::move(list));
      }
    } else if (m_sidebar == 2) {
      if (t && t->symbolVersion==t->buffer->revision()) {
        auto list = std::make_unique<SelectionList>(s);
        for (const auto& [label, offset] : t->symbols)
          list->addChild(listRow(s,{.symbol="hash",.name=label},
                                 [this,t,offset,revision=t->symbolVersion]{ m_session->gotoSymbol(t,revision,offset); }));
        rows->addChild(std::move(list));
      }
    } else {
      rows->addChild(ui::input({.value=m_substitute,.placeholder="Replace with",
        .onChange=[this](const std::string& query){m_substitute=query;},
        .onSubmit=[this](const std::string&){remember();m_session->review(m_filter,m_substitute,m_folder);}}));
      rows->addChild(ui::segmented({.options=std::vector<ui::SegmentedOption>{{"Open files"},{"In folder"}},
        .selectedIndex=m_folder ? 1U : 0U, .fontSize=Tokens::typeFootnote.size, .scale=s, .compact=true,
        .onChange=[this](std::size_t i){remember();m_folder=i==1;m_session->reviewPlan.reset();redraw();}}));
      const auto plan=m_session->reviewPlan;
      const auto project=m_session->project;
      if (m_folder) rows->addChild(actionButton(project ? project->root.filename().string() : "Choose folder…","folder-open","file.project"));
      if (m_folder && (!project || project->pending || project->limited)) {
        if (project) rows->addChild(ui::label({.text=project->pending ? "Reading folder…" : "Choose a smaller folder to search.",.maxWidth=width-2*gap}));
      } else {
        rows->addChild(item("Review replacements…",s,[this]{
          remember();
          m_session->review(m_filter,m_substitute,m_folder);
        }));
      }
      if (plan && !plan->pending && !plan->overLimit) {
        rows->addChild(ui::label({.text=std::format("{} matches in {} files",plan->count,plan->files.size()),
          .maxWidth=width-2*gap}));
        if (plan->skipped) rows->addChild(ui::label({.text=std::format("{} files skipped (read-only, binary or too large).",plan->skipped),
          .maxWidth=width-2*gap}));
        if (plan->count) {
          rows->addChild(ui::label({.text=std::format("“{}” → “{}” · drafts only",plan->query,plan->replacement),
            .maxWidth=width-2*gap,.maxLines=2}));
          rows->addChild(item("Apply to drafts",s,[this,plan]{
            remember();
            if (m_session->reviewPlan!=plan || m_filter!=plan->query || m_substitute!=plan->replacement || m_folder!=plan->folder) {
              m_session->review(m_filter,m_substitute,m_folder);
              return;
            }
            m_session->applyReview();
          }));
        }
        auto matches = std::make_unique<SelectionList>(s);
        for (std::size_t i=0;i<plan->files.size();++i) {
          const auto& file=plan->files[i];
          const auto label=plan->folder && project ? file.path.lexically_relative(project->root).string() : file.tab->title();
          matches->addChild(ui::label({.text=std::format("{} ({})",label,file.hits.size()),
            .fontSize=Tokens::typeFootnote.size*s,.maxWidth=width-2*gap,.maxLines=1}));
          for (std::size_t j=0;j<std::min<std::size_t>(file.hits.size(),3);++j) {
            const auto line=file.before.lineAt(file.hits[j].start());
            const auto start=file.before.lineStart(line);
            auto end=std::min(file.before.lineStart(line+1),start+120);
            while (!file.before.boundary(end)) --end;
            auto sample=file.before.read(start,end-start);
            if (sample.ends_with('\n')) sample.pop_back();
            matches->addChild(listRow(s,{.symbol="search",.name=std::format("{}  {}",line+1,sample)},[this,plan,i,j]{
              remember();
              if (m_session->reviewPlan==plan) m_session->selectMatch(i,j);
            }));
          }
        }
        rows->addChild(std::move(matches));
      } else if (plan) rows->addChild(ui::label({.text=plan->pending ? "Searching…" : "Cannot preview the full search. Narrow the scope.",
                                                .maxWidth=width-2*gap}));
    }
    scroll->content()->addChild(std::move(rows));
    side->addChild(std::move(scroll));
    return side;
  }

  std::vector<std::pair<std::string, std::function<void()>>> Editor::choices() {
    std::vector<std::pair<std::string, std::function<void()>>> result;
    const auto t = m_session->active();
    const bool symbols = m_panel==Panel::Quick && m_query.starts_with('@');
    auto key = folded(m_query);
    if (symbols) key.erase(0,1);
    const bool keys=m_panel==Panel::Keys;
    if (keys) std::erase(key,' ');
    const auto add = [&](const std::string& label, std::function<void()> action) {
      auto search=folded(label);
      if (keys) std::erase(search,' ');
      if ((keys || result.size()<8) && search.contains(key))
        result.emplace_back(label,[this,action=std::move(action)] { show(Panel::None); action(); });
    };
    if (m_panel==Panel::Commands || keys) {
      for (const auto& cmd : commands().commands()) {
        if (!commands().isEnabled(cmd.id) || (keys && !cmd.shortcut && !cmd.alternate)) continue;
        auto label=cmd.label;
        if (cmd.shortcut) label+="    "+keyChordDisplayLabel(*cmd.shortcut);
        if (cmd.alternate) label+="    "+keyChordDisplayLabel(*cmd.alternate);
        add(label,[this,cmdId=cmd.id]{ commands().run(cmdId); });
      }
    } else if (m_query.starts_with(':')) {
      if (const auto offset=lineTarget(t)) {
        const auto& text=t->buffer->text();
        const auto line=text.lineAt(*offset);
        auto end=std::min(text.lineStart(line+1),*offset+96);
        while (!text.boundary(end)) --end;
        auto preview=text.read(*offset,end-*offset);
        if (preview.ends_with('\n')) preview.pop_back();
        result.emplace_back(std::format("Line {} / {}    {}",line+1,text.lines(),preview),[this]{ jump(); });
      }
    } else if (symbols && t) {
      if (t->symbolVersion==t->buffer->revision()) for (const auto& [name,offset] : t->symbols)
        add(name,[this,t,offset,revision=t->symbolVersion]{ m_session->gotoSymbol(t,revision,offset); });
    } else {
      for (const auto& tab : m_session->tabs()) add(tab->title(),[this,tab]{ m_session->focus(tab); });
      if (const auto project=m_session->project) for (const auto& path : project->files) {
        const auto root=project->root;
        if (!t || path!=t->path) add(path.lexically_relative(root).string(),[this,path,root]{m_session->open(path,0,{},root);});
      }
      if (!m_wait) add("Open file…",[this]{ choose(false); });
    }
    return result;
  }

  std::unique_ptr<Node> Editor::quick(float width) {
    const auto s = m_window->uiScale();
    auto box = ui::column({.align=FlexAlign::Stretch, .gap=Style::spaceXs*s, .padding=Style::spaceSm*s,
        .fill=colorSpecFromRole(ColorRole::SolidRegular), .radius=Style::scaledRadiusLg(s), .width=width});
    box->addChild(ui::input({.out=&m_prompt,.value=m_query,
       .placeholder=m_panel==Panel::Keys ? "Keyboard shortcuts" : m_panel==Panel::Commands ? "Run a command" : "File, @symbol or :line",
       .onChange=[this](const std::string& q){ m_query=q; m_window->requestRebuild(); },
       .onSubmit=[this](const std::string&){ auto results=choices(); if (!results.empty()) results.front().second(); }}));
    auto options=choices();
    if (m_panel==Panel::Keys) {
      auto scroll=ui::scrollView({.height=Style::controlHeight*s*static_cast<float>(std::min<std::size_t>(6,options.size()))});
      auto rows=ui::column({.align=FlexAlign::Stretch,.width=std::max(0.0F,width-2*Style::spaceSm*s)});
      for (auto& [label,action] : options) rows->addChild(item(label,s,std::move(action)));
      scroll->content()->addChild(std::move(rows));
      box->addChild(std::move(scroll));
    } else for (auto& [label,action] : options) box->addChild(item(label,s,std::move(action)));
    return box;
  }

  std::unique_ptr<Node> Editor::search(float width) {
    const auto s = m_window->uiScale();
    const auto gap = Style::spaceXs*s;
    auto box = ui::column({.align=FlexAlign::Stretch, .gap=gap, .padding=gap,
        .fill=colorSpecFromRole(ColorRole::Fill3), .radius=Style::scaledRadiusLg(s), .width=std::min(width,Tokens::componentSidebarWidth*2*s)});
    auto row = ui::row({.align=FlexAlign::Center,.gap=gap});
    row->addChild(ui::input({.out=&m_prompt, .value=m_query, .placeholder="Find", .frameVisible=false,
        .flexGrow=1.0F, .onChange=[this](const std::string& q){ m_query=q; },
        .onSubmit=[this](const std::string&){ find(false); }}));
    const auto toggle = [&](std::string text, std::string title, bool& setting) {
      row->addChild(ui::button({.text=std::move(text), .fontSize=Tokens::typeFootnote.size*s,
          .selected=setting, .variant=ButtonVariant::Ghost, .tooltip=std::move(title), .paddingH=gap,
          .onClick=[this,&setting]{ setting=!setting; redraw(); }}));
    };
    toggle("Aa","Match case",m_case);
    toggle("ab","Whole word",m_word);
    toggle(".*","Regular expression",m_regex);
    row->addChild(ui::button({.glyph="chevron-up",.variant=ButtonVariant::Ghost,.tooltip="Previous",
                             .onClick=[this]{ find(true); }}));
    row->addChild(ui::button({.glyph="chevron-down",.variant=ButtonVariant::Ghost,.tooltip="Next",
                             .onClick=[this]{ find(false); }}));
    row->addChild(actionButton("","x","view.dismiss"));
    box->addChild(std::move(row));
    if (m_panel==Panel::Replace) {
      auto second = ui::row({.align=FlexAlign::Center,.gap=gap});
      second->addChild(ui::input({.value=m_replacement, .placeholder="Replace with", .frameVisible=false,
           .flexGrow=1.0F, .onChange=[this](const std::string& v){ m_replacement=v; },
           .onSubmit=[this](const std::string&){ find(false,true); }}));
      second->addChild(ui::button({.text="Replace", .variant=ButtonVariant::Ghost,
                                   .onClick=[this]{ find(false,true); }}));
      second->addChild(ui::button({.text="Replace all", .variant=ButtonVariant::Secondary,
                                   .onClick=[this]{ find(false,true,true); }}));
      box->addChild(std::move(second));
    }
    return box;
  }

  void Editor::metadata(std::size_t slot, float x, float y) {
    auto t = m_session->active();
    if (!t) return;
    remember();
    if (slot==0) { commands().run("go.line"); return; }
    std::vector<std::string> names;
    for (const auto& language : languages()) {
      names.emplace_back(language.name);
      if (language.name=="Markdown") names.emplace_back("Markdown · UI font");
    }
    const std::vector<std::vector<std::string>> lists{
      {}, std::move(names), {"2 spaces","4 spaces","8 spaces","Tabs"},
      {"UTF-8","UTF-8 with BOM","UTF-16 LE","UTF-16 BE"}, {"LF","CRLF","CR"}};
    const auto labels=lists.at(slot);
    std::vector<ContextMenuControlEntry> items;
    for (const auto& title : labels)
      items.push_back({.id=static_cast<int>(items.size()+1),.label=title,.enabled=slot<3 || !t->readOnly});
    m_window->openContextMenu(std::move(items),x,y,[this,t,labels,slot](std::int32_t selected){
      if (selected<=0 || static_cast<std::size_t>(selected)>labels.size() || m_session->active()!=t) return;
      const auto& pick=labels[static_cast<std::size_t>(selected-1)];
      if (slot==1) {
        const bool interfaceFont=pick=="Markdown · UI font";
        if (interfaceFont || pick=="Markdown") t->proseFont=interfaceFont;
        else t->proseFont.reset();
        m_session->setLanguage(t,interfaceFont ? "Markdown" : pick);
      }
      if (slot==2)
        m_session->pickIndent(t,pick=="Tabs" ? IndentRule{IndentStyle::Tabs,t->indent.width}
                                             : IndentRule{IndentStyle::Spaces,pick.front()-'0'});
      if (slot==3) {
        const auto encoding=selected==3 ? Encoding::Utf16LE : selected==4 ? Encoding::Utf16BE : Encoding::Utf8;
        const bool mark=selected!=1;
        if (t->encoding!=encoding || t->bom!=mark) {
          t->encoding=encoding;
          t->bom=mark;
          m_session->edit(t);
        }
      }
      if (slot==4 && t->ending=="Mixed") t->notice="Mixed line endings are preserved. Conversion is unavailable.";
      else if (slot==4 && t->ending!=pick) { t->ending=pick; m_session->edit(t); }
      redraw();
    });
  }

  void Editor::textPopover(const Node* anchor) {
    if (!m_window || !anchor) return;
    constexpr float width=300.0F;
    const float pad=Tokens::spaceP12, gap=Tokens::spaceP8;
    const float height=pad*2+gap*2+1+Tokens::sizeRow*6+Style::cardPadding*2+4;
    m_window->openPopover(anchor,width,height,[this,pad,gap,width](float s)->std::unique_ptr<Node> {
      using Inspector=PrefsInspector;
      const auto& now=m_settings;
      const auto toggle=[this](bool value,std::function<void(EditorSettings&,bool)> set) {
        return Inspector::toggle(value,[this,set=std::move(set)](bool on) {
          change([&](EditorSettings& x) { set(x,on); });
          DeferredCall::callLaterIfAlive(m_session,[this]{ if (m_window) m_window->refreshPopover(); });
        });
      };
      Inspector::Group group{.pane=Inspector::kMain};
      group.rows.push_back({.label="Text size",.control=Inspector::stepper(now.size,SettingsLimits::kFontSizeMin,
          SettingsLimits::kFontSizeMax," px",[this](int v) {
            change([v](EditorSettings& x) { x.size=v; });
            DeferredCall::callLaterIfAlive(m_session,[this]{ if (m_window) m_window->refreshPopover(); });
          })});
      group.rows.push_back({.label="Wrap lines",.control=toggle(now.wrap,[](EditorSettings& x,bool on) { x.wrap=on; })});
      group.rows.push_back({.label="Line numbers",
          .control=toggle(now.lineNumbers,[](EditorSettings& x,bool on) { x.lineNumbers=on; })});
      group.rows.push_back({.label="Show spaces and tabs",.control=toggle(now.whitespace!=ShowWhitespace::None,
          [](EditorSettings& x,bool on) { x.whitespace=on ? ShowWhitespace::All : ShowWhitespace::None; })});
      group.rows.push_back({.label="Limit line width",
          .control=toggle(now.limitWidth,[](EditorSettings& x,bool on) { x.limitWidth=on; })});
      const float inner=width-2*pad;
      auto box=ui::column({.align=FlexAlign::Stretch,.gap=gap*s,.padding=pad*s});
      box->addChild(Inspector::card(group,s,inner*s));
      box->addChild(ui::separator({.color=colorSpecFromRole(ColorRole::Separator)}));
      auto line=ui::row({.align=FlexAlign::Center,.gap=Tokens::spaceP12*s,.paddingH=Tokens::spaceP12*s,
                         .minHeight=Tokens::sizeRow*s,.width=inner*s});
      line->addChild(ui::label({.text="Preferences…",.fontSize=Tokens::typeBody.size*s,
                                .color=colorSpecFromRole(ColorRole::Label1),.flexGrow=1.0F}));
      if (const auto* command=commands().find("app.preferences"); command && command->shortcut)
        line->addChild(keycaps(*command->shortcut,s));
      box->addChild(ui::inputArea({.cursorShape=::CursorShape::Pointer,.width=inner*s,.height=Tokens::sizeRow*s,
          .onClick=[this](const InputArea::PointerData&) {
            DeferredCall::callLaterIfAlive(m_session,[this]{
              if (!m_window) return;
              m_window->closePopover();
              commands().run("app.preferences");
            });
          }},std::move(line)));
      return box;
    },AppPopover::Side::Above,[this](bool open) {
      m_textOpen=open;
      if (m_textButton) m_textButton->setSelected(open);
    });
  }

  void Editor::refreshChip() {
    if (!m_chip || !m_window || !m_primary) return;
    auto* input=m_secondary && m_second ? m_second : m_primary;
    bool hide=m_chipDelay.active() || input->composing();
    if (const auto stop=input->visibleAt(input->selection().caret)) {
      float x=0,y=0,left=0,top=0;
      Node::mapToScene(input,stop->x,stop->y,x,y);
      Node::mapToScene(m_chip,0,0,left,top);
      const auto safe=Style::spaceSm*m_window->uiScale();
      hide=hide || (x>=left-safe && x<=left+m_chip->width()+safe && y+stop->height>=top-safe &&
                    y<=top+m_chip->height()+safe);
    }
    m_chip->setVisible(!hide);
  }

  void Editor::layoutChip() {
    if (!m_chip || !m_primary || !m_window) return;
    const auto s=m_window->uiScale();
    auto* field=m_secondary && m_second ? m_second : m_primary;
    // The chip follows the focused pane through sidebar and split transitions.
    auto* pane=field->parent();
    auto* card=m_chip->parent();
    if (!pane || !card) return;
    auto* surface=m_window->surface();
    ScaledRenderer renderer(loop().renderContext(),surface ? surface->renderTarget().contentScale() : 1.0F);
    m_chip->layout(renderer);
    float right=0,bottom=0,left=0,top=0;
    Node::mapToScene(pane,pane->width(),pane->height(),right,bottom);
    Node::mapFromScene(card,right,bottom,right,bottom);
    const auto inset=(m_compactChip ? Style::spaceSm : Style::spaceMd)*s;
    const auto trailing=(right<=card->width()/2 ? right+Style::spaceXs*s : card->width())-inset;
    m_chip->setPosition(std::max(inset,trailing-m_chip->width()),card->height()-inset-m_chip->height());
    Node::mapToScene(m_chip,0,0,left,top);
    Node::mapFromScene(field,left,top,left,top);
    const auto safe=Style::spaceSm*s;
    field->setBottomRightClearance(field->width()-left+safe,field->height()-top+safe);
    if (m_second) (field==m_second ? m_primary : m_second)->setBottomRightClearance(0,0);
    refreshChip();
  }

  std::unique_ptr<Node> Editor::chip(Tab t, float width) {
    const auto s=m_window->uiScale();
    const auto pad=Style::spaceXs*s;
    m_compactChip=width<=Tokens::componentSidebarWidth*1.5F*s;
    m_terseChip=width<(Tokens::componentSidebarWidth+2*Tokens::sizeControlM)*s;
    const auto font=(m_compactChip ? Tokens::typeCaption.size : Tokens::typeFootnote.size)*s;
    const auto inner=(m_terseChip ? Style::spaceXs : m_compactChip ? Style::spaceMd/2 : Style::spaceSm)*s;
    // The in-scene chip needs opaque tint because there is no backdrop blur over text.
    auto row=ui::row({.align=FlexAlign::Center,.padding=pad,.fill=Style::windowGlassFill(1.0F),
        .radius=Tokens::radiusPill,.border=colorSpecFromRole(ColorRole::Stroke),.borderWidth=s/2,
        .height=Style::controlHeightSm*s+2*pad,.participatesInLayout=false});
    row->setElevation(&Tokens::elevationE3,s);
    row->setZIndex(1);
    m_chip=row.get();
    const auto language=m_terseChip && t->language=="Markdown" ? "MD" :
                        m_terseChip && t->language=="Plain text" ? "Text" : t->language;
    const std::string labels[]{position(t->buffer->text(),t->activeView(),m_terseChip),language,
        t->indent.style==IndentStyle::Tabs ? "Tabs" : std::to_string(t->indent.width)+(m_terseChip ? "sp" : " spaces"),
        t->encoding==Encoding::Utf16LE ? "UTF-16 LE" : t->encoding==Encoding::Utf16BE ? "UTF-16 BE" :
        t->bom ? "UTF-8 BOM" : "UTF-8",t->ending,"Aa"};
    constexpr const char* titles[]{"Go to line","Language","Indentation","Encoding","Line ending","Text and view"};
    constexpr std::size_t textSlot=5;
    for (std::size_t i=0;i<std::size(labels);++i) {
      if (i) row->addChild(ui::box({.fill=colorSpecFromRole(ColorRole::Separator),.width=s,.height=Style::spaceMd*s}));
      auto palette=Button::defaultPalette(ButtonVariant::Ghost);
      if (i!=0) palette.normal.label=colorSpecFromRole(ColorRole::Label2);
      auto button=ui::button({.out=i==0 ? &m_position : nullptr,.text=labels[i],.fontSize=font,
          .controlHeight=Style::controlHeightSm*s,.variant=ButtonVariant::Ghost,.customPalette=palette,.tooltip=titles[i],
          .paddingV=0.0F,.paddingH=inner,.radius=Tokens::radiusPill});
      if (i==textSlot) {
        m_textButton=button.get();
        button->setSelected(m_textOpen);
        button->setOnClick([this,source=button.get()] { textPopover(source); });
      } else button->setOnClick([this,i,source=button.get()] {
        float x=0,y=0;
        Node::absolutePosition(source,x,y);
        metadata(i,x,y);
      });
      button->label()->setFontWeight(i==0 ? FontWeight::SemiBold : FontWeight::Medium);
      row->addChild(std::move(button));
    }
    return row;
  }

  std::unique_ptr<Node> Editor::pane(Tab t, bool secondary, float width, float height) {
    const auto s=m_window->uiScale();
    const bool preview=m_linePreview && secondary==m_secondary;
    const Selection initial=preview ? Selection{*m_linePreview,*m_linePreview} : secondary ? t->other : t->view;
    auto field=std::make_unique<desk::text::DocumentInput>(t->buffer,initial,t->readOnly || preview);
    auto* input=field.get();
    if (const auto frame=secondary ? t->otherViewport : t->viewport; !preview && frame)
      field->reveal(initial,frame);
    if (secondary) m_second=input;
    else m_primary=input;
    const auto& settings=m_settings;
    const auto style=textStyle(settings,m_scheme,*t,s);
    const auto gutterWidth=settings.lineNumbers ? std::min(width/5,Tokens::sizeControlM*s) : 0.0F;
    auto group=ui::row({.align=FlexAlign::Stretch,.clipChildren=true,.width=width,.flexGrow=1.0F});
    auto* surface=m_window->surface();
    ScaledRenderer measure(loop().renderContext(),surface ? surface->renderTarget().contentScale() : 1.0F);
    const auto advance=characterAdvance(style,measure);
    const auto layout=fieldLayout(style,settings,advance,width,gutterWidth);
    field->setSize(width-layout.spacer,height);
    field->setFlexGrow(1.0F);
    styleField(*field,style,settings,*t,[this,input]{
      if (!m_window) return;
      input->refreshMarkup();
      m_window->invalidate();
    });
    field->setHorizontalPadding(layout.padding);
    auto numbers=fieldChrome(style,settings,layout,advance,gutterWidth,height);
    field->onViewport([this,t,input,secondary,update=std::move(numbers.update)] {
      rememberPane(t,input,secondary);
      const auto& text=t->buffer->text();
      auto* surface=m_window->surface();
      ScaledRenderer renderer(loop().renderContext(),surface ? surface->renderTarget().contentScale() : 1.0F);
      update(*input,*t->buffer,renderer);
      const auto view=input->selection();
      if (m_position && m_built==t && secondary==m_secondary && !input->composing() && text.boundary(view.caret))
        m_position->setText(position(text,view,m_terseChip));
      if (m_built==t && secondary==m_secondary) refreshChip();
    });
    auto gutter=std::move(numbers.node);
    group->addChild(ui::node({.width=layout.spacer}));
    field->onCommand([this,t,input](auto k,auto mods){
      if (k==XKB_KEY_Tab && !mods && !t->readOnly && !input->composing()) {
        const auto indent=t->indent.style==IndentStyle::Tabs ? std::string("\t")
                                                             : std::string(static_cast<std::size_t>(t->indent.width),' ');
        input->textInputApplyEdit({.commitText=indent,.hasCommitText=true});
        return true;
      }
      return commands().handleKey(k,mods);
    });
    field->setEditFilter([this,t](const auto& key,const Snapshot& text,Selection view){
      return typed(key,text,view,m_settings,t->indent);
    });
    field->setOnFocusGain([this,t,input,secondary]{
      if (m_built!=t || m_linePreview) return;
      m_secondary=t->secondary=secondary;
      if (m_position) m_position->setText(position(t->buffer->text(),input->selection(),m_terseChip));
      if (m_chip) m_chip->markLayoutDirty();
      m_session->viewChanged();
    });
    field->onEdit([this,t,input,secondary]{
      if (m_built!=t) return;
      m_secondary=t->secondary=secondary;
      rememberPane(t,input,secondary);
      if (auto* other = secondary ? m_primary : m_second) {
        t->rebasePeer();
        const auto target=secondary ? t->view : t->other;
        other->reveal(target,secondary ? t->viewport : t->otherViewport);
      }
      m_session->edit(t);
      if (m_chip) m_chip->setVisible(false);
      m_chipDelay.start(std::chrono::milliseconds(750),[this,t]{
        m_chipDelay.stop();
        if (m_built!=t || !m_chip || !m_position) return;
        remember();
        m_position->setText(position(t->buffer->text(),m_secondary ? t->other : t->view,m_terseChip));
        refreshChip();
        m_window->invalidate();
      });
      if (m_preview) m_previewDelay.start(std::chrono::milliseconds(200),[this,t]{
        if (m_built!=t || !m_preview) return;
        m_preview->setMarkdown(previewSource(t->buffer->text()),m_window->uiScale());
        m_window->invalidate();
      });
    });
    group->addChild(std::move(field));
    gutter->setParticipatesInLayout(false);
    gutter->setSize(gutterWidth,height);
    gutter->setPosition(layout.gutterX,0.0F);
    group->addChild(std::move(gutter));
    return group;
  }

  std::unique_ptr<Node> Editor::content(float width, float height) {
    m_previewDelay.stop();
    if (m_built!=m_session->active()) m_chipDelay.stop();
    m_prompt=nullptr;
    m_primary=m_second=nullptr;
    m_chip=nullptr;
    m_textButton=nullptr;
    m_position=nullptr;
    m_preview=nullptr;
    auto t=m_built=m_session->active();
    m_secondary=t && t->split && t->secondary;
    m_linePreview=lineTarget(t);
    m_focus=true;
    const auto s=m_window->uiScale();
    const auto gap=Style::spaceSm*s;
    const auto inner=std::max(0.0F,width-2*gap);
    auto col=ui::column({.align=FlexAlign::Stretch,.gap=gap,.padding=gap,.clipChildren=true,.width=width,.height=height});
    if (m_panel==Panel::Quick || m_panel==Panel::Commands || m_panel==Panel::Keys) {
      col->addChild(quick(inner));
    }
    if (!t) {
      if (m_panel==Panel::None) return empty(width,height);
      return col;
    }
    const auto notice = m_session->warning.empty() ? t->notice : m_session->warning;
    if (!notice.empty()) {
      auto band=ui::row({.align=FlexAlign::Center,.gap=gap,.paddingH=gap,.fill=colorSpecFromRole(ColorRole::Fill3),
                         .radius=Style::scaledRadiusMd(s)});
      band->addChild(ui::label({.text=notice,.maxLines=2,.flexGrow=1.0F}));
      if (t->failed || !t->conflictPath.empty()) band->addChild(actionButton("Save as…","","file.save-as"));
      if (!t->conflictPath.empty()) {
        if (!t->external) band->addChild(item("Recreate file",s,[this,t]{
          remember();
          m_session->write(t,t->conflictPath,std::nullopt);
        }));
        else if (!t->comparison) band->addChild(item("Compare",s,[this,t]{remember();m_session->compare(t);}));
        else band->addChild(item("Replace…",s,[this,t]{remember();conflict(t,t->conflictPath,t->external);}));
      }
      band->addChild(ui::button({.glyph="x",.variant=ButtonVariant::Ghost,.tooltip="Dismiss",
         .onClick=[this,t]{ remember(); t->notice.clear(); t->comparison.reset(); m_session->warning.clear(); redraw(); }}));
      col->addChild(std::move(band));
    }
    if (t->original.bytes > kEditableBytes) {
      const auto count=(t->original.bytes-1)/kChunkBytes+1;
      auto bar=ui::row({.align=FlexAlign::Center,.gap=gap});
      bar->addChild(ui::label({.text=std::format("Read-only   ·   Chunk {} of {}",t->chunk+1,count),.flexGrow=1.0F}));
      bar->addChild(ui::input({.placeholder="Byte offset",.fontSize=Tokens::typeFootnote.size*s,
        .width=Tokens::componentSidebarWidth*s/2,.onSubmit=[this,t](const std::string& query) {
          std::uintmax_t offset=0;
          const auto end=query.data()+query.size();
          const auto result=std::from_chars(query.data(),end,offset);
          if (result.ec!=std::errc{} || result.ptr!=end || offset>=t->original.bytes) {
            t->notice="Enter a byte offset inside this file.";
            redraw();
            return;
          }
          m_session->open(t->path,offset/kChunkBytes,t,{},offset);
        }}));
      bar->addChild(ui::button({.text="Previous",.enabled=t->chunk>0,
          .onClick=[this,t]{ if(t->chunk) m_session->open(t->path,t->chunk-1,t); }}));
      bar->addChild(ui::button({.text="Next",.enabled=t->chunk+1<count,
          .onClick=[this,t]{m_session->open(t->path,t->chunk+1,t);}}));
      col->addChild(std::move(bar));
    } else if (t->readOnly) {
      auto bar=ui::row({.align=FlexAlign::Center,.gap=gap});
      bar->addChild(ui::label({.text="Read-only. Administrator access is unavailable.",.flexGrow=1.0F}));
      bar->addChild(actionButton("Save a copy","","file.save-as"));
      col->addChild(std::move(bar));
    }
    if (m_panel==Panel::Find || m_panel==Panel::Replace) {
      auto top=ui::row({.align=FlexAlign::Center,.justify=FlexJustify::End});
      top->addChild(search(inner));
      col->addChild(std::move(top));
    }
    auto area=ui::row({.align=FlexAlign::Stretch,.gap=gap,.clipChildren=true,.flexGrow=1.0F});
    const auto split=t->preview || t->split || t->comparison;
    const float paneWidth=split ? (inner-gap)/2 : inner;
    area->addChild(pane(t,false,paneWidth,height));
    if (t->comparison) {
      auto disk=std::make_unique<desk::text::DocumentInput>(t->comparison,t->view,true);
      styleField(*disk,textStyle(m_settings,m_scheme,*t,s),m_settings,*t,[this,view=disk.get()]{
        if (!m_window) return;
        view->refreshMarkup();
        m_window->invalidate();
      });
      disk->setSize(paneWidth,height);
      disk->setFlexGrow(1.0F);
      area->addChild(std::move(disk));
    } else if (t->split) area->addChild(pane(t,true,paneWidth,height));
    else if (t->preview) {
      auto scroll=ui::scrollView({.width=paneWidth,.flexGrow=1.0F});
      auto markdown=std::make_unique<MarkdownView>();
      markdown->setMarkdown(previewSource(t->buffer->text()),s);
      m_preview=markdown.get();
      scroll->content()->addChild(std::move(markdown));
      area->addChild(std::move(scroll));
    }
    col->addChild(std::move(area));
    if (m_panel!=Panel::Quick && m_panel!=Panel::Keys && m_panel!=Panel::Commands && t->original.bytes<=kEditableBytes)
      col->addChild(chip(t,paneWidth));
    return col;
  }
}
