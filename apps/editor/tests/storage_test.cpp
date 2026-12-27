#include "languages.h"
#include "search.h"
#include "storage.h"

#include <grp.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fstream>

using namespace editor;

namespace {
  // Takes the place of fsync(2) in this process: the tests see what is on disk at each sync, and can refuse it.
  std::function<int(const Path&)> onSync;
}

extern "C" int fsync(int fd) {
  if (!onSync) return 0;
  std::error_code ec;
  const int error=onSync(std::filesystem::read_symlink("/proc/self/fd/"+std::to_string(fd),ec));
  errno=error;
  return error ? -1 : 0;
}

namespace {
  void check(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", what);
      std::exit(1);
    }
  }

  void files(const Path& dir) {
    const auto path = dir / "file.txt";
    const std::string original = "\xef\xbb\xbf" "one\r\n你好\r\n";
    std::ofstream(path) << original;
    using Perms=std::filesystem::perms;
    constexpr auto mode=Perms::owner_read|Perms::owner_write|Perms::owner_exec|Perms::group_read;
    std::filesystem::permissions(path,mode);
    const auto loaded = load(path);
    check(loaded && loaded->bom && loaded->ending == "CRLF" && loaded->text == "one\n你好\n", "open BOM + CRLF");
    const Draft draft{path, loaded->version, {4,10}, Snapshot("one\n你好\n!"), true, "CRLF"};
    const auto id = draftPath(dir / "drafts");
    check(id != draftPath(dir / "drafts") && checkpoint(id, draft), "separate drafts");
    const auto restored = recover(id);
    check(restored && restored->text.read() == "one\n你好\n!" && restored->selection == draft.selection &&
          restored->original == loaded->version && restored->path == path, "recover text, selection and version");
    check(load(path)->text == loaded->text, "autosave never changes original");
    check(drafts(id.parent_path()) == std::vector<Path>{id}, "discover drafts");
    const auto changed = save(path, draft, draft.original);
    check(changed && changed->bytes == original.size()+1 && load(path)->text == draft.text.read(), "roundtrip");
    check(std::filesystem::status(path).permissions()==mode,"save preserves executable and group modes");
    std::ofstream(path) << "external";
    const auto conflict = save(path, draft, *changed);
    check(!conflict && conflict.error() == Failure::Changed && load(path)->text == "external", "stale etag");
    check(!save(path, draft, std::nullopt), "save as no clobber");
    std::filesystem::remove(path);
    const auto missing = save(path, draft, *changed);
    check(!missing && missing.error() == Failure::Missing && !std::filesystem::exists(path), "no silent recreation");
    check(save(path, draft, std::nullopt).has_value(), "explicit create");
    std::ofstream(id, std::ios::app) << "partial";
    check(!recover(id), "reject damaged draft");
    std::ofstream(path) << "bad\xff";
    check(!load(path), "reject invalid text");
    check(!checkpoint(path / "no", draft), "write failure reported");
  }

  void encodings(const Path& dir) {
    const auto file=dir/"unicode.txt";
    const std::string source="A你好🙂\r\n";
    for (auto codec : {Encoding::Utf16LE,Encoding::Utf16BE}) {
      const std::string wire=codec==Encoding::Utf16LE ?
          std::string("\xff\xfe\x41\0\x60\x4f\x7d\x59\x3d\xd8\x42\xde\r\0\n\0",16) :
          std::string("\xfe\xff\0\x41\x4f\x60\x59\x7d\xd8\x3d\xde\x42\0\r\0\n",16);
      std::ofstream(file,std::ios::binary)<<wire;
      const auto data=load(file);
      check(data && data->text=="A你好🙂\n" && data->bom && data->encoding==codec &&
            data->ending=="CRLF" && version(file)==data->version,"decode marked UTF-16 and retain raw version");
      Draft draft{file,data->version,{1,7},Snapshot(data->text),true,data->ending};
      draft.encoding=codec;
      const auto id=draftPath(dir/"drafts");
      check(checkpoint(id,draft) && recover(id)->encoding==codec,"UTF-16 survives recovery");
      check(save(file,*recover(id),data->version).has_value(),"save decoded text");
      std::ifstream stream(file,std::ios::binary);
      check(std::string(std::istreambuf_iterator<char>(stream),{})==wire,"exact UTF-16 output including surrogate pair");
      draft.encoding=Encoding::Utf8;
      draft.bom=false;
      check(save(file,draft,*version(file)).has_value() && *version(file)==load(file)->version,"explicit UTF-8 conversion");
      std::ifstream plain(file,std::ios::binary);
      check(std::string(std::istreambuf_iterator<char>(plain),{})==source,"UTF-8 conversion preserves line endings");
    }
    for (const auto& bad : {std::string("\xff\xfe\x41",3), std::string("\xfe\xff\xd8\0",4),
                            std::string("\xff\xfe\0\0",4), std::string("\0\x41\0\x42",4)}) {
      std::ofstream(file,std::ios::binary)<<bad;
      check(!load(file),"reject odd UTF-16, unpaired surrogate, NUL or unmarked binary");
    }
  }

  void roundTrip(const Path& dir) {
    const auto file=dir/"wire.txt";
    for (const std::string body : {"","one","one\n","one\n\n","one\rtwo","one\rtwo\r","one\r\n","a\nb\rc\r\n","\n\r","🙂\r\n你好"}) {
      for (const bool bom : {false,true}) {
        const auto raw=(bom ? "\xef\xbb\xbf" : "") + body;
        std::ofstream(file,std::ios::binary)<<raw;
        const auto loaded=load(file);
        check(loaded && loaded->bom==bom,"decode UTF-8 fixture");
        Draft draft{file,loaded->version,{},Snapshot(loaded->text),bom,loaded->ending};
        check(save(file,draft,loaded->version).has_value(),"save UTF-8 fixture");
        std::ifstream stream(file,std::ios::binary);
        check(std::string(std::istreambuf_iterator<char>(stream),{})==raw,"exact endings, BOM and missing final newline");
      }
    }
    for (const std::string bytes : {"\xef\xbb", "\xc3(", "\xff\x80", "\x80", "\x7f" "ELF\x01\x02"}) {
      std::ofstream(file,std::ios::binary)<<bytes;
      check(!load(file),"reject unsupported or binary input");
    }
    std::ofstream(file)<<"original";
    auto prior=*version(file);
    for (const std::string eol:{"CRLF","CR","LF"}) {
      const std::string sep=eol=="CRLF" ? "\r\n" : eol=="CR" ? "\r" : "\n";
      const Draft pasted{file,prior,{},Snapshot("pasted\r\nagain\nend"),false,eol};
      const auto saved=save(file,pasted,prior);
      check(saved.has_value(),"clipboard text saved");
      std::ifstream readback(file,std::ios::binary);
      check(std::string(std::istreambuf_iterator<char>(readback),{})=="pasted"+sep+"again"+sep+"end","pasted CRLF never creates a doubled CR");
      prior=*saved;
    }
    Draft draft{file,prior,{},Snapshot("new\n"),false,"bogus"};
    check(!save(file,draft,prior) && version(file)==prior,"invalid line-ending policy cannot touch the file");
    draft.ending="LF";
    draft.encoding=static_cast<Encoding>(7);
    check(!save(file,draft,prior) && version(file)==prior,"unsupported encoding is not UTF-16BE");
  }

  void publication(const Path& dir) {
    const auto target=dir/"race.txt", staging=dir/"staged.txt";
    std::ofstream(target)<<"old";
    const auto stamp=std::filesystem::last_write_time(target);
    const auto original=*version(target);
    std::ofstream(staging)<<"ours";
    const auto prepared=*version(staging);
    // Deterministic race: after preflight an external writer replaces bytes in place while
    // preserving the timestamp, size and file ID. Only the content digest distinguishes it.
    std::ofstream(target)<<"new";
    std::filesystem::last_write_time(target,stamp);
    const auto late=*version(target);
    check(original.tag==late.tag && original.bytes==late.bytes && original.identity==late.identity &&
          original.digest!=late.digest,"same-size and same-time edit is still detectable");
    const auto changed=publish(target,staging,prepared,original);
    check(!changed && changed.error()==Failure::Changed && load(target)->text=="new" && load(staging)->text=="ours",
          "a late external edit is restored; both files survive");
    std::filesystem::remove(target);
    check(!publish(target,staging,prepared,original) && !std::filesystem::exists(target) &&
          load(staging)->text=="ours","late delete never recreates the target");
    std::ofstream(target)<<"created elsewhere";
    check(!publish(target,staging,prepared,std::nullopt) && load(target)->text=="created elsewhere",
          "save-as never clobbers a late competing creator");
    const auto prior=*version(target);
    std::ofstream(staging)<<"changed staging";
    check(!publish(target,staging,prepared,prior) && load(target)->text=="created elsewhere",
          "an unowned staging file isn't published");
    const auto linked=dir/"alias.txt";
    std::filesystem::create_hard_link(target,linked);
    check(load(target)->readOnly && !save(target,Draft{.text=Snapshot("unsafe")},prior) &&
          load(linked)->text=="created elsewhere","never split hard links with an implicit replace");
  }

  unsigned mode(const Path& path) {
    struct stat info {};
    check(::stat(path.c_str(),&info)==0,"stat");
    return info.st_mode&07777U;
  }

  void created(const Path& dir) {
    const auto old=::umask(022);
    const auto file=dir/"fresh.txt";
    check(save(file,Draft{.text=Snapshot("new")},std::nullopt).has_value(),"create a new file");
    ::umask(old);
    check(mode(file)==0644U,"a new file gets the umask default, not the draft's private mode");
  }

  void links(const Path& dir) {
    const auto target=dir/"real.txt", link=dir/"alias-link.txt";
    std::ofstream(target)<<"one";
    std::filesystem::create_symlink(target.filename(),link);
    const auto data=load(link);
    check(data && data->text=="one" && !data->readOnly,"a symbolic link opens as its target");
    const auto saved=save(link,Draft{.text=Snapshot("two")},data->version);
    check(saved.has_value() && std::filesystem::is_symlink(link) && load(target)->text=="two" &&
          load(link)->version==*saved,"saving through a link updates the target and keeps the link");
    const auto dangling=dir/"dangling.txt";
    std::filesystem::create_symlink("nowhere.txt",dangling);
    check(!load(dangling) && !save(dangling,Draft{.text=Snapshot("x")},std::nullopt) &&
          !std::filesystem::exists(dir/"nowhere.txt"),"a dangling link fails instead of creating its target");
  }

  void keepsGroup(const Path& dir) {
    std::vector<gid_t> groups(static_cast<std::size_t>(std::max(0,::getgroups(0,nullptr))));
    const auto count=::getgroups(static_cast<int>(groups.size()),groups.data());
    groups.resize(static_cast<std::size_t>(std::max(0,count)));
    const auto other=std::ranges::find_if(groups,[](gid_t g){return g!=::getegid();});
    if (other==groups.end()) return;
    const auto file=dir/"grouped.txt";
    std::ofstream(file)<<"one";
    check(::chown(file.c_str(),static_cast<uid_t>(-1),*other)==0,"give the file a supplementary group");
    const auto saved=save(file,Draft{.text=Snapshot("two")},*version(file));
    struct stat info {};
    check(saved.has_value() && ::stat(file.c_str(),&info)==0 && info.st_gid==*other,
          "a save keeps the file's group when it differs from the process group");
  }

  void overwrite(const Path& dir) {
    const auto file=dir/"picked.txt";
    std::ofstream(file)<<"old";
    const Draft draft{.text=Snapshot("replacement")};
    check(!save(file,draft,std::nullopt),"an implicit save never replaces a file");
    check(saveAs(file,draft).has_value() && load(file)->text=="replacement","a confirmed Save as replaces an existing file");
    const auto fresh=dir/"picked-new.txt";
    check(saveAs(fresh,draft).has_value() && load(fresh)->text=="replacement","a confirmed Save as still creates");
  }

  // A power cut can land between any two steps of a save. What a step removes must already be on disk elsewhere.
  void powerLoss(const Path& dir) {
    const auto folder=dir/"power";
    std::filesystem::create_directory(folder);
    const auto file=folder/"doc.txt";
    const auto read=[](const Path& path) {
      std::ifstream stream(path);
      return std::string(std::istreambuf_iterator<char>(stream),{});
    };
    const auto holds=[&](std::string_view text) {
      return std::ranges::any_of(std::filesystem::directory_iterator(folder),
                                 [&](const auto& e){ return read(e.path())==text; });
    };
    const auto entries=[&] { return std::ranges::distance(std::filesystem::directory_iterator(folder)); };
    const auto write=[&](std::string_view text) { std::ofstream(file)<<text; return *version(file); };
    const Draft draft{.text=Snapshot("typed")};

    auto prior=write("before");
    std::vector<std::string> steps;
    onSync=[&](const Path& path) {
      if (path==folder) steps.push_back("folder:"+read(file)+(holds("before") ? "+before" : ""));
      else steps.push_back("bytes:"+read(path)+"/"+read(file));
      return 0;
    };
    check(save(file,draft,prior).has_value(),"save an open file");
    check(steps==std::vector<std::string>{"bytes:typed/before","folder:typed+before"},
          "the new text is on disk before it takes the name, the name before the old text goes");
    check(entries()==1 && read(file)=="typed","nothing is left beside the file");

    std::filesystem::remove(file);
    steps.clear();
    check(save(file,draft,std::nullopt).has_value() && steps==std::vector<std::string>{"bytes:typed/","folder:typed"},
          "a new file is on disk before the save reports it");

    prior=write("before");
    onSync=[&](const Path& path) { return path==folder ? 0 : EIO; };
    const auto refused=save(file,draft,prior);
    check(!refused && refused.error()==Failure::IO && read(file)=="before" && entries()==1,
          "bytes the disk did not take never replace the file");
    onSync=[&](const Path& path) { return path==folder ? EIO : 0; };
    Path retained;
    const auto unsure=save(file,draft,prior,&retained);
    check(!unsure && unsure.error()==Failure::Retained && read(file)=="typed" && read(retained)=="before",
          "both texts stay when the name may not be on disk");
    std::filesystem::remove(retained);

    prior=write("before");
    onSync=[](const Path&) { return EINVAL; };
    check(save(file,draft,prior).has_value() && read(file)=="typed" && entries()==1,
          "a file system without sync still saves");

    const auto id=draftPath(folder/"drafts");
    steps.clear();
    onSync=[&](const Path& path) {
      steps.push_back(path==id.parent_path() ? "folder" : recover(id) ? "bytes, old draft" : "bytes, no draft");
      return 0;
    };
    check(checkpoint(id,draft) && checkpoint(id,draft) &&
          steps==std::vector<std::string>{"bytes, no draft","folder","bytes, old draft"},
          "a draft is on disk before it replaces the last one, and a first draft keeps its name");
    onSync=[](const Path&) { return EIO; };
    check(!checkpoint(id,Draft{.text=Snapshot("later")}) && recover(id)->text.read()=="typed",
          "a draft the disk did not take leaves the last one");
    onSync=nullptr;
  }

  std::string filler(std::size_t bytes) {
    std::string text;
    text.reserve(bytes+80);
    while (text.size()<bytes) text+="abcdefghijklmnopqrstuvwxyz0123456789 abcdefghijklmnopqrstuvwxyz0123456789 abc\n";
    return text;
  }

  void searching(const Path&) {
    const Stop never=[]{ return false; };
    const Pattern needle{"needle",false};
    auto found=[&](const Snapshot& text,Selection from,bool reverse,bool includeSelected=false,const Pattern& p={"needle",false}) {
      return findNext(text,p,from,reverse,includeSelected,never);
    };
    std::string body=filler(5U<<20);
    const auto first=body.size()/8, second=body.size()/2, third=body.size()-200;
    for (const auto at : {first,second,third}) body.replace(at,6,"needle");
    const Snapshot text(body);
    const Selection one{first,first+6}, two{second,second+6}, three{third,third+6};
    check(found(text,{0,0},false).range==one,"forward finds the first match");
    check(found(text,one,false).range==two && found(text,two,false).range==three,"forward steps to the next match");
    check(found(text,three,false).range==one,"forward wraps to the first match");
    check(found(text,one,false,true).range==one && found(text,{first+1,first+1},false,true).range==two,
          "replace mode takes the selected match, then the next");
    check(found(text,three,true).range==two && found(text,one,true).range==three,"reverse steps back and wraps");
    check(found(text,{0,0},true).range==three,"reverse from the top wraps to the last match");
    check(found(text,{0,0},false,false,{"absent",false}).state==Found::None,"no matches");
    check(found(text,{0,0},false,false,{"NEEDLE",true}).range==one,"case-insensitive");
    check(found(text,{0,0},false,false,{"ne{2}dle",false}).range==one,"regular expression");

    std::string line(3U<<20,'a');
    const std::size_t seam=1U<<20;
    line.replace(seam-3,6,"needle");
    const Snapshot straddle(line);
    check(found(straddle,{0,0},false).range==Selection{seam-3,seam+3},"a match across a chunk seam is found");
    check(found(straddle,{0,0},true).range==Selection{seam-3,seam+3},"a match across a chunk seam is found backwards");

    const auto all=findAll(text,needle,10,never);
    check(all.state==Found::Hit && all.ranges==std::vector<Selection>{one,two,three},"all matches in order");
    check(ordinal(all.ranges,two)==2 && ordinal(all.ranges,{two.end(),two.start()})==2,"the selected match has its place");
    check(ordinal(all.ranges,{second,second+5})==0 && ordinal(all.ranges,{0,0})==0 && ordinal({},one)==0,
          "a selection that is no match has none");
    std::string rows;
    for (int i=0;i<1000;++i) rows+=i%100==0 ? "needle needle\n" : "hay\n";
    const Snapshot tall(rows);
    const auto marks=scrollMarks(tall,findAll(tall,needle,100,never).ranges);
    check(marks.size()==10 && marks.front()==0.0F && marks[5]>0.49F && marks[5]<0.51F,"one scrollbar mark for the matches of a line");
    std::string many=filler(2U<<20);
    for (std::size_t i=1;i<=8;++i) many.replace(i*200'000,6,"needle");
    const auto limited=findAll(Snapshot(many),needle,5,never);
    check(limited.state==Found::Hit && limited.ranges.size()==6,"collection stops one past the limit");

    std::string huge=filler(20U<<20);
    huge.replace(100,6,"needle");
    std::size_t polls=0;
    const auto early=findNext(Snapshot(huge),needle,{0,0},false,false,[&]{ ++polls; return false; });
    check(early.range==Selection{100,106} && polls<=2,"a match near the caret costs one chunk, not the document");
    check(findNext(text,needle,{0,0},false,false,[]{ return true; }).state==Found::Stopped &&
          findAll(text,needle,10,[]{ return true; }).state==Found::Stopped,"a stopped search says so");
  }

  void largeFile(const Path& dir) {
    const auto path = dir / "large.log";
    {
      std::ofstream out(path);
      out << std::string(kChunkBytes - 1, 'a') << "🙂" << std::string(kChunkBytes, 'b');
      out.seekp(2'000'000'000 - 16);
      out << "0123456789ABCDEF";
    }
    const auto a = load(path);
    const auto b = load(path, 1);
    check(a && b && a->large() && a->readOnly && a->text.ends_with("🙂") &&
          b->offset == a->text.size() && b->text.front() == 'b', "aligned large file chunks");
    check(!load(path, 200), "chunk bounds");
    const auto part=load(path,1,kChunkBytes+1);
    check(part && part->offset==0 && part->cursor==kChunkBytes-1 &&
          part->text.substr(part->cursor)=="🙂","a continuation byte selects its scalar in the prior chunk");
    const auto precise=load(path,1,kChunkBytes+812);
    check(precise && precise->cursor==809 && precise->offset+precise->cursor==kChunkBytes+812,
          "seek accounts for leading UTF-8 continuation bytes");
    check(!load(path,1,2'000'000'000),"reject offset at EOF");
    {
      std::ofstream out(path,std::ios::binary);
      out<<"\xef\xbb\xbf" "A\r\n🙂"<<std::string(kChunkBytes-11,'z')<<"\r\n"<<std::string(kChunkBytes,'b');
      out.seekp(150'000'000);out<<"z";
    }
    const auto firstLine=load(path,0,8);
    check(firstLine && firstLine->cursor==2 && firstLine->text.substr(2,4)=="🙂","seek accounts for BOM, CRLF, and UTF-8");
    const auto across=load(path,1,kChunkBytes);
    check(across && across->offset==0 && across->cursor==across->text.size()-1 &&
          across->text[across->cursor]=='\n',"boundary CRLF is one displayed newline");
    const auto after=load(path,1,kChunkBytes+1);
    check(after && after->offset==kChunkBytes+1 && !after->cursor && after->text.front()=='b',
          "next chunk does not duplicate the line break");
  }
}

int main() {
  const auto dir = draftPath(std::filesystem::temp_directory_path());
  check(std::filesystem::create_directory(dir), "temporary directory");
  files(dir);
  publication(dir);
  created(dir);
  links(dir);
  keepsGroup(dir);
  overwrite(dir);
  powerLoss(dir);
  searching(dir);
  encodings(dir);
  roundTrip(dir);
  largeFile(dir);
  std::filesystem::remove_all(dir);
}
