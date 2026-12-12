#include "storage.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>

using namespace editor;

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
  encodings(dir);
  roundTrip(dir);
  largeFile(dir);
  std::filesystem::remove_all(dir);
}
