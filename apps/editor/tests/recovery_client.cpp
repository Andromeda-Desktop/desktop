#include "core/deferred_call.h"
#include "core/files/directory_watcher.h"
#include "protocols/async_file_writer.h"
#include "i18n/i18n_service.h"
#include "session.h"
#include "syntax.h"
#include "ui/text/document_input.h"

#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <thread>
#include <fstream>
#include <iostream>

using namespace editor;
using namespace std::chrono_literals;

namespace {
  void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr,"FAIL: %s\n",message); std::exit(1); }
  }

  // An outliner the test holds: it waits until released, then answers, or times out like a parse past its deadline.
  std::atomic<bool> outlinerHeld{true}, outlinerTimesOut{false};
  std::optional<Page::Symbols> heldOutline(std::string_view, std::string_view) {
    while (outlinerHeld) std::this_thread::sleep_for(1ms);
    if (outlinerTimesOut) return std::nullopt;
    return Page::Symbols{{"held",0}};
  }

  // These scenarios compare saved text with typed text; the save transforms have their own checks.
  EditorSettings plainText() {
    EditorSettings plain;
    plain.finalNewline=false;
    return plain;
  }

  template<class Predicate>
  void until(Predicate done) {
    const auto timeout=std::chrono::steady_clock::now()+8s;
    while (!done()) {
      check(std::chrono::steady_clock::now()<timeout,"writer completion timed out");
      TimerManager::instance().tick();
      for (auto& call : DeferredCall::takePending()) call();
      std::this_thread::sleep_for(2ms);
    }
  }

  int waitClient(int argc,char* argv[]) {
    auto request=WaitRequest::parse(argc,argv);
    if (!request) return 2;
    const auto statePath=std::filesystem::current_path()/".wait-test-state";
    StateStore store(statePath);
    auto session=std::make_shared<Session>(statePath/"drafts",store);
    session->setSettings(plainText());
    bool finished=false;
    session->finish=[&]{finished=true;};
    std::function<void(Session::Answer)> respond;
    session->confirm=[&](Session::Tab,auto reply){ check(!respond,"one prompt at a time"); respond=std::move(reply); };
    session->startWait(*request);
    const auto* count=std::getenv("EXPECTED_TABS");
    const auto expected=count ? std::strtoul(count,nullptr,10) : 1UL;
    until([&]{return finished || session->tabs().size()==expected;});
    for (std::string op;!finished;) {
      std::cout<<"ready\n"<<std::flush;
      if (!std::getline(std::cin,op)) break;
      auto tab=session->active();
      check(bool(tab),"no current wait tab");
      if (op.starts_with("answer ")) {
        check(bool(respond),"no prompt to answer");
        const auto choice=op.substr(7);
        const auto reply=std::exchange(respond,{});
        reply(choice=="save" ? Session::Answer::Save : choice=="discard" ? Session::Answer::Discard : Session::Answer::Cancel);
        until([&]{return finished || !tab->saving;});
      } else if (op=="prompt") check(bool(respond),"closing a modified tab asks first");
      else if (op.starts_with("text ")) {
        check(tab->buffer->replace({0,tab->buffer->text().size()},op.substr(5),tab->view),"replace waiting text");
        session->edit(tab);
      } else if (op=="save" || op=="save-close" || op=="save-as" || op=="conflict") {
        if (op=="save-as") session->write(tab,tab->path.string()+".copy",{});
        else session->write(tab,tab->path,tab->original);
        if (op=="save-close") session->close(tab);
        until([&]{return !tab->saving;});
        if (op=="conflict") check(!tab->conflictPath.empty(),"changed file requires confirmation");
        else check(tab->explicitlySaved && !tab->modified,"save reached disk");
      } else if (op=="close") session->requestClose(tab);
      else if (op=="window") { if (session->requestExit()) finished=true; }
      else check(false,"unrecognized test command");
    }
    check(!store.dirty() && !std::filesystem::exists(statePath),"wait mode does not save recovery state");
    return request->status();
  }
}

// Isolate the process boundary at the same real input, session, timer and async file writer as the app.
// No compositor or synthetic sleeps in lieu of the writer acknowledgement.
int main(int argc, char** argv) {
  i18n::Service::instance().init("en");
  i18n::Service::instance().addDomain("editor",ANDROMEDA_TRANSLATIONS_DIR);
  if (argc>=2 && std::string_view(argv[1])=="--wait") return waitClient(argc,argv);
  if (argc!=3) return 2;
  StateStore state(Path(argv[2])/"state.json");
  state.load();
  if (std::string_view(argv[1])=="outline-busy") {
    auto held=std::make_shared<Session>(Path(argv[2])/"drafts",state,&heldOutline);
    const auto doc=Path(argv[2])/"doc.py";
    std::ofstream(doc)<<"class A:\n    pass\n";
    held->open(doc);
    until([&]{return !!held->active();});
    const auto t=held->active();
    bool written=false;
    held->write(t,Path(argv[2])/"copy.py",std::nullopt,true,[&](bool ok){written=ok;});
    until([&]{return written;});
    check(t->symbolVersion!=t->buffer->revision(),"a file opens and saves while its outline is still parsing");
    outlinerHeld=false;
    until([&]{return t->symbolVersion==t->buffer->revision();});
    check(t->symbols.size()==1,"the outline arrives after the tab");
    outlinerTimesOut=true;
    held->setLanguage(t,"Plain text");
    until([&]{return t->symbolVersion==t->buffer->revision();});
    check(t->symbols.empty(),"an outline out of time is empty, not the previous language's");
    outlinerTimesOut=false;
    held->create();
    held->focus(t);
    until([&]{return t->symbolVersion==t->buffer->revision() && !t->symbols.empty();});
    held->create();
    held->focus(t);
    check(t->symbolVersion==t->buffer->revision(),"an outline that finished is not parsed again on focus");
    bool done=false;
    held->finish=[&]{done=true;};
    if (!held->allowExit()) until([&]{return done;});
    return 0;
  }
  auto session=std::make_shared<Session>(Path(argv[2])/"drafts",state,&editor::outline);
  session->setSettings(plainText());
  const auto file=Path(argv[2])/"original.txt";
  if (std::string_view(argv[1])=="outline") {
    session->create();
    const auto doc=session->active();
    session->setLanguage(doc,"Python");
    const std::string source="class Old:\n    def old():\n";
    check(doc->buffer->replace({},source,doc->view),"populate outline");
    session->edit(doc);
    until([&]{return doc->symbolVersion==doc->buffer->revision();});
    check(doc->symbols.size()==2 && doc->symbols[1].second==15,"indented symbol offsets");
    const auto stale=doc->symbolVersion;
    const std::string renamed="class Renamed:\n   async def new():\n";
    check(doc->buffer->replace({0,source.size()},renamed,doc->view),"rename symbols");
    session->edit(doc);
    doc->split=doc->secondary=true;
    doc->view={6,3};
    doc->other={1,2};
    session->gotoSymbol(doc,stale,15);
    check(doc->other==Selection{1,2},"reject stale outline callbacks");
    until([&]{return doc->symbolVersion==doc->buffer->revision();});
    check(doc->symbols.size()==2 && doc->symbols.front().first=="class Renamed:" &&
          doc->symbols.back().first=="async def new():" && doc->symbols.back().second==18,
          "edited symbols replace the old offset map");
    check(doc->other==Selection{1,2} && doc->view==Selection{6,3},"indexing preserves both selections");
    session->gotoSymbol(doc,doc->symbolVersion,18);
    check(doc->other==Selection{18,18} && doc->view==Selection{6,3},"symbol opens in focused split");
    const auto bulk=std::string(1'000'000,'a')+"\nclass Outside:\n    pass\n";
    check(doc->buffer->replace({0,renamed.size()},bulk,doc->other),"large edit");
    session->edit(doc);
    until([&]{return doc->symbolVersion==doc->buffer->revision();});
    check(doc->symbols.empty(),"worker respects source budget");
    bool done=false;
    session->finish=[&]{done=true;};
    if (!session->allowExit()) until([&]{return done;});
    return 0;
  }
  if (std::string_view(argv[1])=="project") {
    const auto dir=file.parent_path(), root=dir/"project", sub=root/"src";
    const auto outside=dir/"external";
    std::filesystem::create_directories(sub);
    std::filesystem::create_directories(outside);
    std::ofstream(file)<<"needle in an unrelated open tab";
    std::ofstream(outside/"link.txt")<<"needle outside";
    std::ofstream(sub/"link.txt")<<"needle within";
    std::ofstream(root/"top.txt")<<"needle at root";
    std::ofstream(root/".private")<<"needle hidden";
    std::filesystem::create_directory_symlink(outside,root/"outside");
    std::filesystem::create_symlink(file,root/"indirect");
    session->open(file);
    until([&]{return !!session->active();});
    session->review("needle","applied",true);
    check(!session->reviewPlan,"no implicit folder search");
    session->chooseProject(root/"outside");
    until([&]{return !session->project || !session->project->pending;});
    check(!session->project,"symlink root rejected");
    session->chooseProject(root);
    until([&]{return session->project && !session->project->pending;});
    check(session->project->files==std::vector<Path>{sub/"link.txt",root/"top.txt"},"project excludes hidden files and symlink targets");
    session->review("needle","applied",true);
    until([&]{return !session->reviewPlan->pending;});
    check(session->reviewPlan->count==2 && session->applyReview(),"nested files included; unrelated open document excluded");
    check(session->tabs().size()==3 && session->tabs()[1]->buffer->text().read()=="applied within" &&
          load(sub/"link.txt")->text=="needle within" && load(root/"top.txt")->text=="needle at root" &&
          load(outside/"link.txt")->text=="needle outside" && !session->tabs()[0]->modified,"project replacement is drafts only");
    const auto temporary=root/"tmp";
    std::filesystem::create_directory(temporary);
    std::ofstream(temporary/"link.txt")<<"needle in temporary file";
    session->chooseProject(root);
    until([&]{return session->project && !session->project->pending;});
    std::filesystem::rename(temporary,root/"renamed");
    std::filesystem::create_directory_symlink(outside,temporary);
    session->review("needle","applied",true);
    until([&]{return !session->reviewPlan->pending;});
    check(!session->reviewPlan->count && session->reviewPlan->skipped==1,"reject retargeted ancestor before reading");
    for (int i=0;i<515;++i) std::ofstream(root/std::to_string(i))<<"needle";
    session->chooseProject(root);
    until([&]{return session->project && !session->project->pending;});
    check(session->project->limited && session->project->files.size()==512,"bounded project index");
    session->review("needle","applied",true);
    check(!session->reviewPlan,"no partial folder replacement on oversized project");
    bool done=false;
    session->finish=[&]{done=true;};
    if (!session->allowExit()) until([&]{return done;});
    return 0;
  }
  if (std::string_view(argv[1])=="follow") {
    DirectoryWatcher dirs;
    FileWatcher files(dirs);
    const auto work=Path(argv[2])/"work";
    std::filesystem::create_directories(work);
    const auto doc=work/"doc.txt";
    std::ofstream(doc)<<"one\ntwo\nthree\n";
    auto followed=std::make_shared<Session>(Path(argv[2])/"follow-drafts",state,nullptr,&files);
    auto settings=plainText();
    settings.autosave=false;
    followed->setSettings(settings);
    const auto pumpUntil=[&](auto done) {
      until([&]{dirs.processEvents(); dirs.dispatch({},0); return done();});
    };
    const auto replaceWith=[&](const std::string& text) {
      std::ofstream(work/"next")<<text;
      std::filesystem::rename(work/"next",doc);
    };
    // Every look already asked for has answered: the file thread answers in order.
    const auto answered=[&] {
      bool done=false;
      andromeda::runFileOpAsync([]{return true;},[&](bool){done=true;});
      pumpUntil([&]{return done;});
    };
    // Every event before this call has been seen and looked into: a later watch with the same quiet time has fired.
    const auto settled=[&] {
      bool fired=false;
      const auto marker=work/"marker";
      const auto id=files.watch(marker,[&]{fired=true;},FileWatcher::WatchTrigger::Modified,FileWatcher::kQuiet);
      std::ofstream(marker)<<"x";
      pumpUntil([&]{return fired;});
      files.unwatch(id);
      answered();
    };
    followed->open(doc);
    pumpUntil([&]{return !!followed->active();});
    const auto t=followed->active();
    const auto text=[&]{return t->buffer->text().read();};

    t->view={4,7}; // "two"
    replaceWith("zero\none\ntwo\nthree\n");
    pumpUntil([&]{return text()=="zero\none\ntwo\nthree\n";});
    check(t->view==Selection{9,12} && !t->modified && t->conflictPath.empty(),"a clean tab shows the new text, selection kept");
    std::ofstream(doc)<<"zero\none\ntwo\nthree\nfour\n"; // in place
    pumpUntil([&]{return text()=="zero\none\ntwo\nthree\nfour\n";});
    check(t->view==Selection{9,12},"a write into the file keeps the selection too");

    check(t->buffer->replace({0,0},"mine ",t->view),"edit before our own save");
    followed->edit(t);
    followed->write(t,doc,t->original);
    pumpUntil([&]{return !t->saving;});
    const auto saved=t->buffer->revision();
    settled();
    check(t->conflictPath.empty() && t->buffer->revision()==saved && !t->modified && t->explicitlySaved,
          "our own save is not a foreign change");

    std::filesystem::remove(doc);
    replaceWith("replaced\n");
    pumpUntil([&]{return text()=="replaced\n";});
    check(t->conflictPath.empty(),"delete and replace in a moment is a change, not a deletion");

    std::filesystem::remove(doc);
    pumpUntil([&]{return !t->conflictPath.empty();});
    check(!t->external && t->notice==conflictNotice(true) && text()=="replaced\n","a deleted file leaves its text, and says so");
    replaceWith("back\n");
    pumpUntil([&]{return text()=="back\n";});
    check(t->conflictPath.empty() && !t->external && t->notice.empty() && t->autosave==Autosave::Idle,
          "a file that is there again is shown");

    settings.autosave=true;
    followed->setSettings(settings);
    check(t->buffer->replace({0,0},"unsaved ",t->view),"edit");
    followed->edit(t);
    replaceWith("theirs\n"); // before the autosave delay ends
    pumpUntil([&]{return !t->conflictPath.empty();});
    check(text()=="unsaved back\n" && t->modified && t->external && t->notice==conflictNotice(false) &&
          t->autosave==Autosave::Conflict && !t->autosaveTimer.active(),
          "unsaved work stays, the conflict shows and autosave stops");
    settled();
    check(load(doc)->text=="theirs\n","nothing wrote over the other program's file");

    const auto other=work/"closed.txt";
    std::ofstream(other)<<"before";
    followed->open(other);
    pumpUntil([&]{return followed->tabs().size()==2;});
    const auto gone=followed->active();
    answered(); // the look that opening asked for
    std::ofstream(other)<<"after";
    followed->checkFiles();
    followed->close(gone);
    answered();
    check(followed->tabs().size()==1 && gone->buffer->text().read()=="before" && gone->conflictPath.empty(),
          "an answer that comes after the tab closed is dropped");
    bool closed=false;
    followed->finish=[&]{closed=true;};
    if (!followed->allowExit()) pumpUntil([&]{return closed;});
    return 0;
  }
  if (std::string_view(argv[1])=="closes") {
    const auto dir=file.parent_path();
    std::vector<Path> names;
    for (const auto* name : {"a.txt","b.txt","c.txt"}) {
      names.push_back(dir/name);
      std::ofstream(names.back())<<name;
      session->open(names.back());
    }
    until([&]{return session->tabs().size()==3;});
    const auto a=session->tabs()[0], b=session->tabs()[1], c=session->tabs()[2];
    check(a->buffer->replace({0,0},"first ",a->view) && b->buffer->replace({0,0},"second ",b->view),"edit two tabs");
    session->edit(a);
    session->edit(b);
    session->close(a);
    session->close(b);
    until([&]{return session->tabs().size()==1;});
    check(session->tabs().front()==c && !c->modified,"every closed tab leaves, the untouched one stays");
    check(drafts(dir/"drafts").size()==2 && load(names[0])->text=="a.txt" && load(names[1])->text=="b.txt",
          "closing keeps each draft and never writes the file");
    bool done=false;
    session->finish=[&]{done=true;};
    if (!session->allowExit()) until([&]{return done;});
    return 0;
  }
  const std::string_view mode(argv[1]);
  if (mode=="close-cancel" || mode=="close-discard" || mode=="close-save" || mode=="close-window") {
    const auto dir=file.parent_path();
    const auto journals=dir/"drafts";
    Session::Tab asked;
    std::function<void(Session::Answer)> respond;
    Done chosen;
    session->confirm=[&](Session::Tab tab,auto reply){ check(!respond,"one prompt at a time"); asked=std::move(tab); respond=std::move(reply); };
    session->chooseSave=[&](Session::Tab,Done done){ chosen=std::move(done); };
    bool finished=false;
    session->finish=[&]{finished=true;};
    const auto answer=[&](Session::Answer choice) {
      check(bool(respond),"a prompt is waiting");
      auto reply=std::exchange(respond,{});
      asked.reset();
      reply(choice);
    };
    const auto edited=[&](const Path& path,const char* text) {
      session->open(path);
      until([&]{return session->active() && session->active()->path==path;});
      const auto tab=session->active();
      check(tab->buffer->replace({0,0},text,tab->view),"edit the tab");
      session->edit(tab);
      until([&]{return tab->persisted==tab->sequence && !tab->saving;});
      return tab;
    };
    const auto text=[](const Path& path) { return load(path)->text; };

    if (mode=="close-cancel") {
      const auto tab=edited(file,"kept ");
      check(drafts(journals).size()==1,"the edit has a journal");
      session->requestClose(tab);
      check(asked==tab && session->tabs().size()==1,"closing a modified tab asks first");
      answer(Session::Answer::Cancel);
      check(session->tabs().size()==1 && tab->modified && !tab->closePending && drafts(journals).size()==1,
            "Cancel keeps the tab and its draft");
      check(!session->requestExit() && asked==tab && !finished,"closing the window asks too");
      answer(Session::Answer::Cancel);
      check(!finished && session->tabs().size()==1 && drafts(journals).size()==1,"Cancel keeps the window open");
      return 0;
    }
    if (mode=="close-discard") {
      std::ofstream(dir/"next.md")<<"clean";
      const auto tab=edited(file,"dropped ");
      const auto journal=tab->journal;
      session->open(dir/"next.md");
      until([&]{return session->tabs().size()==2;});
      session->requestClose(session->tabs()[1]);
      check(!respond && session->tabs().size()==1,"an unmodified tab closes without asking");
      session->requestClose(tab);
      check(asked==tab,"a modified tab asks");
      answer(Session::Answer::Discard);
      until([&]{return session->tabs().empty() && drafts(journals).empty();});
      check(!std::filesystem::exists(journal) && text(file)=="original","Don't Save removes the draft and leaves the file");
      check(session->allowExit() && state.flush(),"persist the session without the tab");
      return 0;
    }
    if (mode=="close-save") {
      const auto tab=edited(file,"saved ");
      session->requestClose(tab);
      answer(Session::Answer::Save);
      until([&]{return session->tabs().empty() && drafts(journals).empty();});
      check(text(file)=="saved original","Save writes the file, then closes the tab and drops its draft");

      session->create();
      const auto draft=session->active();
      check(draft->buffer->replace({0,0},"untitled",draft->view),"type into a new draft");
      session->edit(draft);
      until([&]{return draft->persisted==draft->sequence && !draft->saving;});
      session->requestClose(draft);
      answer(Session::Answer::Save);
      check(bool(chosen) && session->tabs().size()==1,"an untitled draft asks for a file");
      std::exchange(chosen,{})(false);
      check(session->tabs().size()==1 && draft->modified,"a cancelled chooser keeps the tab");

      session->requestClose(draft);
      answer(Session::Answer::Save);
      session->write(draft,dir/"missing"/"x.txt",std::nullopt,true,std::exchange(chosen,{}));
      until([&]{return !draft->saving;});
      check(session->tabs().size()==1 && draft->modified && !draft->closePending && (!draft->notice.empty() || !draft->conflictPath.empty()),"a failed save keeps the tab");

      session->requestClose(draft);
      answer(Session::Answer::Save);
      session->write(draft,dir/"new.txt",std::nullopt,true,std::exchange(chosen,{}));
      until([&]{return session->tabs().empty();});
      check(text(dir/"new.txt")=="untitled","the chosen file is written before the tab closes");
      until([&]{return drafts(journals).empty();});
      return 0;
    }
    std::ofstream(dir/"b.txt")<<"bee";
    const auto first=edited(file,"one ");
    const auto second=edited(dir/"b.txt","two ");
    check(!session->requestExit() && asked==first,"the window asks about each modified tab in order");
    answer(Session::Answer::Discard);
    check(asked==second && !finished,"the next modified tab asks after an answer");
    answer(Session::Answer::Save);
    until([&]{return finished;});
    check(text(file)=="original" && text(dir/"b.txt")=="two bee","the window closes once every answer is given");
    until([&]{return drafts(journals).empty();});
    return 0;
  }
  if (mode=="discarded" || mode=="kept") {
    bool restored=false;
    session->redraw=[&]{restored=true;};
    session->restore();
    until([&]{return restored;});
    if (mode=="discarded") {
      check(session->tabs().empty() && drafts(file.parent_path()/"drafts").empty(),"a discarded draft does not come back");
      return 0;
    }
    check(session->tabs().size()==1 && session->tabs()[0]->modified &&
          session->tabs()[0]->buffer->text().read()=="kept original","a kept draft comes back");
    return 0;
  }
  if (std::string_view(argv[1])=="unreadable") {
    if (::geteuid()==0) return 0;
    const auto root=file.parent_path()/"guarded", locked=root/"locked";
    std::filesystem::create_directories(locked);
    std::filesystem::create_directories(root/"z");
    std::ofstream(root/"open.txt")<<"open";
    std::ofstream(root/"z"/"ok.txt")<<"ok";
    std::ofstream(locked/"secret.txt")<<"secret";
    std::filesystem::permissions(locked,std::filesystem::perms::none);
    session->chooseProject(root);
    until([&]{return !session->project || !session->project->pending;});
    std::filesystem::permissions(locked,std::filesystem::perms::owner_all);
    check(session->project && session->project->limited &&
          session->project->files==std::vector<Path>{root/"open.txt",root/"z"/"ok.txt"},
          "an unreadable subfolder is skipped and marks the index partial");
    return 0;
  }
  if (std::string_view(argv[1])=="save-views") {
    session->open(file);
    until([&]{return !!session->active();});
    const auto first=session->active();
    first->view={5,2};
    first->viewport=desk::text::Viewport{0,94};
    first->split=first->secondary=true;
    first->other={7,8};
    first->otherViewport=desk::text::Viewport{1,32};
    session->setLanguage(first,"Python");
    session->open(file.parent_path()/"next.md");
    until([&]{return session->tabs().size()==2;});
    session->active()->view={6,6};
    session->focus(first);
    check(session->allowExit() && state.flush(),"save clean session on exit");
    return 0;
  }
  if (std::string_view(argv[1])=="restore-views") {
    session->restore();
    until([&]{return session->tabs().size()==2;});
    const auto first=session->tabs().front();
    check(session->active()==first && first->path==file && first->view==Selection{5,2},"preserve active saved tab order and reverse selection");
    check(first->split && first->secondary && first->other==Selection{7,8} &&
          first->viewport==desk::text::Viewport{0,94} && first->otherViewport==desk::text::Viewport{1,32},
          "independent split focus, selections and viewports");
    until([&]{return first->symbolVersion==first->buffer->revision();});
    check(first->language=="Python" && first->symbols.size()==1 && first->symbols[0].first=="class A:",
          "restored language outlines the restored tab");
    const auto second=session->tabs()[1];
    check(second->view==Selection{} && !second->modified && second->buffer->text().read()=="new" &&
          !second->notice.empty(),"load latest disk bytes instead of stale selection for changed file");
    check(drafts(file.parent_path()/"drafts").empty(),"clean session metadata is not a text autosave");
    return 0;
  }
  if (std::string_view(argv[1])=="restore-open") {
    session->open(file);
    until([&]{return !!session->active();});
    const auto opened=session->active();
    session->restore();
    until([&]{return session->tabs().size()>=2;});
    check(session->tabs().size()==2 && std::ranges::count(session->tabs(),opened)==1 && session->active()==opened,
          "a file opened while the session restores keeps one tab");
    session->setLanguage(opened,"Python");
    check(opened->buffer->replace({0,0},"\n",opened->view),"edit before save");
    session->edit(opened);
    bool saved=false;
    session->write(opened,file,opened->original,false,[&](bool ok){ saved=ok; });
    until([&]{return saved && opened->symbolVersion==opened->buffer->revision();});
    check(opened->language=="Python" && opened->symbols.size()==1,"a save keeps the picked language");
    return 0;
  }
  if (std::string_view(argv[1])=="edit") {
    session->open(file);
    until([&]{return !!session->active();});
    const auto t=session->active();
    desk::text::DocumentInput input(t->buffer,{8,8});
    t->split=t->secondary=true;
    t->view={6,2};
    input.onEdit([&]{ t->other=input.selection(); session->edit(t); });
    input.textInputApplyEdit({.commitText="\n你好",.hasCommitText=true});
    check(t->modified && t->persisted!=t->sequence,"edit not marked safe before acknowledgement");
    until([&]{ return t->saving; });
    check(state.flush(),"stale metadata persisted before final edit");
    input.textInputApplyEdit({.commitText="!",.hasCommitText=true});
    until([&]{ return !t->saving && t->modified && !t->failed && t->persisted==t->sequence; });
    std::puts("checkpoint");
    std::fflush(stdout);
    for (;;) std::this_thread::sleep_for(1s);
  }
  if (std::string_view(argv[1])=="autosave") {
    const auto work=Path(argv[2])/"work";
    std::filesystem::create_directories(work);
    const auto doc=work/"doc.txt";
    std::ofstream(doc)<<"original";
    EditorSettings settings;
    settings.autosave=true;
    settings.trimTrailing=true;
    session->setSettings(settings);
    const auto mixed=work/"mixed.txt";
    std::ofstream(mixed,std::ios::binary)<<"a \r\nb\t\nc";
    session->open(mixed);
    until([&]{return !!session->active();});
    const auto m=session->active();
    check(m->ending=="Mixed" && m->buffer->replace({0,0},"x",m->view),"edit a file of mixed endings");
    session->edit(m);
    session->write(m,mixed,m->original);
    until([&]{return !m->saving;});
    std::ifstream saved(mixed,std::ios::binary);
    check(std::string(std::istreambuf_iterator<char>(saved),{})=="xa\r\nb\nc\n","a save trims a file of mixed endings and keeps each ending");
    session->close(m);
    until([&]{return session->tabs().empty();});
    session->open(doc);
    until([&]{return !!session->active();});
    const auto t=session->active();
    const auto retype=[&](const std::string& text) {
      check(t->buffer->replace({0,t->buffer->text().size()},text,t->view),"replace the text");
      session->edit(t);
    };
    const auto settled=[&]{return t->autosave==Autosave::Idle && !t->saving && !t->modified;};
    const auto onDisk=[&]{return load(doc)->text;};

    retype("edited  ");
    check(t->autosave==Autosave::Armed && t->autosaveTimer.active(),"an edit arms the timer");
    check(onDisk()=="original","nothing is written before the timer runs");
    until(settled);
    check(onDisk()=="edited  " && t->buffer->text().read()=="edited  ","autosave leaves the typed text untransformed");

    int prompted=0;
    session->conflict=[&](Session::Tab, Path, std::optional<Version>) { ++prompted; };
    session->create();
    const auto front=session->active();
    retype("second");
    std::ofstream(doc)<<"external";
    until([&]{return t->autosave==Autosave::Conflict && !t->saving;});
    check(onDisk()=="external" && !t->conflictPath.empty() && t->modified,"a changed file is never overwritten by autosave");
    check(session->active()==front && prompted==0 && t->notice==conflictNotice(false),
          "a conflict in a background tab keeps the focused tab and waits in its banner");
    session->close(front);
    until([&]{return session->tabs().size()==1;});
    session->focus(t);
    t->notice.clear();
    const auto caption=[&]{ return t->attention(session->settings().autosave); };
    check(caption()=="Autosave paused","the caption says autosave waits once the conflict band is dismissed");
    settings.autosave=false;
    session->setSettings(settings);
    check(t->autosave==Autosave::Conflict && caption()!="Autosave paused",
          "with autosave off the caption does not say it is paused");
    settings.autosave=true;
    session->setSettings(settings);
    check(caption()=="Autosave paused" && !t->autosaveTimer.active(),"turning autosave back on stays paused");
    retype("third");
    check(t->autosave==Autosave::Conflict && !t->autosaveTimer.active(),"an edit in conflict does not arm");
    session->write(t,doc,t->external);
    until([&]{return !t->saving;});
    check(settled() && t->conflictPath.empty() && onDisk()=="third\n","the user's choice leaves the conflict");

    retype("fourth");
    until([&]{return t->persisted==t->sequence && !t->saving;});
    check(t->autosave==Autosave::Armed,"the draft checkpoint comes before the autosave");
    const auto timeout=std::chrono::steady_clock::now()+8s;
    while (t->autosave!=Autosave::Writing) {
      check(std::chrono::steady_clock::now()<timeout,"autosave never started");
      TimerManager::instance().tick();
      std::this_thread::sleep_for(2ms);
    }
    retype("fourth, then more");
    check(t->autosave==Autosave::Writing && t->writing && !t->autosaveTimer.active(),"an edit while writing waits for the write");
    until(settled);
    check(onDisk()=="fourth, then more","the edit made while writing is written too");

    if (geteuid()!=0) {
      std::filesystem::permissions(work,std::filesystem::perms::owner_read|std::filesystem::perms::owner_exec);
      retype("unwritable");
      until([&]{return t->autosave==Autosave::Failed && !t->saving;});
      check(t->modified && !t->notice.empty() && onDisk()=="fourth, then more","a failed write keeps the draft and says so");
      std::filesystem::permissions(work,std::filesystem::perms::owner_all);
      retype("writable again");
      check(t->autosave==Autosave::Armed,"the next edit re-arms after a failure");
      until(settled);
      check(onDisk()=="writable again","autosave retries on the next edit");
    }

    retype("off soon");
    check(t->autosave==Autosave::Armed,"armed before the setting changes");
    settings.autosave=false;
    session->setSettings(settings);
    check(t->autosave==Autosave::Idle && !t->autosaveTimer.active(),"turning the setting off disarms");
    settings.autosave=true;
    session->setSettings(settings);
    check(t->autosave==Autosave::Armed,"turning it on arms tabs with unsaved edits");

    session->create();
    const auto draft=session->active();
    check(draft!=t && draft->buffer->replace({},"untitled",draft->view),"populate an untitled draft");
    session->edit(draft);
    check(draft->autosave==Autosave::Idle && !draft->autosaveTimer.active(),"an untitled draft is never autosaved");

    session->prompting(t,true);
    check(t->autosave==Autosave::Idle && !t->autosaveTimer.active(),"an open prompt disarms");
    retype("while asking");
    check(t->autosave==Autosave::Idle,"no autosave while a prompt is open");
    session->prompting(t,false);
    check(t->autosave==Autosave::Armed,"closing the prompt re-arms a tab with unsaved edits");

    const auto before=onDisk();
    session->close(t);
    check(t->autosave==Autosave::Idle && !t->autosaveTimer.active(),"closing a tab leaves no live timer");
    until([&]{return session->tabs().size()==1;});
    check(onDisk()==before,"closing does not write the file");
    bool closed=false;
    session->finish=[&]{closed=true;};
    if (!session->allowExit()) until([&]{return closed;});
    check(!draft->autosaveTimer.active(),"leaving the app leaves no live timer");
    return 0;
  }
  if (std::string_view(argv[1])=="conflict") {
    session->open(file);
    until([&]{return !!session->active();});
    const auto t=session->active();
    check(t->buffer->replace({0,8},"edited",t->view),"edit the first file");
    session->edit(t);
    const auto adjacent=file.parent_path()/"other.txt";
    std::ofstream(adjacent)<<"edited sample";
    session->review("edited","proposed",false);
    until([&]{return !session->reviewPlan->pending;});
    check(session->reviewPlan->files.size()==1,"scope: open buffers only");
    session->chooseProject(file.parent_path());
    until([&]{return session->project && !session->project->pending;});
    session->review("edited","proposed",true);
    until([&]{return !session->reviewPlan->pending;});
    check(session->reviewPlan->count==2,"folder includes unsaved buffer and unopened sibling");
    check(t->buffer->replace({6,6},"!",t->view),"change after preview");
    session->edit(t);
    check(!session->applyReview() && session->tabs().size()==1,"reject stale preview before mutating documents");
    session->review("edited","proposed",true);
    until([&]{return !session->reviewPlan->pending;});
    check(session->applyReview() && session->tabs().size()==2,"apply approved search scope to drafts");
    check(t->buffer->text().read()=="proposed!" && session->tabs()[1]->buffer->text().read()=="proposed sample" &&
        load(file)->text=="original" && load(adjacent)->text=="edited sample","no search writes to disk");
    std::ofstream(file)<<"newer disk version";
    session->write(t,file,t->original);
    until([&]{return !t->saving;});
    check(t->external.has_value() && load(file)->text=="newer disk version","no silent overwrite");
    session->compare(t);
    until([&]{return !!t->comparison;});
    check(t->comparison->text().read()=="newer disk version" && t->buffer->text().read()=="proposed!",
          "keep both versions to compare");
    const auto approved=t->external;
    std::ofstream(file)<<"changed again";
    session->write(t,file,approved);
    until([&]{return !t->saving;});
    check(t->external!=approved && !t->comparison && load(file)->text=="changed again","recheck even after approval");
    std::filesystem::remove(file);
    session->write(t,file,t->original);
    until([&]{return !t->saving;});
    check(!t->external && t->conflictPath==file && !std::filesystem::exists(file),"deleted files stay deleted");
    session->saveChosen(t,file);
    until([&]{return !t->saving;});
    check(!t->modified && t->conflictPath.empty() && load(file)->text=="proposed!",
          "Save as with the deleted file's own name recreates it");
    bool closed=false;
    session->finish=[&]{closed=true;};
    if (!session->allowExit()) until([&]{return closed;});
    return 0;
  }
  session->restore();
  until([&]{return !!session->active();});
  const auto t=session->active();
  check(t->path==file && t->modified && !t->failed && t->persisted==t->sequence && t->view==Selection{6,2} &&
        t->secondary && t->split && t->other==Selection{16,16},
        "newer journal, not stale app metadata, owns both selections and split focus");
  check(t->buffer->text().read()=="original\n你好!","latest revision survived");
  check(load(file)->text=="original","disk file untouched");
  bool finished=false;
  session->finish=[&]{ finished=true; };
  check(t->buffer->replace({16,16},"?",t->other),"edit during recovery");
  session->edit(t);
  check(!session->allowExit(),"close waits on a pending draft");
  until([&]{return finished;});
  check(recover(t->journal)->text.read()=="original\n你好!?","close flushed latest edit");
}
