#include "editor.h"
#include "languages.h"
#include "prefs_window.h"
#include "syntax.h"
#include "text_style.h"
#include "typing.h"

#include "app/prefs_inspector.h"
#include "core/deferred_call.h"
#include "i18n/i18n.h"
#include "ui/builders.h"
#include "render/render_target.h"
#include "ui/controls/button.h"
#include "ui/controls/markdown_view.h"
#include "ui/controls/flex.h"
#include "ui/controls/scroll_view.h"
#include "ui/controls/selection_list.h"
#include "ui/controls/status_row.h"
#include "ui/style.h"

#include <charconv>
#include <format>
#include "core/input/key_symbols.h"
#include <glib.h>

namespace editor {
  namespace {
    // The sidebar's views, in the order of its switch.
    constexpr std::size_t kSideOpen=0, kSideFolder=1, kSideOutline=2, kSideSearch=3;
    constexpr std::size_t kEmptyRecents=4;
    // Line numbers for a pane that grows are made for this much more height, so a window resize rarely makes them again.
    constexpr float kGutterRoom=1.25F;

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
      return text.read(0,n) + (n == text.size() ? "" : "\n\n*"+i18n::tr("editor.preview.clipped")+"*");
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
      return terse ? std::format("{}:{}",line+1,col) : i18n::tr("editor.properties.place","line",line+1,"column",col);
    }
  }

  std::unique_ptr<Node> Editor::actionButton(std::string text, std::string glyph, std::string command) {
    const auto* action = commands().find(command);
    return ui::button({.text=std::move(text), .glyph=std::move(glyph),
                       .controlHeight=Style::controlHeight * m_window->uiScale(), .enabled=action!=nullptr,
                       .variant=ButtonVariant::Ghost, .tooltip=action ? action->label : command,
                       .onClick=[this, command] { commands().run(command); }});
  }

  std::unique_ptr<Node> Editor::tools(float scale) {
    auto row = ui::row({.align=FlexAlign::Center, .justify=FlexJustify::End, .gap=Style::spaceXs*scale});
    auto find = actionButton("", "search", "edit.find");
    m_findTool = static_cast<Button*>(find.get());
    m_findTool->setEnabled(m_session->active()!=nullptr);
    row->addChild(std::move(find));
    return row;
  }

  std::unique_ptr<Node> Editor::empty() {
    if (m_session->loading()) return ui::node({});
    const auto s = m_window->uiScale();
    const auto& warning=m_session->warning;
    std::unique_ptr<Node> action;
    if (!m_wait) {
      auto col = ui::column({.align=FlexAlign::Center, .gap=Style::spaceLg*s});
      auto row = ui::row({.gap=Style::spaceSm*s});
      row->addChild(actionButton(i18n::tr("editor.commands.new-draft"), "plus", "file.new"));
      row->addChild(actionButton(i18n::tr("editor.commands.open"), "folder-open", "file.open"));
      col->addChild(std::move(row));
      const auto recent=state().get("/recent",std::vector<std::string>{});
      if (!recent.empty()) col->addChild(ui::label({.text=i18n::tr("editor.empty.recent"), .color=colorSpecFromRole(ColorRole::Label2)}));
      for (std::size_t i=0;i<std::min(kEmptyRecents,recent.size());++i) {
        const Path file(recent[i]);
        auto row=item(file.filename().string(),s,[this,file]{ m_session->open(file); });
        row->setMaxWidth(Tokens::componentEmptyMaxWidth*s);
        col->addChild(std::move(row));
      }
      action=std::move(col);
    }
    return ui::emptyState({.glyph="file-text", .title=i18n::tr("editor.empty.title"),
                           .body=!warning.empty() ? warning : m_wait ? std::string{} : i18n::tr("editor.empty.hint"),
                           .action=std::move(action), .scale=s});
  }

  std::unique_ptr<Node> Editor::sideSearch() {
    const bool text=m_sidebar==kSideSearch;
    return ui::searchCapsule({.placeholder=i18n::tr(text ? "editor.sidebar.search-text" : "editor.sidebar.quick-open"),
         .keycap=text ? "" : "Ctrl P", .scale=m_window->uiScale(), .value=text ? m_filter : std::string{},
         .onChange=[this](const std::string& query) { if (m_sidebar==kSideSearch) m_filter=query; },
         .onSubmit=[this](const std::string& query) {
           if (m_sidebar==kSideSearch) { remember(); m_filter=query; m_session->review(m_filter,m_substitute,m_folder); }
           else show(Panel::Quick,query);
         }});
  }

  std::unique_ptr<Node> Editor::sidebar(float width, float height) {
    const auto s = m_window->uiScale();
    const auto gap = Style::spaceSm*s;
    forgetSidebar();
    m_sideWidth=width-2*gap;
    auto side = ui::column({.out=&m_side, .align=FlexAlign::Stretch, .gap=gap, .padding=gap, .clipChildren=true, .width=width,
                            .height=height});
    side->addChild(ui::segmented({.options=std::vector<ui::SegmentedOption>{{i18n::tr("editor.sidebar.open")},
            {i18n::tr("editor.sidebar.folder")},{i18n::tr("editor.sidebar.outline")},{i18n::tr("editor.sidebar.search")}},
        .selectedIndex=m_sidebar, .fontSize=Tokens::typeFootnote.size, .scale=s, .compact=true,
        .onChange=[this](std::size_t i){ remember(); m_sidebar=i; redraw(); }}));
    auto scroll = ui::scrollView({.out=&m_sideScroll, .flexGrow=1.0F});
    auto rows = ui::column({.align=FlexAlign::Stretch,.gap=Style::spaceXs*s,.width=m_sideWidth});
    rows->addChild(ui::column({.out=&m_sideHead,.align=FlexAlign::Stretch,.gap=Style::spaceXs*s}));
    rows->addChild(ui::column({.out=&m_sideSlot,.align=FlexAlign::Stretch}));
    scroll->content()->addChild(std::move(rows));
    side->addChild(std::move(scroll));
    syncSidebar();
    return side;
  }

  Editor::SideKey Editor::sideKey() const {
    SideKey key{.view=m_sidebar};
    const auto t=m_session->active();
    if (m_sidebar==kSideOpen) key.tabs=m_session->tabs();
    if (m_sidebar==kSideFolder || m_sidebar==kSideSearch) {
      if (const auto& project=m_session->project) {
        key.project=project;
        key.pending=project->pending;
        key.limited=project->limited;
      }
    }
    // An edited document keeps its last outline until the new one is ready.
    if (m_sidebar==kSideOutline && t && t->symbolVersion!=Page::kNoOutline) {
      key.outlined=t;
      for (const auto& symbol : t->symbols) key.symbols.push_back(symbol.first);
    }
    if (m_sidebar==kSideSearch) {
      key.folder=m_folder;
      key.plan=m_session->reviewPlan;
    }
    return key;
  }

  void Editor::syncSidebar() {
    if (!m_side) return;
    const auto s=m_window->uiScale();
    const auto t=m_session->active();
    auto key=sideKey();
    const bool first=!m_sideKey, moved=first || m_sideKey->view!=key.view;
    if (first || (key.view==kSideSearch)!=(m_sideKey->view==kSideSearch)) {
      if (m_sideSearch) drop(m_sideSearch);
      m_sideSearch=m_side->insertChildAt(0,sideSearch());
    }
    if (moved) {
      std::unique_ptr<Node> head;
      m_folderButton=nullptr;
      if (key.view==kSideSearch) {
        auto controls=ui::column({.align=FlexAlign::Stretch,.gap=Style::spaceXs*s});
        controls->addChild(ui::input({.value=m_substitute,.placeholder=i18n::tr("editor.find.replace-with"),
          .onChange=[this](const std::string& query){m_substitute=query;},
          .onSubmit=[this](const std::string&){remember();m_session->review(m_filter,m_substitute,m_folder);}}));
        controls->addChild(ui::segmented({.options=std::vector<ui::SegmentedOption>{{i18n::tr("editor.review.open-files")},
              {i18n::tr("editor.review.in-folder")}},
          .selectedIndex=m_folder ? 1U : 0U, .fontSize=Tokens::typeFootnote.size, .scale=s, .compact=true,
          .onChange=[this](std::size_t i){remember();m_folder=i==1;m_session->reviewPlan.reset();redraw();}}));
        auto folder=actionButton(i18n::tr("editor.sidebar.choose-folder"),"folder-open","file.project");
        m_folderButton=static_cast<Button*>(folder.get());
        controls->addChild(std::move(folder));
        head=std::move(controls);
      }
      fill(*m_sideHead,std::move(head));
      m_sideScroll->setScrollOffset(0);
    }
    if (m_folderButton) {
      m_folderButton->setText(key.project ? key.project->root.filename().string() : i18n::tr("editor.sidebar.choose-folder"));
      m_folderButton->setVisible(m_folder);
    }
    if (first || key!=*m_sideKey) {
      m_sideRowList=nullptr;
      m_sideRows.clear();
      m_sideSelected=nullptr;
      fill(*m_sideSlot,sideList());
      m_sideKey=std::move(key);
    }
    StatusRow* selected=nullptr;
    for (const auto& [row,tab,path] : m_sideRows) {
      const bool active=t && (tab ? tab==t : path==t->path);
      if (active) selected=row;
      if (tab) {
        row->setData({.symbol=!tab->conflictPath.empty() ? "alert-circle" : tab->language=="Markdown" ? "markdown" :
            (tab->language=="Plain text" || tab->language=="Log") ? "file-text" : "file-code",
            .symbolDanger=tab->failed || !tab->conflictPath.empty(), .name=tab->title(),
            .status=tab->status(m_settings.autosave), .selected=active});
      } else if (active!=(row==m_sideSelected)) {
        row->setData({.symbol="file-text",.name=path.lexically_relative(m_session->project->root).string(),.selected=active});
      }
    }
    if (m_sideRowList && selected!=m_sideSelected) m_sideRowList->setSelected(selected,m_sideSelected!=nullptr);
    m_sideSelected=selected;
  }

  std::unique_ptr<Node> Editor::sideList() {
    const auto s = m_window->uiScale();
    const auto gap = Style::spaceSm*s;
    const auto width = m_sideWidth;
    auto rows = ui::column({.align=FlexAlign::Stretch,.gap=Style::spaceXs*s});
    if (m_sidebar == kSideOpen) {
      auto header=ui::row({.align=FlexAlign::Center,.gap=gap,.paddingH=gap});
      header->addChild(ui::label({.text=i18n::tr("editor.sidebar.documents"),.fontSize=Tokens::typeFootnote.size*s,
                                  .color=colorSpecFromRole(ColorRole::Label2), .flexGrow=1.0F}));
      if (!m_wait) header->addChild(actionButton("","plus","file.new"));
      rows->addChild(std::move(header));
      auto list = std::make_unique<SelectionList>(s);
      for (const auto& tab : m_session->tabs()) {
        auto row = listRow(s, {.name=tab->title(), .status=tab->status(m_settings.autosave)},
            [this,tab]{ remember(); m_session->focus(tab); focusText(); });
        row->setActions({{.glyph="x", .tooltip=i18n::tr("editor.commands.close"),
                          .onClick=[this,tab]{ remember(); m_session->requestClose(tab); }}});
        m_sideRows.push_back({row.get(),tab,{}});
        list->addChild(std::move(row));
      }
      m_sideRowList=list.get();
      rows->addChild(std::move(list));
    } else if (m_sidebar == kSideFolder) {
      rows->addChild(actionButton(i18n::tr("editor.sidebar.choose-folder"),"folder-open","file.project"));
      if (auto project=m_session->project) {
        const auto root=project->root;
        auto list = std::make_unique<SelectionList>(s);
        if (project->limited) rows->addChild(ui::label({.text=i18n::tr("editor.sidebar.partial"),.maxWidth=width}));
        else if (project->pending) rows->addChild(ui::label({.text=i18n::tr("editor.sidebar.reading"),.maxWidth=width}));
        else list->addChild(listRow(s,{.symbol="folder",.name=root.filename().string()},
                                    [this,root]{ remember(); m_session->chooseProject(root); }));
        for (const auto& path : project->files) {
          auto row=listRow(s,{.symbol="file-text",.name=path.lexically_relative(root).string()},
                           [this,path,root]{ remember(); m_session->open(path,0,{},root); focusText(); });
          m_sideRows.push_back({row.get(),{},path});
          list->addChild(std::move(row));
        }
        m_sideRowList=list.get();
        rows->addChild(std::move(list));
      }
    } else if (m_sidebar == kSideOutline) {
      if (const auto t=m_session->active(); t && t->symbolVersion!=Page::kNoOutline) {
        auto list = std::make_unique<SelectionList>(s);
        for (std::size_t i=0;i<t->symbols.size();++i)
          list->addChild(listRow(s,{.symbol="hash",.name=t->symbols[i].first},[this,t,i]{
            remember();
            if (i<t->symbols.size()) m_session->gotoSymbol(t,t->symbolVersion,t->symbols[i].second);
            focusText();
          }));
        rows->addChild(std::move(list));
      }
    } else {
      const auto plan=m_session->reviewPlan;
      const auto project=m_session->project;
      if (m_folder && (!project || project->pending || project->limited)) {
        if (project) rows->addChild(ui::label({.text=i18n::tr(project->pending ? "editor.sidebar.reading" : "editor.review.smaller-folder"),.maxWidth=width}));
      } else {
        rows->addChild(item(i18n::tr("editor.review.start"),s,[this]{
          remember();
          m_session->review(m_filter,m_substitute,m_folder);
        }));
      }
      if (plan && !plan->pending && !plan->overLimit) {
        rows->addChild(ui::label({.text=i18n::tr("editor.review.found","count",plan->count,"files",plan->files.size()),
          .maxWidth=width}));
        if (plan->skipped) rows->addChild(ui::label({.text=i18n::tr("editor.review.skipped","count",plan->skipped),
          .maxWidth=width}));
        if (plan->count) {
          rows->addChild(ui::label({.text=i18n::tr("editor.review.change","query",plan->query,"replacement",plan->replacement),
            .maxWidth=width,.maxLines=2}));
          rows->addChild(item(i18n::tr("editor.review.apply"),s,[this,plan]{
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
            .fontSize=Tokens::typeFootnote.size*s,.maxWidth=width,.maxLines=1}));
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
              focusText();
            }));
          }
        }
        rows->addChild(std::move(matches));
      } else if (plan) rows->addChild(ui::label({.text=i18n::tr(plan->pending ? "editor.review.searching" : "editor.review.too-many"),
                                                .maxWidth=width}));
    }
    return rows;
  }

  std::vector<Editor::Choice> Editor::choices() {
    std::vector<Choice> result;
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
        result.emplace_back(i18n::tr("editor.quick.line","line",line+1,"count",text.lines(),"text",preview),[this]{ jump(); });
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
      if (!m_wait) add(i18n::tr("editor.quick.open-file"),[this]{ choose(false); });
    }
    return result;
  }

  std::unique_ptr<Node> Editor::quick() {
    const auto s = m_window->uiScale();
    auto box = ui::column({.align=FlexAlign::Stretch, .gap=Style::spaceXs*s, .padding=Style::spaceSm*s,
        .fill=colorSpecFromRole(ColorRole::SolidRegular), .radius=Style::scaledRadiusLg(s)});
    box->addChild(ui::input({.out=&m_prompt,.value=m_query,
       .placeholder=i18n::tr(m_panel==Panel::Keys ? "editor.commands.shortcuts" : m_panel==Panel::Commands ? "editor.quick.command"
                                                                                                          : "editor.quick.placeholder"),
       .onChange=[this](const std::string& q){ m_query=q; scheduleSync(); },
       .onSubmit=[this](const std::string&){ auto results=choices(); if (!results.empty()) results.front().second(); }}));
    auto list=ui::column({.out=&m_choiceList,.align=FlexAlign::Stretch,.gap=m_panel==Panel::Keys ? 0.0F : Style::spaceXs*s});
    if (m_panel==Panel::Keys) {
      auto scroll=ui::scrollView({.out=&m_choiceScroll});
      scroll->content()->setAlign(FlexAlign::Stretch);
      scroll->content()->addChild(std::move(list));
      box->addChild(std::move(scroll));
    } else box->addChild(std::move(list));
    return box;
  }

  void Editor::fillChoices() {
    const auto s = m_window->uiScale();
    m_choices=choices();
    for (std::size_t i=0;i<m_choices.size();++i) {
      if (i<m_choiceButtons.size()) {
        m_choiceButtons[i]->setText(m_choices[i].first);
        continue;
      }
      auto button=item(m_choices[i].first,s,[this,i]{
        if (i>=m_choices.size()) return;
        const auto run=m_choices[i].second;
        run();
      });
      m_choiceButtons.push_back(button.get());
      m_choiceList->addChild(std::move(button));
    }
    while (m_choiceButtons.size()>m_choices.size()) {
      drop(m_choiceButtons.back());
      m_choiceButtons.pop_back();
    }
    m_choiceList->setVisible(!m_choices.empty());
    if (m_choiceScroll) {
      const float height=Style::controlHeight*s*static_cast<float>(std::min<std::size_t>(6,m_choices.size()));
      if (m_choiceScroll->height()!=height) m_choiceScroll->setSize(m_choiceScroll->width(),height);
      m_choiceScroll->setVisible(!m_choices.empty());
    }
  }

  std::unique_ptr<Node> Editor::search() {
    const auto s = m_window->uiScale();
    const auto gap = Style::spaceXs*s;
    auto box = ui::column({.out=&m_findBox, .align=FlexAlign::Stretch, .gap=gap, .padding=gap,
        .fill=colorSpecFromRole(ColorRole::Fill3), .radius=Style::scaledRadiusLg(s), .width=findWidth()});
    auto row = ui::row({.align=FlexAlign::Center,.gap=gap});
    row->addChild(ui::input({.out=&m_prompt, .value=m_query, .placeholder=i18n::tr("editor.commands.find"), .frameVisible=false,
        .flexGrow=1.0F, .onChange=[this](const std::string& q){ m_query=q; },
        .onSubmit=[this](const std::string&){ find(false); }}));
    const auto toggle = [&](std::string text, std::string title, bool& setting) {
      auto button=ui::button({.text=std::move(text), .fontSize=Tokens::typeFootnote.size*s,
          .selected=setting, .variant=ButtonVariant::Ghost, .tooltip=std::move(title), .paddingH=gap});
      button->setOnClick([this,&setting,source=button.get()]{
        setting=!setting;
        source->setSelected(setting);
        focusText();
      });
      row->addChild(std::move(button));
    };
    toggle("Aa",i18n::tr("editor.find.match-case"),m_case);
    toggle("ab",i18n::tr("editor.find.whole-word"),m_word);
    toggle(".*",i18n::tr("editor.find.regex"),m_regex);
    row->addChild(ui::button({.glyph="chevron-up",.variant=ButtonVariant::Ghost,.tooltip=i18n::tr("editor.find.previous"),
                             .onClick=[this]{ find(true); }}));
    row->addChild(ui::button({.glyph="chevron-down",.variant=ButtonVariant::Ghost,.tooltip=i18n::tr("editor.find.next"),
                             .onClick=[this]{ find(false); }}));
    row->addChild(actionButton("","x","view.dismiss"));
    box->addChild(std::move(row));
    auto second = ui::row({.align=FlexAlign::Center,.gap=gap,.visible=false});
    second->addChild(ui::input({.value=m_replacement, .placeholder=i18n::tr("editor.find.replace-with"), .frameVisible=false,
         .flexGrow=1.0F, .onChange=[this](const std::string& v){ m_replacement=v; },
         .onSubmit=[this](const std::string&){ find(false,true); }}));
    second->addChild(ui::button({.text=i18n::tr("editor.commands.replace"), .variant=ButtonVariant::Ghost,
                                 .onClick=[this]{ find(false,true); }}));
    second->addChild(ui::button({.text=i18n::tr("editor.find.replace-all"), .variant=ButtonVariant::Secondary,
                                 .onClick=[this]{ find(false,true,true); }}));
    m_replaceRow=second.get();
    box->addChild(std::move(second));
    return box;
  }

  float Editor::findWidth() const {
    const auto s = m_window->uiScale();
    return std::min(std::max(0.0F,m_width-2*Style::spaceSm*s),Tokens::componentSidebarWidth*2*s);
  }

  void Editor::metadata(std::size_t slot, float x, float y) {
    auto t = m_session->active();
    if (!t) return;
    remember();
    if (slot==0) { commands().run("go.line"); return; }
    std::vector<std::string> names;
    std::size_t interfaceMarkdown=0;
    for (const auto& language : languages()) {
      names.emplace_back(language.name);
      if (language.name=="Markdown") {
        interfaceMarkdown=names.size();
        names.push_back(i18n::tr("editor.properties.markdown-interface-font"));
      }
    }
    constexpr std::array<int,3> kWidths{2,4,8};
    std::vector<std::string> indents;
    for (const int width : kWidths) indents.push_back(i18n::tr("editor.properties.spaces","count",width));
    indents.push_back(i18n::tr("editor.properties.tabs"));
    const std::vector<std::vector<std::string>> lists{
      {}, std::move(names), std::move(indents),
      {"UTF-8","UTF-8 with BOM","UTF-16 LE","UTF-16 BE"}, {"LF","CRLF","CR"}};
    const auto labels=lists.at(slot);
    std::vector<ContextMenuControlEntry> items;
    for (const auto& title : labels)
      items.push_back({.id=static_cast<int>(items.size()+1),.label=title,.enabled=slot<3 || !t->readOnly});
    m_window->openContextMenu(std::move(items),x,y,[this,t,labels,slot,interfaceMarkdown,kWidths](std::int32_t selected){
      if (selected<=0 || static_cast<std::size_t>(selected)>labels.size() || m_session->active()!=t) return;
      const auto index=static_cast<std::size_t>(selected-1);
      const auto& pick=labels[index];
      if (slot==1) {
        const bool interfaceFont=index==interfaceMarkdown;
        if (interfaceFont || pick=="Markdown") t->proseFont=interfaceFont;
        else t->proseFont.reset();
        m_session->setLanguage(t,interfaceFont ? "Markdown" : pick);
      }
      if (slot==2)
        m_session->pickIndent(t,index==kWidths.size() ? IndentRule{IndentStyle::Tabs,t->indent.width}
                                                      : IndentRule{IndentStyle::Spaces,kWidths[index]});
      if (slot==3) {
        const auto encoding=selected==3 ? Encoding::Utf16LE : selected==4 ? Encoding::Utf16BE : Encoding::Utf8;
        const bool mark=selected!=1;
        if (t->encoding!=encoding || t->bom!=mark) {
          t->encoding=encoding;
          t->bom=mark;
          m_session->edit(t);
        }
      }
      if (slot==4 && t->ending=="Mixed") t->notice=i18n::tr("editor.notice.mixed-endings");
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
      group.rows.push_back({.label=i18n::tr("editor.view.text-size"),.control=Inspector::stepper(now.size,SettingsLimits::kFontSizeMin,
          SettingsLimits::kFontSizeMax," px",[this](int v) {
            change([v](EditorSettings& x) { x.size=v; });
            DeferredCall::callLaterIfAlive(m_session,[this]{ if (m_window) m_window->refreshPopover(); });
          })});
      group.rows.push_back({.label=i18n::tr("editor.view.wrap"),
          .control=toggle(now.wrap,[](EditorSettings& x,bool on) { x.wrap=on; })});
      group.rows.push_back({.label=i18n::tr("editor.view.line-numbers"),
          .control=toggle(now.lineNumbers,[](EditorSettings& x,bool on) { x.lineNumbers=on; })});
      group.rows.push_back({.label=i18n::tr("editor.view.whitespace"),.control=toggle(now.whitespace!=ShowWhitespace::None,
          [](EditorSettings& x,bool on) { x.whitespace=on ? ShowWhitespace::All : ShowWhitespace::None; })});
      group.rows.push_back({.label=i18n::tr("editor.view.limit-width"),
          .control=toggle(now.limitWidth,[](EditorSettings& x,bool on) { x.limitWidth=on; })});
      const float inner=width-2*pad;
      auto box=ui::column({.align=FlexAlign::Stretch,.gap=gap*s,.padding=pad*s});
      box->addChild(Inspector::card(group,s,inner*s));
      box->addChild(ui::separator({.color=colorSpecFromRole(ColorRole::Separator)}));
      auto line=ui::row({.align=FlexAlign::Center,.gap=Tokens::spaceP12*s,.paddingH=Tokens::spaceP12*s,
                         .minHeight=Tokens::sizeRow*s,.width=inner*s});
      line->addChild(ui::label({.text=i18n::tr("editor.commands.preferences"),.fontSize=Tokens::typeBody.size*s,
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
    if (!m_primary || !m_window) return;
    if (!m_chip) {
      for (auto* input : {m_primary,m_second}) if (input) input->setBottomRightClearance(0,0);
      return;
    }
    auto* field=focusedField();
    if (!field->parent()) return;
    auto* surface=m_window->surface();
    ScaledRenderer renderer(loop().renderContext(),surface ? surface->renderTarget().contentScale() : 1.0F);
    m_chip->layout(renderer);
    const auto covered=placeChip();
    float left=0,top=0;
    Node::mapToScene(m_chip,0,0,left,top);
    Node::mapFromScene(field,left,top,left,top);
    const auto safe=Style::spaceSm*m_window->uiScale();
    field->setBottomRightClearance(covered+safe,field->height()-top+safe);
    if (m_second) (field==m_second ? m_primary : m_second)->setBottomRightClearance(0,0);
    refreshChip();
  }

  float Editor::placeChip() {
    // The chip follows the focused pane through sidebar and split transitions.
    const auto* pane=focusedField()->parent();
    const auto* card=m_chip->parent();
    const auto s=m_window->uiScale();
    float right=0,bottom=0;
    Node::mapToScene(pane,pane->width(),pane->height(),right,bottom);
    Node::mapFromScene(card,right,bottom,right,bottom);
    const auto inset=(m_compactChip ? Style::spaceSm : Style::spaceMd)*s;
    const auto trailing=(right<=card->width()/2 ? right+Style::spaceXs*s : card->width())-inset;
    const auto x=std::max(inset,trailing-m_chip->width());
    m_chip->setPosition(x,card->height()-inset-m_chip->height());
    return right-x;
  }

  PaneContent Editor::slideContent(float shown) {
    if (!m_column) return PaneContent::Leading;
    const bool rtl=Style::rtl();
    const auto room=shown-m_width;
    const auto lead=rtl ? room : 0.0F;
    const auto trail=rtl ? 0.0F : room;
    const auto inner=shown-2*Style::spaceSm*m_window->uiScale();
    m_column->showFrameSize(shown,m_height);
    m_quickSlot->setTranslation(lead,0.0F);
    m_findSlot->setTranslation(trail,0.0F);
    for (Flex* slot : {m_noticeSlot,m_barSlot}) {
      slot->showFrameSize(inner,slot->height());
      for (const auto& child : slot->children()) {
        auto& row=static_cast<Flex&>(*child);
        row.showFrameSize(inner,row.height());
        slideRow(row,lead,trail);
      }
    }
    m_area->showFrameSize(inner,m_area->height());
    if (!m_primary) {
      for (const auto& child : m_area->children()) child->setTranslation(room/2,0.0F);
      return PaneContent::Placed;
    }
    // Two panes share the room; each keeps its leading edge and is cut or uncovered at its end.
    const auto part=m_side2 ? room/2 : room;
    for (const bool second : {false,true}) {
      const auto& pane=m_panes[second ? 1 : 0];
      if (!pane.group) continue;
      pane.group->showFrameSize(paneWidth()+part,pane.group->height());
      pane.group->setTranslation(m_side2 && second!=rtl ? part : 0.0F,0.0F);
      for (const auto& child : pane.group->children()) child->setTranslation(rtl ? part : 0.0F,0.0F);
    }
    if (m_side2 && !m_panes[1].group) m_side2->setTranslation(part,0.0F);
    if (m_chip) placeChip();
    return PaneContent::Placed;
  }

  void Editor::syncChip(const Tab& t) {
    if (!t || listing() || t->original.bytes>kEditableBytes) {
      if (m_chip) drop(m_chip);
      m_chip=nullptr;
      m_position=m_textButton=nullptr;
      return;
    }
    const auto s=m_window->uiScale();
    const auto width=paneWidth();
    const bool compact=width<=Tokens::componentSidebarWidth*1.5F*s;
    const bool terse=width<(Tokens::componentSidebarWidth+2*Tokens::sizeControlM)*s;
    const auto place=position(t->buffer->text(),t->activeView(),terse);
    const auto language=terse && t->language=="Markdown" ? std::string("MD") :
                        terse && t->language=="Plain text" ? i18n::tr("editor.properties.text") : t->language;
    std::vector<std::string> labels{language,
        t->indent.style==IndentStyle::Tabs ? i18n::tr("editor.properties.tabs")
            : i18n::tr(terse ? "editor.properties.spaces-short" : "editor.properties.spaces","count",t->indent.width),
        t->encoding==Encoding::Utf16LE ? "UTF-16 LE" : t->encoding==Encoding::Utf16BE ? "UTF-16 BE" :
        t->bom ? "UTF-8 BOM" : "UTF-8",
        t->ending=="Mixed" ? i18n::tr("editor.properties.mixed") : t->ending,"Aa"};
    if (m_chip && compact==m_compactChip && terse==m_terseChip && labels==m_chipLabels) {
      m_position->setText(place);
      return;
    }
    if (m_chip) drop(m_chip);
    m_compactChip=compact;
    m_terseChip=terse;
    m_chipLabels=std::move(labels);
    std::vector<std::string> shown{place};
    shown.insert(shown.end(),m_chipLabels.begin(),m_chipLabels.end());
    m_chip=m_column->addChild(chip(shown));
    m_column->markLayoutDirty();
  }

  std::unique_ptr<Node> Editor::chip(const std::vector<std::string>& labels) {
    const auto s=m_window->uiScale();
    const auto pad=Style::spaceXs*s;
    const auto font=(m_compactChip ? Tokens::typeCaption.size : Tokens::typeFootnote.size)*s;
    const auto inner=(m_terseChip ? Style::spaceXs : m_compactChip ? Style::spaceMd/2 : Style::spaceSm)*s;
    // The in-scene chip needs opaque tint because there is no backdrop blur over text.
    auto row=ui::row({.align=FlexAlign::Center,.padding=pad,.fill=Style::windowGlassFill(1.0F),
        .radius=Tokens::radiusPill,.border=colorSpecFromRole(ColorRole::Stroke),.borderWidth=s/2,
        .height=Style::controlHeightSm*s+2*pad,.participatesInLayout=false});
    row->setElevation(&Tokens::elevationE3,s);
    row->setZIndex(1);
    constexpr const char* titles[]{"editor.properties.position","editor.properties.language","editor.properties.indentation",
                                   "editor.properties.encoding","editor.properties.line-ending","editor.properties.text-view"};
    constexpr std::size_t textSlot=5;
    for (std::size_t i=0;i<labels.size();++i) {
      if (i) row->addChild(ui::box({.fill=colorSpecFromRole(ColorRole::Separator),.width=s,.height=Style::spaceMd*s}));
      auto palette=Button::defaultPalette(ButtonVariant::Ghost);
      if (i!=0) palette.normal.label=colorSpecFromRole(ColorRole::Label2);
      auto button=ui::button({.out=i==0 ? &m_position : nullptr,.text=labels[i],.fontSize=font,
          .controlHeight=Style::controlHeightSm*s,.variant=ButtonVariant::Ghost,.customPalette=palette,.tooltip=i18n::tr(titles[i]),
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

  float Editor::paneWidth() const {
    const auto gap=Style::spaceSm*m_window->uiScale();
    const auto inner=std::max(0.0F,m_width-2*gap);
    return m_side2 ? (inner-gap)/2 : inner;
  }

  void Editor::showView(bool second) {
    auto& pane=m_panes[second ? 1 : 0];
    if (!pane.field || !m_built) return;
    const bool preview=m_linePreview && second==m_secondary;
    pane.view=preview ? Selection{*m_linePreview,*m_linePreview} : second ? m_built->other : m_built->view;
    pane.viewport=preview ? std::nullopt : second ? m_built->otherViewport : m_built->viewport;
    pane.field->reveal(pane.view,pane.viewport);
  }

  void Editor::number(bool second) {
    const auto& pane=m_panes[second ? 1 : 0];
    if (!pane.field || !pane.number || !m_built) return;
    auto* surface=m_window->surface();
    ScaledRenderer renderer(loop().renderContext(),surface ? surface->renderTarget().contentScale() : 1.0F);
    pane.number(*pane.field,*m_built->buffer,renderer);
  }

  void Editor::stylePanes() {
    const auto& t=*m_built;
    m_style=textStyle(m_settings,m_scheme,t,m_window->uiScale());
    auto* surface=m_window->surface();
    ScaledRenderer measure(loop().renderContext(),surface ? surface->renderTarget().contentScale() : 1.0F);
    m_advance=characterAdvance(*m_style,measure);
    for (auto* field : {m_primary,m_second,m_disk}) {
      if (!field) continue;
      styleField(*field,*m_style,m_settings,t,[this]{
        if (!m_window) return;
        for (auto* shown : {m_primary,m_second,m_disk}) if (shown) shown->refreshMarkup();
        m_window->invalidate();
      });
    }
    for (auto& pane : m_panes) {
      if (pane.gutter) drop(pane.gutter);
      pane.gutter=nullptr;
      pane.number={};
    }
  }

  void Editor::fitPanes() {
    if (!m_primary || !m_style) return;
    const auto width=paneWidth();
    const auto gutterWidth=m_settings.lineNumbers ? std::min(width/5,Tokens::sizeControlM*m_window->uiScale()) : 0.0F;
    const auto layout=fieldLayout(*m_style,m_settings,m_advance,width,gutterWidth);
    for (auto& pane : m_panes) {
      if (!pane.field) continue;
      pane.group->setSize(width,0.0F);
      pane.spacer->setSize(layout.spacer,0.0F);
      pane.field->setSize(width-layout.spacer,m_height);
      pane.field->setHorizontalPadding(layout.padding);
      const bool spaced=layout.spacer>0.0F;
      if (!pane.gutter || gutterWidth!=pane.gutterWidth || spaced!=pane.spaced || m_height>pane.gutterHeight) {
        pane.gutterHeight=pane.gutter ? m_height*kGutterRoom : m_height;
        pane.gutterWidth=gutterWidth;
        pane.spaced=spaced;
        if (pane.gutter) drop(pane.gutter);
        auto numbers=fieldChrome(*m_style,m_settings,layout,m_advance,gutterWidth,pane.gutterHeight);
        numbers.node->setParticipatesInLayout(false);
        numbers.node->setSize(gutterWidth,pane.gutterHeight);
        pane.gutter=pane.group->addChild(std::move(numbers.node));
        pane.number=std::move(numbers.update);
        m_renumber=true; // the field reports no new viewport when only its numbers changed
      }
      pane.gutter->setPosition(layout.gutterX,0.0F);
    }
    if (m_disk) {
      m_disk->setSize(width,m_height);
      m_disk->setHorizontalPadding(Style::spaceMd*m_style->scale);
    }
    if (m_previewScroll) m_previewScroll->setSize(width,0.0F);
    m_area->markLayoutDirty();
  }

  std::unique_ptr<Node> Editor::pane(Tab t, bool secondary) {
    auto field=std::make_unique<desk::text::DocumentInput>(t->buffer,Selection{},t->readOnly);
    auto* input=field.get();
    if (secondary) m_second=input;
    else m_primary=input;
    auto group=ui::row({.align=FlexAlign::Stretch,.clipChildren=true,.flexGrow=1.0F});
    field->setFlexGrow(1.0F);
    m_panes[secondary ? 1 : 0]={.field=input,.group=group.get()};
    showView(secondary);
    field->onViewport([this,t,input,secondary] {
      rememberPane(t,input,secondary);
      const auto& text=t->buffer->text();
      number(secondary);
      const auto view=input->selection();
      if (m_position && m_built==t && secondary==m_secondary && !input->composing() && text.boundary(view.caret))
        m_position->setText(position(text,view,m_terseChip));
      if (m_built==t && secondary==m_secondary) refreshChip();
    });
    m_panes[secondary ? 1 : 0].spacer=group->addChild(ui::node({}));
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
      if (secondary ? m_primary : m_second) {
        t->rebasePeer();
        showView(!secondary);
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
        showPreview();
        m_window->invalidate();
      });
    });
    group->addChild(std::move(field));
    return group;
  }

  void Editor::showPreview() {
    m_previewRevision=m_built->buffer->revision();
    m_preview->setMarkdown(previewSource(m_built->buffer->text()),m_window->uiScale());
  }

  void Editor::forgetContent() {
    m_previewDelay.stop();
    m_column=m_quickSlot=m_noticeSlot=m_barSlot=m_findSlot=m_area=m_findBox=m_choiceList=nullptr;
    m_replaceRow=m_side2=m_chip=nullptr;
    m_choiceScroll=m_previewScroll=nullptr;
    m_choiceButtons.clear();
    m_choices.clear();
    m_prompt=nullptr;
    m_primary=m_second=m_disk=nullptr;
    m_panes={};
    m_textButton=m_position=nullptr;
    m_preview=nullptr;
    m_shownPanel=Panel::None;
    m_noticeKey={};
    m_barKey={};
    m_emptyKey.reset();
    m_shownBuffer.reset();
    m_shownDisk.reset();
    m_shownPage.reset();
    m_shownSplit=m_shownPreview=false;
    m_look.reset();
    m_style.reset();
    m_dropped.clear();
  }

  void Editor::forgetSidebar() {
    m_side=m_sideHead=m_sideSlot=nullptr;
    m_sideSearch=nullptr;
    m_sideScroll=nullptr;
    m_sideRowList=nullptr;
    m_folderButton=nullptr;
    m_sideRows.clear();
    m_sideSelected=nullptr;
    m_sideKey.reset();
  }

  std::unique_ptr<Node> Editor::content(float width, float height) {
    forgetContent();
    m_width=width;
    m_height=height;
    const auto gap=Style::spaceSm*m_window->uiScale();
    auto col=ui::column({.out=&m_column,.align=FlexAlign::Stretch,.gap=gap,.padding=gap,.clipChildren=true,.width=width,.height=height});
    for (Flex** slot : {&m_quickSlot,&m_noticeSlot,&m_barSlot})
      col->addChild(ui::column({.out=slot,.align=FlexAlign::Stretch,.visible=false}));
    col->addChild(ui::row({.out=&m_findSlot,.align=FlexAlign::Center,.justify=FlexJustify::End,.visible=false}));
    col->addChild(ui::row({.out=&m_area,.align=FlexAlign::Stretch,.gap=gap,.clipChildren=true,.flexGrow=1.0F}));
    m_focus=true;
    syncContent();
    return col;
  }

  void Editor::drop(Node* part) {
    m_dropped.push_back(part->parent()->removeChild(part));
  }

  void Editor::fill(Flex& slot, std::unique_ptr<Node> part) {
    while (!slot.children().empty()) drop(slot.children().back().get());
    slot.setVisible(part!=nullptr);
    if (part) slot.addChild(std::move(part));
  }

  void Editor::freeDropped() {
    if (m_dropped.empty()) return;
    m_window->input().forgetDetached(); // while the dropped areas still live
    m_dropped.clear();
    m_hoverStale=true;
  }

  void Editor::sync() {
    syncContent();
    if (m_findTool) m_findTool->setEnabled(m_built!=nullptr);
    syncSidebar();
    freeDropped();
    if (m_window->input().focusedArea()==nullptr) m_focus=true;
    if (m_focus) m_column->markLayoutDirty(); // the layout callback sets the focus
  }

  void Editor::syncContent() {
    const auto t=m_session->active();
    if (std::exchange(m_built,t)!=t) m_chipDelay.stop();
    m_secondary=t && t->split && t->secondary;
    m_linePreview=lineTarget(t);
    const auto panel=t || listing() ? m_panel : Panel::None;
    if (std::exchange(m_shownPanel,panel)!=panel) {
      const bool find=panel==Panel::Find || panel==Panel::Replace;
      if (m_choiceList) {
        fill(*m_quickSlot,nullptr);
        m_choiceList=nullptr;
        m_choiceScroll=nullptr;
        m_choiceButtons.clear();
        m_prompt=nullptr;
      }
      if (m_findBox && !find) {
        fill(*m_findSlot,nullptr);
        m_findBox=nullptr;
        m_replaceRow=nullptr;
        m_prompt=nullptr;
      }
      if (listing()) fill(*m_quickSlot,quick());
      if (find && !m_findBox) fill(*m_findSlot,search());
      if (m_replaceRow) m_replaceRow->setVisible(panel==Panel::Replace);
      m_focus=true;
    }
    if (!std::exchange(m_queryShown,true) && m_prompt && m_prompt->value()!=m_query) m_prompt->setValue(m_query);
    if (m_choiceList) fillChoices();
    syncNotice(t);
    syncBar(t);
    syncArea(t);
    syncChip(t);
  }

  void Editor::syncNotice(const Tab& t) {
    NoticeKey key;
    if (const auto& text=!t || !m_session->warning.empty() ? m_session->warning : t->notice; t && !text.empty())
      key={t,text,t->failed || !t->conflictPath.empty(),!t->conflictPath.empty(),t->external.has_value(),t->comparison!=nullptr};
    if (key==m_noticeKey) return;
    m_noticeKey=key;
    if (key.text.empty()) {
      fill(*m_noticeSlot,nullptr);
      return;
    }
    const auto s=m_window->uiScale();
    const auto gap=Style::spaceSm*s;
    auto band=ui::row({.align=FlexAlign::Center,.gap=gap,.paddingH=gap,.fill=colorSpecFromRole(ColorRole::Fill3),
                       .radius=Style::scaledRadiusMd(s)});
    band->addChild(ui::label({.text=key.text,.maxLines=2,.flexGrow=1.0F}));
    if (key.saveAs) band->addChild(actionButton(i18n::tr("editor.commands.save-as"),"","file.save-as"));
    if (key.conflict) {
      if (!key.external) band->addChild(item(i18n::tr("editor.conflict.recreate"),s,[this,t]{
        remember();
        m_session->write(t,t->conflictPath,std::nullopt);
      }));
      else if (!key.compared) band->addChild(item(i18n::tr("editor.conflict.compare"),s,[this,t]{remember();m_session->compare(t);}));
      else band->addChild(item(i18n::tr("editor.conflict.replace"),s,[this,t]{remember();conflict(t,t->conflictPath,t->external);}));
    }
    band->addChild(ui::button({.glyph="x",.variant=ButtonVariant::Ghost,.tooltip=i18n::tr("editor.commands.dismiss"),
       .onClick=[this,t]{ remember(); t->notice.clear(); t->comparison.reset(); m_session->warning.clear(); redraw(); }}));
    fill(*m_noticeSlot,std::move(band));
  }

  void Editor::syncArea(const Tab& t) {
    if (!t) {
      m_primary=m_second=m_disk=nullptr;
      m_side2=nullptr;
      m_preview=nullptr;
      m_previewScroll=nullptr;
      m_panes={};
      m_shownBuffer.reset();
      m_previewDelay.stop();
      auto key=state().get("/recent",std::vector<std::string>{});
      key.push_back(m_session->warning);
      key.emplace_back(m_session->loading() ? "loading" : "");
      if (!m_emptyKey || *m_emptyKey!=key) {
        fill(*m_area,empty());
        m_emptyKey=std::move(key);
      }
      m_area->children().front()->setVisible(m_shownPanel==Panel::None);
      return;
    }
    const bool fresh=!m_primary || m_shownBuffer!=t->buffer || m_shownPage!=t;
    if (fresh) {
      m_emptyKey.reset();
      m_panes={};
      m_primary=nullptr;
      fill(*m_area,pane(t,false));
      m_side2=nullptr;
      m_shownBuffer=t->buffer;
      m_shownPage=t;
    }
    if (fresh || m_shownDisk!=t->comparison || m_shownSplit!=t->split || m_shownPreview!=t->preview) {
      if (m_side2) drop(m_side2);
      m_side2=nullptr;
      m_second=m_disk=nullptr;
      m_panes[1]={};
      m_preview=nullptr;
      m_previewScroll=nullptr;
      m_previewDelay.stop();
      m_shownDisk=t->comparison;
      m_shownSplit=t->split;
      m_shownPreview=t->preview;
      if (t->comparison) {
        auto disk=std::make_unique<desk::text::DocumentInput>(t->comparison,t->view,true);
        disk->setFlexGrow(1.0F);
        m_disk=disk.get();
        m_side2=m_area->addChild(std::move(disk));
      } else if (t->split) m_side2=m_area->addChild(pane(t,true));
      else if (t->preview) {
        auto scroll=ui::scrollView({.out=&m_previewScroll,.flexGrow=1.0F});
        auto markdown=std::make_unique<MarkdownView>();
        m_preview=markdown.get();
        showPreview();
        scroll->content()->addChild(std::move(markdown));
        m_side2=m_area->addChild(std::move(scroll));
      }
      m_look.reset();
      m_focus=true;
    }
    if (const Look look{t->language,t->proseFont,t->indent,m_settings}; !m_look || *m_look!=look) {
      m_look=look;
      stylePanes();
      fitPanes();
    }
    for (const bool second : {false,true}) {
      const auto& pane=m_panes[second ? 1 : 0];
      if (!pane.field) continue;
      const bool line=m_linePreview && second==m_secondary;
      const Selection view=line ? Selection{*m_linePreview,*m_linePreview} : second ? t->other : t->view;
      const auto viewport=line ? std::nullopt : second ? t->otherViewport : t->viewport;
      pane.field->setReadOnly(t->readOnly || line);
      if (pane.view!=view || pane.viewport!=viewport) {
        if (second==m_secondary) m_focus=true;
        showView(second);
      } else if (!pane.field->current()) showView(second);
    }
    if (m_preview && !m_previewDelay.active() && m_previewRevision!=t->buffer->revision()) showPreview();
  }

  void Editor::resizeContent(float width, float height) {
    if (!m_column) return;
    m_width=width;
    m_height=height;
    m_column->setSize(width,height);
    if (m_findBox) m_findBox->setSize(findWidth(),0.0F);
    fitPanes();
    syncChip(m_built);
    freeDropped();
  }

  void Editor::syncBar(const Tab& t) {
    BarKey key;
    if (t && t->original.bytes>kEditableBytes) key={t,t->chunk,(t->original.bytes-1)/kChunkBytes+1};
    else if (t && t->readOnly) key={t};
    if (key==m_barKey) return;
    m_barKey=key;
    const auto s=m_window->uiScale();
    const auto gap=Style::spaceSm*s;
    if (!key.page) {
      fill(*m_barSlot,nullptr);
      return;
    }
    if (const auto count=key.chunks) {
      auto bar=ui::row({.align=FlexAlign::Center,.gap=gap});
      bar->addChild(ui::label({.text=i18n::tr("editor.chunk.position","chunk",t->chunk+1,"count",count),.flexGrow=1.0F}));
      bar->addChild(ui::input({.placeholder=i18n::tr("editor.chunk.offset"),.fontSize=Tokens::typeFootnote.size*s,
        .width=Tokens::componentSidebarWidth*s/2,.onSubmit=[this,t](const std::string& query) {
          std::uintmax_t offset=0;
          const auto end=query.data()+query.size();
          const auto result=std::from_chars(query.data(),end,offset);
          if (result.ec!=std::errc{} || result.ptr!=end || offset>=t->original.bytes) {
            t->notice=i18n::tr("editor.chunk.outside");
            redraw();
            return;
          }
          m_session->open(t->path,offset/kChunkBytes,t,{},offset);
        }}));
      bar->addChild(ui::button({.text=i18n::tr("editor.chunk.previous"),.enabled=t->chunk>0,
          .onClick=[this,t]{ if(t->chunk) m_session->open(t->path,t->chunk-1,t); }}));
      bar->addChild(ui::button({.text=i18n::tr("editor.chunk.next"),.enabled=t->chunk+1<count,
          .onClick=[this,t]{m_session->open(t->path,t->chunk+1,t);}}));
      fill(*m_barSlot,std::move(bar));
    } else {
      auto bar=ui::row({.align=FlexAlign::Center,.gap=gap});
      bar->addChild(ui::label({.text=i18n::tr("editor.read-only.notice"),.flexGrow=1.0F}));
      bar->addChild(actionButton(i18n::tr("editor.read-only.save-copy"),"","file.save-as"));
      fill(*m_barSlot,std::move(bar));
    }
  }
}
