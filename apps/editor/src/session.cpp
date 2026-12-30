#include "session.h"
#include "languages.h"
#include "save_transform.h"

#include <cmath>
#include <cstdio>
#include <glib.h>
#include "core/blocking_pool.h"
#include "i18n/i18n.h"
#include "notes/merge.h"

#include "protocols/async_file_writer.h"

namespace editor {
  namespace {
    std::string language(const Path& path, std::string_view head) { return std::string(detectLanguage(path, head)); }

    Done both(Done first,Done second) {
      if (!first) return second;
      if (!second) return first;
      return [first=std::move(first),second=std::move(second)](bool saved) { first(saved); second(saved); };
    }

    using Tab=Session::Tab;
    using Json=nlohmann::json;
    using Viewport=desk::text::Viewport;
    // The first megabyte of `text`; on a worker.
    std::optional<Page::Symbols> outline(Session::Outliner outliner,const std::string& language,const Snapshot& text) {
      if (!outliner) return Page::Symbols{};
      constexpr std::size_t maxBytes=1'000'000;
      auto count=std::min(text.size(),maxBytes);
      while (!text.boundary(count)) --count;
      return outliner(language,text.read(0,count));
    }

    // On the file-op thread, which also writes drafts and saves: no parsing here; queueOutline outlines the tab once
    // it is in the session.
    void indexDocument(const Tab& page, std::string raw) {
      page->buffer=std::make_shared<desk::text::Document>(std::move(raw));
      page->symbolVersion=Page::kNoOutline;
    }

    // Worker thread: the file-derived inputs of the indentation chain. `.editorconfig` is read only when it is on.
    void gatherIndent(Page& page,const Path& path) {
      constexpr std::size_t headBytes=64*1024;
      const auto text=page.buffer->text();
      auto count=std::min(text.size(),headBytes);
      while (!text.boundary(count)) --count;
      page.detected=detectIndent(text.read(0,count));
      page.editorconfig=path.empty() ? EditorConfig{} : editorConfigFor(path);
    }

    std::optional<IndentRule> indentPickOf(const Json& entry) {
      const auto it=entry.find("indentPick");
      if (it==entry.end() || !it->is_object()) return std::nullopt;
      const auto style=it->find("style");
      const auto width=it->find("width");
      if (style==it->end() || width==it->end() || !style->is_string() || !width->is_number_integer()) return std::nullopt;
      const auto name=style->get<std::string>();
      const auto columns=width->get<long long>();
      if ((name!="tabs" && name!="spaces") || columns<SettingsLimits::kIndentWidthMin ||
          columns>SettingsLimits::kIndentWidthMax) return std::nullopt;
      return IndentRule{name=="tabs" ? IndentStyle::Tabs : IndentStyle::Spaces,static_cast<int>(columns)};
    }

    bool projectPath(const Path& root,const Path& path) {
      if (!root.is_absolute() || root==root.root_path() || root!=root.lexically_normal() || path!=path.lexically_normal()) return false;
      const auto rel=path.lexically_relative(root);
      if (rel.empty() || rel.is_absolute()) return false;
      for (const auto& part : rel) if (part.string().starts_with('.')) return false;
      return true;
    }

    using Changes=std::vector<desk::text::Document::Replacement>;

    // Where a byte of the old text is after `changes`: with its own text, or as far into what replaced it as it was.
    std::size_t movedBy(const Changes& changes,std::size_t at) {
      std::size_t grown=0; // modulo arithmetic: the text may also shrink
      for (const auto& [range,text] : changes) {
        if (at<range.start()) break;
        if (at<range.end()) {
          auto into=std::min(at-range.start(),text.size());
          while (into && into<text.size() && (static_cast<unsigned char>(text[into])&0xc0U)==0x80U) --into;
          return range.start()+grown+into;
        }
        grown+=text.size()-(range.end()-range.start());
      }
      return at+grown;
    }

    bool resolved(const Path& path) {
      std::error_code ec;
      const auto target=std::filesystem::canonical(path,ec);
      return !ec && target==path;
    }

    bool projectFiles(Session::Project& result,const std::weak_ptr<Session::Project>& token) {
      constexpr std::size_t maxEntries=4096,maxFiles=512;
      const auto& root=result.root;
      if (!root.is_absolute() || root==root.root_path() || !resolved(root)) return false;
      std::size_t seen=0;
      std::vector<std::pair<Path,int>> pending{{root,0}};
      bool full=false;
      while (!pending.empty() && !full) {
        const auto [directory,depth]=std::move(pending.back());
        pending.pop_back();
        std::error_code ec;
        std::filesystem::directory_iterator it(directory,ec);
        if (ec) {
          // One unreadable subfolder must not hide the rest of the project.
          if (depth==0) return false;
          result.limited=true;
          continue;
        }
        for (; it!=std::filesystem::directory_iterator(); it.increment(ec)) {
          if (ec) break;
          if (token.expired()) return false;
          if (++seen>maxEntries) { result.limited=true; full=true; break; }
          const auto& path=it->path();
          std::error_code probe;
          if (it->is_symlink(probe) || !projectPath(root,path)) continue;
          if (it->is_directory(probe)) {
            if (depth>=8) result.limited=true;
            else pending.emplace_back(path,depth+1);
          } else if (it->is_regular_file(probe)) {
            if (result.files.size()==maxFiles) { result.limited=true; full=true; break; }
            result.files.push_back(path);
          }
        }
        if (ec) {
          if (depth==0) return false;
          result.limited=true;
        }
      }
      std::sort(result.files.begin(),result.files.end());
      return resolved(root);
    }

    Json position(Selection view,std::optional<Viewport> frame) {
      Json item={{"anchor",view.anchor},{"caret",view.caret}};
      if (frame && std::isfinite(frame->scroll) && frame->scroll>=0) {
        item["first"]=frame->first;
        item["scroll"]=frame->scroll;
      }
      return item;
    }

    void restorePosition(const Json& source,const Snapshot& buffer,Selection& view,
                         std::optional<Viewport>& frame) {
      const Selection selected{source.at("anchor").get<std::size_t>(),source.at("caret").get<std::size_t>()};
      if (!buffer.boundary(selected.anchor) || !buffer.boundary(selected.caret)) return;
      view=selected;
      if (source.contains("first") && source.contains("scroll")) {
        Viewport restored{source.at("first").get<std::size_t>(),source.at("scroll").get<float>()};
        if (buffer.boundary(restored.first) && restored.first<=selected.caret &&
            std::isfinite(restored.scroll) && restored.scroll>=0) frame=restored;
      }
    }
  }

  void Page::rebasePeer() {
    if (!split) return;
    auto& target=secondary ? view : other;
    target=buffer->rebase(target);
    auto& frame=secondary ? viewport : otherViewport;
    if (frame && frame->first) frame->first=buffer->rebase({frame->first,frame->first}).caret;
  }

  std::optional<WaitRequest> WaitRequest::parse(int argc,char* argv[]) {
    WaitRequest request;
    bool literal=false;
    for (int i=2;i<argc;++i) {
      const std::string_view arg(argv[i]);
      if (!literal && arg=="--") { literal=true; continue; }
      if (arg.empty() || (!literal && arg.starts_with('-')) || !g_utf8_validate(argv[i],-1,nullptr)) return {};
      std::error_code ec;
      const auto path=std::filesystem::absolute(argv[i],ec);
      if (ec || path.filename().empty() || path.filename()=="." || path.filename()=="..") return {};
      const auto parent=std::filesystem::canonical(path.parent_path(),ec);
      if (ec || !std::filesystem::is_directory(parent,ec)) return {};
      request.m_targets.try_emplace(parent/path.filename());
    }
    if (request.m_targets.empty()) return {};
    return request;
  }

  bool WaitRequest::complete(const Path& path,const Page* page) {
    auto& target=m_targets.at(path);
    if (!target.closed && page && page->explicitlySaved && !page->modified && !page->saving &&
        !page->failed && page->path==path && page->conflictPath.empty()) target.saved=page->original;
    target.closed=true;
    return std::ranges::all_of(m_targets,[](const auto& item) { return item.second.closed; });
  }

  int WaitRequest::status() const {
    for (const auto& [path,target]:m_targets) {
      if (!target.closed || !target.saved || version(path)!=*target.saved) return 1;
    }
    return m_targets.empty() ? 2 : 0;
  }

  void Session::startWait(WaitRequest& wait) {
    m_wait=&wait;
    for (const auto& item:wait.m_targets) open(item.first);
  }

  std::string conflictNotice(bool deleted) {
    return i18n::tr(deleted ? "editor.notice.deleted" : "editor.notice.changed");
  }

  std::string Page::attention(bool autosaving) const {
    if (!requested.empty()) {
      if (saving) return {};
      if (modified || !explicitlySaved || path!=requested) return i18n::tr("editor.status.save-to-accept");
    }
    if (failed) return i18n::tr("editor.status.draft-failed");
    if (readOnly) return i18n::tr("editor.status.read-only");
    if (paused(autosaving)) return i18n::tr("editor.status.paused");
    if (!conflictPath.empty()) return i18n::tr(external ? "editor.status.changed" : "editor.status.deleted");
    if (!modified) return {};
    if (autosave==Autosave::Failed) return i18n::tr("editor.status.not-saved");
    // Autosave writes a file's edits by itself; without it, or without a file, they wait for the user.
    return !autosaving || path.empty() ? i18n::tr("editor.status.unsaved-draft") : std::string();
  }

  std::string Page::title() const { return path.empty() ? i18n::tr("editor.untitled") : path.filename().string(); }

  bool Session::contains(const Tab& tab) const {
    return std::find(m_tabs.begin(), m_tabs.end(), tab) != m_tabs.end();
  }

  void Session::focus(Tab tab) {
    if (!contains(tab)) return;
    m_active = std::move(tab);
    if (std::exchange(m_active->outlineLate,false)) {
      m_active->symbolVersion=Page::kNoOutline;
      queueOutline(m_active);
    }
    warning.clear();
    viewChanged();
    if (redraw) redraw();
  }

  void Session::refreshIndent(Page& page) const {
    page.indent=resolveIndent(m_settings,page.language,page.indentPick,page.editorconfig,page.detected);
  }

  void Session::setSettings(EditorSettings settings) {
    if (settings==m_settings) return;
    const bool autosaving=m_settings.autosave;
    m_settings=std::move(settings);
    for (const auto& t : m_tabs) refreshIndent(*t);
    if (autosaving!=m_settings.autosave) {
      for (const auto& t : m_tabs) {
        if (!m_settings.autosave) autosaveEvent(t,AutosaveEvent::SettingOff);
        else if (t->modified) autosaveEvent(t,AutosaveEvent::Edit);
      }
    }
    if (redraw) redraw();
  }

  Eligibility Session::wantsAutosave(const Page& page) const {
    const bool saveable=!page.path.empty() && !page.readOnly && page.chunk==0 && page.original.bytes<=kEditableBytes;
    return m_settings.autosave && !m_wait && saveable && page.prompts==0 && page.modified && !page.closePending &&
           !page.discarded ? Eligibility::Yes : Eligibility::No;
  }

  // The only place a tab's autosave state changes; the timer runs exactly while the state is Armed.
  std::optional<Autosave> Session::autosaveEvent(const Tab& tab,AutosaveEvent event) {
    const auto next=step(tab->autosave,event,wantsAutosave(*tab));
    if (!next) return std::nullopt;
    tab->autosave=*next;
    if (*next==Autosave::Armed) {
      tab->autosaveTimer.start(kAutosaveDelay,[self=weak_from_this(),page=std::weak_ptr<Page>(tab)] {
        if (const auto s=self.lock()) if (const auto p=page.lock()) s->autosaveFired(p);
      });
    } else tab->autosaveTimer.stop();
    return next;
  }

  void Session::autosaveFired(const Tab& tab) {
    if (!contains(tab) || autosaveEvent(tab,AutosaveEvent::TimerFired)!=Autosave::Writing) return;
    write(tab,tab->path,tab->original,false,{},false);
  }

  void Session::prompting(const Tab& tab,bool open) {
    if (!contains(tab)) return;
    if (open) ++tab->prompts;
    else if (tab->prompts) --tab->prompts;
    else return;
    if (open || tab->modified) autosaveEvent(tab,AutosaveEvent::Edit);
  }

  void Session::setLanguage(const Tab& tab,std::string language) {
    tab->language=std::move(language);
    tab->symbolVersion=Page::kNoOutline;
    queueOutline(tab);
    refreshIndent(*tab);
    viewChanged();
    if (redraw) redraw();
  }

  void Session::pickIndent(const Tab& tab,std::optional<IndentRule> rule) {
    tab->indentPick=rule;
    refreshIndent(*tab);
    viewChanged();
    if (redraw) redraw();
  }

  void Session::create() {
    if (m_wait) return;
    auto tab = std::make_shared<Page>();
    tab->journal = draftPath(m_folder);
    tab->ending = m_settings.newLineEnding==LineEnding::Crlf ? "CRLF" : "LF";
    refreshIndent(*tab);
    m_tabs.push_back(tab);
    focus(tab);
  }

  void Session::viewChanged() {
    if (m_restoring || m_wait) return;
    m_viewTimer.start(std::chrono::milliseconds(200),[self=weak_from_this()] {
      if (auto s=self.lock()) s->saveView();
    });
  }

  void Session::saveView() {
    if (m_restoring || m_wait) return;
    m_viewTimer.stop();
    Json views=Json::array();
    for (const auto& t : m_tabs) {
      if (t->path.empty() && !t->modified) continue;
      Json view={{"path",t->path.string()},{"active",t==m_active},{"chunk",t->chunk},
                 {"tag",t->original.tag},{"identity",t->original.identity},{"digest",t->original.digest},
                 {"split",t->split},{"secondary",t->secondary},{"preview",t->preview},
                 {"language",t->language},
                 {"dirty",t->modified},{"sequence",t->sequence},{"journal",t->journal.filename().string()},
                 {"primary",position(t->view,t->viewport)},{"other",position(t->other,t->otherViewport)}};
      if (t->proseFont) view["prose"]=*t->proseFont;
      if (t->indentPick)
        view["indentPick"]={{"style",t->indentPick->style==IndentStyle::Tabs ? "tabs" : "spaces"},
                            {"width",t->indentPick->width}};
      views.push_back(std::move(view));
    }
    // The existing app state store owns durability and retries for the index. Never persist text here.
    m_store.set("/editor/views",std::move(views));
  }

  void Session::restore() {
    if (m_restoring) return;
    m_restoring=true;
    const auto views=m_store.get("/editor/views",Json::array());
    auto restored=std::make_shared<std::vector<Tab>>();
    auto active=std::make_shared<Tab>();
    andromeda::runFileOpAsync([folder=m_folder,views,restored,active,reopen=m_settings.reopen,
                               recoveredNotice=i18n::tr("editor.notice.recovered"),
                               changedNotice=i18n::tr("editor.notice.changed-since")] {
      bool ok=views.is_array();
      std::vector<Tab> recovered;
      for (const auto& journal : drafts(folder)) {
        auto draft=recover(journal);
        if (!draft) {ok=false;continue;}
        auto t=std::make_shared<Page>();
        t->journal=journal;
        t->path=draft->path;
        t->original=draft->original;
        t->language=language(t->path,draft->text.read(0,256));
        t->bom=draft->bom;
        t->encoding=draft->encoding;
        t->ending=draft->ending;
        t->view=draft->selection;
        t->split=draft->split;
        t->secondary=draft->secondary;
        t->other=draft->other;
        t->sequence=t->persisted=draft->sequence;
        t->buffer=std::make_shared<desk::text::Document>(std::move(draft->text));
        t->symbolVersion=Page::kNoOutline;
        if (!t->path.empty()) gatherIndent(*t,t->path);
        t->modified=true;
        t->notice=recoveredNotice;
        recovered.push_back(t);
      }
      auto budget=2*kEditableBytes;
      if (views.is_array()) for (const auto& entry : views) {
        if (restored->size()>=64) {ok=false;break;}
        try {
          if (!reopen && !entry.value("dirty",false)) continue;
          const Path path=entry.at("path").get<std::string>();
          if (!path.empty() && (!path.is_absolute() || path.string().find('\0')!=std::string::npos)) {
            ok=false;
            continue;
          }
          Tab tab;
          if (entry.value("dirty",false)) {
            // Never accept a path in state as a journal location. Only match a scanned, verified private draft.
            const auto journal=entry.at("journal").get<std::string>();
            const auto it=std::ranges::find_if(recovered,[&](const auto& t){return t && t->journal.filename()==journal && t->path==path;});
            if (it==recovered.end()) continue;
            tab=*it;
            *it=nullptr;
            restored->push_back(tab);
            if (entry.value("active",false)) *active=tab;
            // The index and private journal are flushed independently. A stale index
            // must not overwrite either selection from a newer, acknowledged journal.
            if (entry.value("sequence",std::uint64_t{})!=tab->sequence) continue;
          } else {
            if (path.empty() || std::ranges::any_of(recovered,[&](const auto& t){return t && t->path==path;}) ||
                std::ranges::any_of(*restored,[&](const auto& t){return t->path==path;})) continue;
            const auto chunk=entry.value("chunk",std::uintmax_t{0});
            auto raw=load(path,chunk);
            if (!raw || raw->text.size()>budget) {ok=false;continue;}
            budget-=raw->text.size();
            tab=std::make_shared<Page>();
            tab->journal=draftPath(folder);
            tab->path=path;
            tab->original=raw->version;
            tab->chunk=chunk;
            tab->readOnly=raw->readOnly;
            tab->ending=raw->ending;
            tab->bom=raw->bom;
            tab->encoding=raw->encoding;
            tab->language=language(path,raw->text);
            indexDocument(tab,std::move(raw->text));
            gatherIndent(*tab,path);
            restored->push_back(tab);
            if (entry.value("active",false)) *active=tab;
            if (tab->original.identity!=entry.value("identity","") || tab->original.digest!=entry.value("digest","") ||
                tab->original.tag!=entry.value("tag","")) {
              tab->notice=changedNotice;
              continue;
            }
          }
          tab->split=entry.value("split",false);
          tab->secondary=tab->split && entry.value("secondary",false);
          tab->preview=!tab->split && entry.value("preview",false);
          if (entry.contains("prose")) tab->proseFont=entry.at("prose").get<bool>();
          tab->language=entry.value("language",tab->language);
          tab->indentPick=indentPickOf(entry);
          restorePosition(entry.at("primary"),tab->buffer->text(),tab->view,tab->viewport);
          restorePosition(entry.at("other"),tab->buffer->text(),tab->other,tab->otherViewport);
        } catch (const Json::exception&) {ok=false;}
      }
      for (auto& t:recovered) if (t) restored->push_back(std::move(t));
      return ok;
    },[self=weak_from_this(),restored,active](bool ok){
      if (auto s=self.lock()) {
        s->m_restoring=false;
        // A file opened while the session loaded keeps one tab: a recovered draft replaces its clean copy.
        for (auto& tab:*restored) {
          s->refreshIndent(*tab);
          s->queueOutline(tab);
          const auto same=tab->path.empty() ? s->m_tabs.end()
                                            : std::ranges::find_if(s->m_tabs,[&](const auto& t){return t->path==tab->path;});
          if (same==s->m_tabs.end()) s->m_tabs.push_back(std::move(tab));
          else if (tab->modified && !(*same)->modified) {
            s->unfollow(**same);
            if (s->m_active==*same) s->m_active=tab;
            *same=std::move(tab);
          } else if (tab->modified) s->m_tabs.push_back(std::move(tab));
        }
        for (const auto& tab:s->m_tabs) s->follow(tab);
        if (!s->m_active && !s->m_tabs.empty()) s->m_active=*active ? *active : s->m_tabs.front();
        if (!ok) s->warning=i18n::tr("editor.warning.restore");
        if (s->redraw) s->redraw();
      }
    });
  }

  void Session::chooseProject(Path root) {
    reviewPlan.reset();
    project=std::make_shared<Project>();
    project->root=root;
    const std::weak_ptr<Project> token=project;
    BlockingPool::instance().run<Project>(project->root,token,[root=std::move(root),token] {
      Project found{.root=root};
      if (!projectFiles(found,token)) found.root.clear();
      found.pending=false;
      return found;
    },[self=weak_from_this(),token](Project found){
      const auto s=self.lock();
      if (!s || token.lock()!=s->project) return;
      if (found.root.empty()) {
        s->project.reset();
        s->warning=i18n::tr("editor.warning.folder");
      } else *s->project=std::move(found);
      if (s->redraw) s->redraw();
    });
    if (redraw) redraw();
  }

  void Session::gotoSymbol(const Tab& page,std::uint64_t revision,std::size_t offset) {
    if (!page || page!=m_active || page->buffer->revision()!=revision ||
        page->symbolVersion!=revision || !page->buffer->text().boundary(offset)) return;
    page->activeView()={offset,offset};
    page->activeViewport().reset();
    viewChanged();
    if (redraw) redraw();
  }

  void Session::queueOutline(const Tab& page) {
    page->outlineTimer.start(std::chrono::milliseconds(200),[self=weak_from_this(),weak=std::weak_ptr<Page>(page)]{
      const auto s=self.lock();
      const auto t=weak.lock();
      if (!s || !t || !s->contains(t) || t->indexing) return;
      const auto revision=t->buffer->revision();
      if (revision==t->symbolVersion) return;
      t->indexing=true;
      BlockingPool::instance().run<std::optional<Page::Symbols>>(weak,
          [outliner=s->m_outliner,language=t->language,text=t->buffer->text()]{return outline(outliner,language,text);},
          [self,weak,revision,language=t->language](std::optional<Page::Symbols> symbols) {
        const auto owner=self.lock();
        const auto doc=weak.lock();
        if (!owner || !doc || !owner->contains(doc)) return;
        doc->indexing=false;
        if (doc->buffer->revision()!=revision || doc->language!=language) {
          if (!doc->outlineTimer.active()) owner->queueOutline(doc);
          return;
        }
        // Out of time: an empty outline rather than one of another language or revision; the next edit, or showing the
        // tab again, tries again.
        doc->outlineLate=!symbols;
        doc->symbolVersion=revision;
        doc->symbols=symbols ? std::move(*symbols) : Page::Symbols{};
        if (owner->m_active==doc && owner->outlineChanged) owner->outlineChanged();
      });
    });
  }

  void Session::open(Path path, std::uintmax_t chunk, Tab into, std::optional<Path> projectRoot,
                     std::optional<std::uintmax_t> byte) {
    if (m_wait) {
      const auto it=m_wait->m_targets.find(path);
      if (it==m_wait->m_targets.end() || std::exchange(it->second.started,true)) return;
    }
    auto result = std::make_shared<Result<Loaded>>();
    auto data = std::make_shared<Page>();
    ++m_opening;
    andromeda::runFileOpAsync([path, chunk, result, data,projectRoot,byte,waiting=m_wait!=nullptr] {
      if (projectRoot && (!projectPath(*projectRoot,path) || !resolved(path))) {
        *result=std::unexpected(Failure::Denied);
        return false;
      }
      *result = load(path, chunk,byte);
      if (waiting && !*result && result->error()==Failure::Missing) *result=Loaded{};
      if (waiting && *result && (**result).readOnly) *result=std::unexpected(Failure::Denied);
      if (!*result) return false;
      auto& raw = (**result).text;
      data->language=language(path,std::string_view(raw).substr(0,256));
      indexDocument(data,std::move(raw));
      gatherIndent(*data,path);
      return true;
    }, [self = weak_from_this(), path, into, result, data,projectRoot](bool ok) {
      auto s = self.lock();
      if (!s) return;
      if (--s->m_opening == 0 && s->m_tabs.empty() && s->redraw) s->redraw();
      if ((projectRoot && (!s->project || s->project->root!=*projectRoot)) || (into && (!s->contains(into) || !into->readOnly || s->m_active!=into))) return;
      if (!into) {
        for (const auto& page : s->m_tabs) {
          if (page->path == path) {
            s->focus(page);
            return;
          }
        }
      }
      if (!ok) {
        s->warning = result->error() == Failure::Invalid ? i18n::tr("editor.warning.encoding")
                                                         : i18n::tr("editor.warning.open","name",path.filename().string());
        if (s->m_wait) {
          std::fprintf(stderr,"andromeda-editor: %s\n",s->warning.c_str());
          if (s->m_wait->complete(path,nullptr)) s->release();
        }
        if (s->redraw) s->redraw();
        return;
      }
      auto tab = into ? into : data;
      Loaded& loaded = **result;
      if (into && (into->original != loaded.version || path!=into->path)) {
        s->warning=i18n::tr("editor.warning.chunk");
        if (s->redraw) s->redraw();
        return;
      }
      tab->path = path;
      if (s->m_wait) tab->requested=path;
      else if (!into) tab->journal = draftPath(s->m_folder);
      tab->original = loaded.version;
      if (into) {
        tab->buffer = std::move(data->buffer);
        tab->symbols = std::move(data->symbols);
        tab->symbolVersion=data->symbolVersion;
        tab->other={};
      }
      tab->detected=data->detected;
      tab->editorconfig=data->editorconfig;
      tab->readOnly = loaded.readOnly;
      tab->bom = loaded.bom;
      tab->encoding = loaded.encoding;
      tab->ending = loaded.ending;
      tab->language = data->language;
      s->refreshIndent(*tab);
      tab->view = {};
      tab->activeView()={loaded.cursor,loaded.cursor};
      tab->viewport.reset();
      tab->otherViewport.reset();
      tab->chunk = loaded.offset/kChunkBytes;
      if (!into) s->m_tabs.push_back(tab);
      s->queueOutline(tab);
      s->focus(tab);
      s->follow(tab);
    });
  }

  void Session::edit(const Tab& tab) {
    if (!contains(tab) || tab->readOnly) return;
    mark(tab);
    autosaveEvent(tab,AutosaveEvent::Edit);
    if (update) update();
  }

  void Session::mark(const Tab& tab) {
    viewChanged();
    ++tab->sequence;
    if (tab->buffer->revision()!=tab->symbolVersion) queueOutline(tab);
    tab->modified = true;
    tab->failed = false;
    if (tab->conflictPath.empty()) tab->notice.clear();
    if (!m_wait) tab->debounce.start(std::chrono::milliseconds(350), [self = weak_from_this(), page = std::weak_ptr<Page>(tab)] {
      if (const auto s = self.lock()) if (const auto p = page.lock()) s->flush(p);
    });
  }

  // The save transforms edit the buffer as one undo step before the text is captured, so the file equals the buffer.
  bool Session::trimForSave(const Tab& tab) {
    const SaveOptions wanted=saveOptions(m_settings,tab->editorconfig);
    if ((!wanted.trimTrailing && !wanted.finalNewline) || tab->readOnly || tab->chunk) return false;
    const auto& text=tab->buffer->text();
    if (!text.size()) return false;
    const auto edits=wanted.trimTrailing ? saveEdits(text.read(),wanted)
                                          : saveEdits(text.read(text.size()-1),wanted,text.size()-1);
    auto& view=tab->activeView();
    if (!applyEdits(*tab->buffer,edits,view)) return false;
    if (auto& frame=tab->activeViewport()) frame->first=mapOffset(edits,frame->first);
    tab->rebasePeer();
    mark(tab);
    return true;
  }

  void Session::flush(const Tab& tab) {
    if (m_wait || tab->saving || tab->discarded || !tab->modified || tab->persisted == tab->sequence) return;
    tab->debounce.stop();
    tab->saving = true;
    const auto rev = tab->sequence;
    andromeda::runFileOpAsync([id = tab->journal, draft = tab->capture()] {
      try { return checkpoint(id, draft); } catch (const std::exception&) { return false; }
    }, [self = weak_from_this(), tab, rev](bool ok) {
      auto s = self.lock();
      if (!s) return;
      tab->saving = false;
      if (ok) tab->persisted = rev;
      tab->failed = !ok;
      if (auto queued=std::exchange(tab->pending,{})) {
        s->write(tab,std::move(queued->path),std::move(queued->prior),queued->overwrite,std::move(queued->done),
                 queued->transform);
        return;
      }
      if (!ok && !tab->discarded) {
        s->m_exit = false;
        tab->closePending=false;
        tab->notice = i18n::tr("editor.notice.draft-failed");
        if (s->redraw) s->redraw();
      } else {
        if (tab->sequence != rev) s->flush(tab);
        if (s->update) s->update();
        s->drain();
      }
    });
  }

  void Session::write(const Tab& tab, Path path, std::optional<Version> prior, bool overwrite, Done done, bool transform) {
    if (!contains(tab) || tab->discarded || path.empty() || (tab->readOnly && path == tab->path)) {
      if (done) done(false);
      return;
    }
    if (tab->original.bytes>kEditableBytes) {
      tab->notice=i18n::tr("editor.notice.partial");
      if (redraw) redraw();
      if (done) done(false);
      return;
    }
    if (tab->saving) {
      if (tab->pending) {
        done=both(std::move(tab->pending->done),std::move(done));
        transform=transform || tab->pending->transform;
      }
      tab->pending=Page::Save{std::move(path),std::move(prior),overwrite,std::move(done),transform};
      return;
    }
    if (m_wait && path==tab->requested && prior && prior->tag.empty()) prior.reset();
    if (transform && trimForSave(tab) && redraw) redraw();
    if (tab->autosave!=Autosave::Writing) autosaveEvent(tab,AutosaveEvent::WriteStarted);
    const auto rev = tab->sequence;
    tab->debounce.stop();
    tab->saving = true;
    tab->writing = true;
    tab->settled = std::move(done);
    auto result = std::make_shared<Result<Version>>();
    auto current = std::make_shared<std::optional<Version>>();
    auto retained=std::make_shared<Path>();
    auto config=std::make_shared<EditorConfig>();
    andromeda::runFileOpAsync([path, prior, overwrite, draft = tab->capture(), result, current,retained,config] {
      *result = overwrite ? saveAs(path, draft, retained.get()) : save(path, draft, prior, retained.get());
      if (!*result) *current = version(path).value_or(Version{});
      else *config = editorConfigFor(path);
      return result->has_value();
    }, [self = weak_from_this(), tab, path, rev, result, current,retained,config](bool ok) {
      auto s = self.lock();
      if (!s) return;
      tab->saving = false;
      tab->writing = false;
      auto finished = std::exchange(tab->settled,{});
      if (ok) {
        const bool replaced = tab->autosave == Autosave::Conflict;
        if (path!=tab->path) {
          tab->language = language(path, tab->buffer->text().read(0, 256));
          tab->symbolVersion = Page::kNoOutline;
          s->queueOutline(tab);
        }
        tab->path = path;
        tab->explicitlySaved=true;
        tab->editorconfig = std::move(*config);
        s->refreshIndent(*tab);
        tab->original = **result;
        tab->readOnly = false;
        tab->modified = rev != tab->sequence;
        tab->failed = false;
        tab->notice.clear();
        tab->conflictPath.clear();
        tab->external.reset();
        tab->comparison.reset();
        s->autosaveEvent(tab,replaced ? AutosaveEvent::ConflictResolved : AutosaveEvent::WriteDone);
        if (!tab->modified && !s->m_wait) {
          tab->persisted = rev;
          // Never let an old cleanup retire the first checkpoint after a successful save.
          auto retired=std::exchange(tab->journal,draftPath(s->m_folder));
          andromeda::runFileOpAsync([id = std::move(retired)] {
            std::error_code ec;
            std::filesystem::remove(id, ec);
            return !ec;
          });
        }
      } else {
        tab->closePending=false;
        tab->explicitlySaved=false;
        s->m_exit = false;
        const auto error = result->error();
        const bool changed = error == Failure::Changed || error == Failure::Missing;
        s->autosaveEvent(tab,changed ? AutosaveEvent::ExternalChange : AutosaveEvent::WriteFailed);
        if (changed) {
          if (tab->conflictPath!=path || tab->external!=*current) tab->comparison.reset();
          tab->conflictPath=path;
          tab->external=error==Failure::Changed ? *current : std::nullopt;
          if (s->conflict && tab==s->m_active) s->conflict(tab, path, tab->external);
          else tab->notice=conflictNotice(!tab->external);
        } else if (error==Failure::Retained) {
          tab->notice=i18n::tr("editor.notice.concurrent","path",retained->string());
        } else tab->notice=i18n::tr(error==Failure::Invalid ? "editor.notice.encode" : "editor.notice.save-failed");
      }
      auto queued=std::exchange(tab->pending,{});
      if (ok && queued) {
        if (queued->path==path) queued->prior=tab->original;
        s->write(tab,std::move(queued->path),std::move(queued->prior),queued->overwrite,std::move(queued->done),
                 queued->transform);
      } else {
        if (queued) finished=both(std::move(finished),std::move(queued->done));
        if (tab->modified) s->flush(tab);
      }
      s->follow(tab); // the path may be another one, and events that came during the write were left to this look
      s->viewChanged();
      if (s->redraw) s->redraw();
      if (finished) finished(ok && !tab->modified);
      s->drain();
    });
  }

  void Session::saveChosen(const Tab& tab, Path path, Done done) {
    const bool deleted=tab->conflictPath==path && !tab->external;
    if (tab->path==path && !deleted) write(tab,std::move(path),tab->original,false,std::move(done));
    else write(tab,std::move(path),std::nullopt,true,std::move(done));
  }

  void Session::compare(const Tab& tab) {
    if (!contains(tab) || tab->conflictPath.empty() || !tab->external) return;
    const Path path=tab->conflictPath;
    const auto expected=*tab->external;
    auto out=std::make_shared<std::shared_ptr<desk::text::Document>>();
    andromeda::runFileOpAsync([path,expected,out] {
      if (expected.bytes>kEditableBytes) return false;
      auto loaded=load(path);
      if (!loaded || loaded->version!=expected) return false;
      *out=std::make_shared<desk::text::Document>(std::move(loaded->text));
      return true;
    }, [self=weak_from_this(),tab,path,expected,out](bool ok) {
      const auto s=self.lock();
      if (!s || !s->contains(tab) || tab->external!=expected || tab->conflictPath!=path) return;
      if (ok) {
        tab->comparison=std::move(*out);
        if (tab->split && tab->secondary) {
          tab->view=tab->other;
          tab->viewport=tab->otherViewport;
        }
        tab->secondary=tab->split=tab->preview=false;
        s->viewChanged();
        tab->notice=i18n::tr("editor.notice.compare");
      } else tab->notice=i18n::tr("editor.notice.compare-failed");
      if (s->redraw) s->redraw();
    });
  }

  // Snapshot each open buffer on the UI thread. A folder preview never re-reads a file over
  // unsaved changes, never follows links and never writes to the files being searched.
  void Session::review(std::string query, std::string replacement, bool folder) {
    if (query.empty() || (folder && (!project || project->pending || project->limited))) {
      reviewPlan.reset();
      return;
    }
    const auto work=std::make_shared<Review>();
    work->query=std::move(query);
    work->replacement=std::move(replacement);
    work->folder=folder;
    reviewPlan=std::make_shared<Review>(*work);
    const std::weak_ptr<Review> token=reviewPlan;
    const auto dir=folder ? project->root : Path{};
    const auto candidates=folder ? project->files : std::vector<Path>{};
    std::vector<Match> open;
    std::vector<Path> paths;
    for (const auto& tab : m_tabs) {
      if (folder && !std::binary_search(candidates.begin(),candidates.end(),tab->path)) continue;
      paths.push_back(tab->path);
      if (tab->readOnly) { ++work->skipped; continue; }
      open.push_back({tab,tab->path,tab->buffer->text(),{},true});
    }
    std::vector<Path> searched=paths;
    if (folder) searched.insert(searched.begin(),dir);
    BlockingPool::instance().run<bool>(searched,token,[work,token,dir,candidates,paths=std::move(paths),open=std::move(open)]() mutable {
      // Bound preview memory even for a single huge log or a folder of generated files.
      constexpr std::size_t maxHits=10000;
      std::size_t budget=kEditableBytes;
      const auto scan=[&](Match file) {
        if (file.before.size()>budget) { ++work->skipped; return; }
        budget-=file.before.size();
        const auto text=file.before.read();
        for (std::size_t start=0;;) {
          auto i=text.find(work->query,start);
          if (i==std::string::npos) break;
          if (work->count==maxHits || work->replacement.size()>(kEditableBytes/(work->count+1))) {
            work->overLimit=true;
            return;
          }
          ++work->count;
          start=i+work->query.size();
          file.hits.push_back({i,start});
        }
        if (!file.hits.empty()) work->files.push_back(std::move(file));
      };
      for (auto& file : open) {
        if (token.expired() || work->overLimit) return false;
        scan(std::move(file));
      }
      if (!work->folder) return true;
      for (const auto& path : candidates) {
        if (token.expired() || work->overLimit) return false;
        std::error_code ec;
        if (std::ranges::find(paths,path)!=paths.end()) continue;
        if (!projectPath(dir,path) || !resolved(path) || std::filesystem::file_size(path,ec)>budget || ec) {
          ++work->skipped;
          continue;
        }
        auto loaded=load(path);
        if (!loaded || loaded->readOnly) { ++work->skipped; continue; }
        auto tab=std::make_shared<Page>();
        tab->path=path;
        tab->original=loaded->version;
        tab->ending=loaded->ending;
        tab->bom=loaded->bom;
        tab->encoding=loaded->encoding;
        tab->language=language(path,loaded->text);
        tab->buffer=std::make_shared<desk::text::Document>(std::move(loaded->text));
        tab->symbolVersion=Page::kNoOutline; // outlined only when the review opens it
        gatherIndent(*tab,path);
        scan({tab,path,tab->buffer->text(),{},false});
      }
      return resolved(dir);
    },[self=weak_from_this(),work,token](bool ok) {
      auto s=self.lock();
      if (!s || token.expired() || s->reviewPlan!=token.lock()) return;
      if (!ok) work->overLimit=true;
      work->pending=false;
      s->reviewPlan=work;
      if (s->redraw) s->redraw();
    });
    if (redraw) redraw();
  }

  void Session::selectMatch(std::size_t file,std::size_t hit) {
    if (!reviewPlan || reviewPlan->pending || file>=reviewPlan->files.size()) return;
    auto& entry=reviewPlan->files[file];
    if (hit>=entry.hits.size() || entry.tab->buffer->text()!=entry.before) return;
    if (!entry.opened) {
      if (std::ranges::any_of(m_tabs,[&](const auto& t){return t->path==entry.path;})) return;
      entry.tab->journal=draftPath(m_folder);
      refreshIndent(*entry.tab);
      m_tabs.push_back(entry.tab);
      entry.opened=true;
      queueOutline(entry.tab);
      follow(entry.tab);
    }
    entry.tab->activeView()=entry.hits[hit];
    entry.tab->activeViewport().reset();
    focus(entry.tab);
  }

  bool Session::applyReview() {
    if (!reviewPlan || reviewPlan->pending || reviewPlan->overLimit || !reviewPlan->count) return false;
    // Validate the whole preview before the first edit. Each change is undoable, and every
    // disk write still needs the user's Save command and a current file version.
    for (const auto& entry : reviewPlan->files) {
      if (entry.tab->readOnly || entry.tab->path!=entry.path || entry.tab->buffer->text()!=entry.before ||
          (entry.opened ? !contains(entry.tab) :
           std::ranges::any_of(m_tabs,[&](const auto& t){return t->path==entry.path;}))) {
        warning=i18n::tr("editor.warning.review");
        reviewPlan.reset();
        if (redraw) redraw();
        return false;
      }
    }
    auto plan=std::exchange(reviewPlan,{});
    for (auto& entry : plan->files) {
      auto& tab=entry.tab;
      if (!entry.opened) {
        tab->journal=draftPath(m_folder);
        refreshIndent(*tab);
        m_tabs.push_back(tab);
      }
      if (tab->buffer->replaceMany(entry.hits,plan->replacement,tab->activeView())) {
        tab->activeViewport().reset();
        tab->rebasePeer();
        edit(tab);
      }
      if (!entry.opened) follow(tab);
    }
    warning.clear();
    viewChanged();
    if (redraw) redraw();
    return true;
  }

  struct Session::Seen {
    enum class What : std::uint8_t {
      Same,       // nothing to do
      Unreadable, // the old content stays; the next event tries again
      Gone,
      Agreed,     // a tab with unsaved work: the file holds what the tab last read or wrote
      Foreign,    // a tab with unsaved work: the file holds something else
      Content,    // a tab without: what the file holds now
    };
    What what=What::Same;
    Version version;
    Loaded loaded;
    Changes changes; // from the buffer to `loaded`
    std::optional<IndentRule> detected;
    EditorConfig editorconfig;
  };

  Session::~Session() {
    for (const auto& tab:m_tabs) unfollow(*tab);
  }

  void Session::follow(const Tab& tab) {
    if (!m_files) return;
    if (tab->followed!=tab->path) {
      unfollow(*tab);
      tab->followed=tab->path;
      if (!tab->path.empty())
        tab->watch=m_files->watch(tab->path,[self=weak_from_this(),page=std::weak_ptr<Page>(tab)] {
          if (const auto s=self.lock()) if (const auto p=page.lock()) s->look(p);
        },FileWatcher::WatchTrigger::Modified,FileWatcher::kQuiet);
    }
    look(tab);
  }

  void Session::unfollow(Page& page) {
    if (m_files && page.watch>=0) m_files->unwatch(page.watch);
    page.watch=-1;
    page.followed.clear();
  }

  void Session::checkFiles() {
    for (const auto& tab:m_tabs) look(tab);
  }

  void Session::look(const Tab& tab) {
    // A write in flight or queued changes the file itself: its end looks again.
    if (!contains(tab) || tab->path.empty() || tab->closePending || tab->discarded || tab->writing || tab->pending) return;
    const auto ticket=++tab->looks;
    const auto seen=std::make_shared<Seen>();
    const bool clean=!tab->modified;
    const auto document=tab->buffer;
    const auto revision=document->revision();
    andromeda::runFileOpAsync([path=tab->path,known=tab->original,chunk=tab->chunk,conflicted=tab->conflictPath==tab->path,
                               text=document->text(),clean,seen] {
      const auto missed=[&](Failure why) {
        seen->what=why==Failure::Missing ? Seen::What::Gone : Seen::What::Unreadable;
        return false;
      };
      const auto now=peek(path);
      if (!now) return missed(now.error());
      if (!conflicted && now->tag==known.tag && now->bytes==known.bytes && now->identity==known.identity) return true;
      if (!clean) {
        const auto current=version(path);
        if (!current) return missed(current.error());
        const bool same=!current->digest.empty() && current->digest==known.digest && current->bytes==known.bytes;
        seen->what=same ? Seen::What::Agreed : Seen::What::Foreign;
        seen->version=*current;
        return true;
      }
      const auto part=now->bytes>kEditableBytes ? std::min<std::uintmax_t>(chunk,(now->bytes-1)/kChunkBytes) : 0;
      auto loaded=load(path,part);
      if (!loaded) return missed(loaded.error());
      const auto before=text.read();
      for (const auto& place : desk::notes::differences(before,loaded->text))
        seen->changes.push_back({{place.start,place.end},std::string(place.text)});
      Page files;
      files.buffer=std::make_shared<desk::text::Document>(std::move(loaded->text));
      gatherIndent(files,path);
      seen->detected=files.detected;
      seen->editorconfig=std::move(files.editorconfig);
      seen->loaded=std::move(*loaded);
      seen->what=Seen::What::Content;
      return true;
    },[self=weak_from_this(),tab,path=tab->path,known=tab->original,document,revision,clean,ticket,seen](bool) {
      const auto s=self.lock();
      if (!s || !s->contains(tab) || tab->looks!=ticket || tab->path!=path || tab->closePending || tab->discarded ||
          tab->writing || tab->pending) return;
      // The answer is about the tab as it was asked: after an edit or another read, ask again.
      const bool replaces=seen->what==Seen::What::Content && (tab->buffer!=document || document->revision()!=revision);
      if (tab->original!=known || tab->modified==clean || replaces) {
        s->look(tab);
        return;
      }
      s->take(tab,*seen);
    });
  }

  void Session::take(const Tab& tab,Seen& seen) {
    switch (seen.what) {
      case Seen::What::Same:
      case Seen::What::Unreadable: return;
      case Seen::What::Gone:
        // A file that --wait was asked for and that nobody made yet is not a deleted one.
        if (!tab->original.tag.empty()) diverged(tab,std::nullopt);
        return;
      case Seen::What::Agreed:
        tab->original=seen.version;
        agreed(tab);
        return;
      case Seen::What::Foreign: diverged(tab,seen.version); return;
      case Seen::What::Content: reload(tab,seen); return;
    }
  }

  void Session::reload(const Tab& tab,Seen& seen) {
    Loaded& loaded=seen.loaded;
    // What another program wrote is not what the user saved.
    if (loaded.version.digest.empty() || loaded.version.digest!=tab->original.digest) tab->explicitlySaved=false;
    const auto moved=[&](Selection view) { return Selection{movedBy(seen.changes,view.anchor),movedBy(seen.changes,view.caret)}; };
    const auto view=moved(tab->view), other=moved(tab->other);
    auto frame=tab->viewport, otherFrame=tab->otherViewport;
    if (frame) frame->first=movedBy(seen.changes,frame->first);
    if (otherFrame) otherFrame->first=movedBy(seen.changes,otherFrame->first);
    const bool edited=tab->buffer->adopt(std::move(seen.changes));
    tab->view=view;
    tab->other=other;
    tab->viewport=frame;
    tab->otherViewport=otherFrame;
    tab->original=loaded.version;
    tab->readOnly=loaded.readOnly;
    tab->bom=loaded.bom;
    tab->encoding=loaded.encoding;
    tab->ending=loaded.ending;
    tab->chunk=loaded.offset/kChunkBytes;
    tab->detected=seen.detected;
    tab->editorconfig=std::move(seen.editorconfig);
    refreshIndent(*tab);
    if (edited) queueOutline(tab);
    agreed(tab);
    viewChanged();
    if (reloaded) reloaded(tab);
    if (redraw) redraw();
  }

  void Session::diverged(const Tab& tab,std::optional<Version> external) {
    if (tab->conflictPath==tab->path && tab->external==external) return;
    tab->comparison.reset();
    tab->conflictPath=tab->path;
    tab->external=std::move(external);
    tab->explicitlySaved=false;
    autosaveEvent(tab,AutosaveEvent::ExternalChange);
    tab->notice=conflictNotice(!tab->external);
    if (redraw) redraw();
  }

  void Session::agreed(const Tab& tab) {
    if (tab->conflictPath!=tab->path) return;
    tab->conflictPath.clear();
    tab->external.reset();
    tab->comparison.reset();
    tab->notice.clear();
    autosaveEvent(tab,AutosaveEvent::ConflictResolved);
    if (redraw) redraw();
  }

  void Session::erase(const Tab& tab) {
    unfollow(*tab);
    std::erase(m_tabs, tab);
    if (tab->discarded && !tab->journal.empty()) {
      andromeda::runFileOpAsync([id = tab->journal] {
        std::error_code ec;
        std::filesystem::remove(id, ec);
        return !ec;
      });
    }
    if (m_wait && m_wait->complete(tab->requested,tab.get())) release();
    if (m_active == tab) m_active = m_tabs.empty() ? nullptr : m_tabs.back();
    viewChanged();
    if (redraw) redraw();
  }

  void Session::release() {
    if (m_released || !finish) return;
    m_released = true;
    finish();
  }

  void Session::close(const Tab& tab) {
    if (!contains(tab)) return;
    tab->closePending=true;
    autosaveEvent(tab,AutosaveEvent::Close);
    flush(tab);
    drain();
  }

  void Session::afterWrite(const Tab& tab, std::function<void()> then) {
    if (!tab->writing) {
      then();
      return;
    }
    tab->settled=both(std::move(tab->settled),[then=std::move(then)](bool) { then(); });
  }

  void Session::discard(const Tab& tab) {
    tab->discarded=true;
    tab->debounce.stop();
    if (auto queued=std::exchange(tab->pending,{}); queued && queued->done) queued->done(false);
    close(tab);
  }

  void Session::ask(const Tab& tab, std::function<void()> next) {
    focus(tab);
    prompting(tab,true);
    confirm(tab,[self=weak_from_this(),tab,next=std::move(next)](Answer answer) {
      const auto asked=self.lock();
      if (!asked) return;
      asked->prompting(tab,false);
      if (answer==Answer::Cancel) return;
      asked->afterWrite(tab,[self,tab,next,answer] {
        const auto idle=self.lock();
        if (!idle || !idle->contains(tab)) return;
        if (answer==Answer::Discard) {
          idle->discard(tab);
          if (next) next();
          return;
        }
        const Done saved=[self,tab,next](bool ok) {
          const auto owner=self.lock();
          if (!owner || !ok || !owner->contains(tab)) return;
          owner->close(tab);
          if (next) next();
        };
        if (tab->path.empty() || tab->readOnly) idle->chooseSave(tab,saved);
        else idle->write(tab,tab->path,tab->original,false,saved);
      });
    });
  }

  void Session::requestClose(const Tab& tab) {
    if (!contains(tab)) return;
    afterWrite(tab,[self=weak_from_this(),tab] {
      const auto s=self.lock();
      if (!s || !s->contains(tab)) return;
      if (tab->modified && !tab->discarded) s->ask(tab,{});
      else s->close(tab);
    });
  }

  bool Session::requestExit() {
    for (const auto& tab:m_tabs) {
      if (!tab->writing) continue;
      afterWrite(tab,[self=weak_from_this()] { if (const auto s=self.lock()) s->continueExit(); });
      return false;
    }
    const auto it=std::ranges::find_if(m_tabs,[](const auto& t){return t->modified && !t->discarded;});
    if (it==m_tabs.end()) return allowExit();
    ask(*it,[self=weak_from_this()] { if (const auto s=self.lock()) s->continueExit(); });
    return false;
  }

  void Session::continueExit() {
    if (requestExit()) release();
  }

  bool Session::allowExit() {
    m_exit = true;
    for (const auto& tab : m_tabs) {
      autosaveEvent(tab,AutosaveEvent::Close);
      flush(tab);
    }
    for (const auto& tab : m_tabs) if (tab->saving) return false;
    m_exit = false;
    if (m_wait) for (const auto& tab:m_tabs) m_wait->complete(tab->requested,tab.get());
    saveView();
    return true;
  }

  void Session::drain() {
    if (!(m_wait && m_exit)) {
      std::vector<Tab> ready;
      std::ranges::copy_if(m_tabs,std::back_inserter(ready),[](const auto& t){return t->closePending && !t->saving;});
      for (const auto& tab:ready) erase(tab);
    }
    if (!m_exit) return;
    for (const auto& tab : m_tabs) if (tab->saving) return;
    if (allowExit()) release();
  }
}
