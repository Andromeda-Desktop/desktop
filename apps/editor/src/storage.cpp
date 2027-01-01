#include "storage.h"

#include "protocols/async_file_writer.h"

#include <array>
#include <fstream>
#include <gio/gio.h>
#include <nlohmann/json.hpp>

namespace editor {
  namespace {
    using File = std::unique_ptr<GFile, decltype(&g_object_unref)>;
    using Info = std::unique_ptr<GFileInfo, decltype(&g_object_unref)>;
    using Str = std::unique_ptr<gchar, decltype(&g_free)>;
    constexpr auto kHeaderLimit = 64U * 1024U;

    Failure reason(GError* e) {
      const auto why = g_error_matches(e, G_IO_ERROR, G_IO_ERROR_NOT_FOUND) ? Failure::Missing :
                       g_error_matches(e, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG) ||
                       g_error_matches(e, G_IO_ERROR, G_IO_ERROR_EXISTS) ? Failure::Changed :
                       g_error_matches(e, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED) ? Failure::Denied : Failure::IO;
      g_clear_error(&e);
      return why;
    }

    File file(const Path& path) { return {g_file_new_for_path(path.c_str()), g_object_unref}; }

    Result<Version> inspect(const Path& path, bool* writable, bool follow = false) {
      GError* error = nullptr;
      const Info info(g_file_query_info(file(path).get(), "standard::type,standard::size,etag::value,id::file,unix::nlink,access::can-write",
                                        follow ? G_FILE_QUERY_INFO_NONE : G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, nullptr, &error), g_object_unref);
      if (!info) return std::unexpected(reason(error));
      if (g_file_info_get_file_type(info.get()) != G_FILE_TYPE_REGULAR || !g_file_info_get_etag(info.get()))
        return std::unexpected(Failure::Invalid);
      if (writable) *writable = g_file_info_get_attribute_boolean(info.get(), G_FILE_ATTRIBUTE_ACCESS_CAN_WRITE) &&
          g_file_info_get_attribute_uint32(info.get(),G_FILE_ATTRIBUTE_UNIX_NLINK)<=1;
      const auto* id=g_file_info_get_attribute_string(info.get(),G_FILE_ATTRIBUTE_ID_FILE);
      return Version{g_file_info_get_etag(info.get()), static_cast<std::uintmax_t>(g_file_info_get_size(info.get())),
                     id ? id : ""};
    }

    bool continuation(char c) { return (static_cast<unsigned char>(c) & 0xc0U) == 0x80U; }

    std::string checksum(std::string_view text) {
      const Str hash(g_compute_checksum_for_data(G_CHECKSUM_SHA256,
          reinterpret_cast<const guchar*>(text.data()), text.size()), g_free);
      return hash.get();
    }

    constexpr std::string_view le="\xff\xfe", be="\xfe\xff";

    Result<std::string> transcode(std::string_view bytes, Encoding encoding, bool decode) {
      const auto* codec=encoding==Encoding::Utf16LE ? "UTF-16LE" : "UTF-16BE";
      gsize consumed=0, produced=0;
      const Str out(g_convert(bytes.data(),static_cast<gssize>(bytes.size()),
          decode ? "UTF-8" : codec,decode ? codec : "UTF-8",&consumed,&produced,nullptr),g_free);
      if (!out || consumed!=bytes.size() || produced>kEditableBytes) return std::unexpected(Failure::Invalid);
      return std::string(out.get(),produced);
    }

    bool supported(const Draft& draft) {
      return (draft.encoding==Encoding::Utf8 || draft.encoding==Encoding::Utf16LE || draft.encoding==Encoding::Utf16BE) &&
             (draft.ending=="LF" || draft.ending=="CRLF" || draft.ending=="CR" || draft.ending=="Mixed");
    }

    void normalize(Loaded& data) {
      auto& s = data.text;
      if (data.encoding==Encoding::Utf8 && data.offset == 0 && s.starts_with("\xef\xbb\xbf")) {
        data.bom = true;
        s.erase(0, 3);
        data.cursor=data.cursor>3 ? data.cursor-3 : 0;
      }
      if (s.find('\r') == std::string::npos) return;
      const auto cr = std::count(s.begin(), s.end(), '\r');
      const auto lf = std::count(s.begin(), s.end(), '\n');
      if (lf == 0) {
        data.ending = "CR";
        std::replace(s.begin(), s.end(), '\r', '\n');
        return;
      }
      if (cr == lf) {
        auto i = s.find('\r');
        while (i < s.size() && s[i+1] == '\n') i = s.find('\r', i+2);
        if (i == std::string::npos) {
          data.ending = "CRLF";
          data.cursor-=static_cast<std::size_t>(std::count(s.data(),s.data()+data.cursor,'\r'));
          std::erase(s, '\r');
          return;
        }
      }
      data.ending = "Mixed";
    }
  }

  Result<Version> peek(const Path& path) { return inspect(path,nullptr,true); }

  Result<Version> version(const Path& path, bool follow) {
    auto before=inspect(path,nullptr,follow);
    if (!before || before->bytes>kEditableBytes) return before;
    std::ifstream stream(path,std::ios::binary);
    if (!stream) return std::unexpected(Failure::Denied);
    std::array<char,65536> block;
    std::unique_ptr<GChecksum,decltype(&g_checksum_free)> digest(g_checksum_new(G_CHECKSUM_SHA256),g_checksum_free);
    std::uintmax_t remaining=before->bytes;
    while (remaining) {
      const auto n=std::min<std::uintmax_t>(block.size(),remaining);
      if (!stream.read(block.data(),static_cast<std::streamsize>(n))) return std::unexpected(Failure::Changed);
      g_checksum_update(digest.get(),reinterpret_cast<const guchar*>(block.data()),static_cast<gssize>(n));
      remaining-=n;
    }
    if (inspect(path,nullptr,follow)!=before) return std::unexpected(Failure::Changed);
    before->digest=g_checksum_get_string(digest.get());
    return before;
  }

  Result<Loaded> load(const Path& path, std::uintmax_t chunk,std::optional<std::uintmax_t> byte) {
    bool writable = false;
    auto initial = inspect(path, &writable, true);
    if (!initial) return std::unexpected(initial.error());
    Loaded out{.version=*initial};
    if (chunk && (!out.large() || chunk > (initial->bytes-1)/kChunkBytes)) return std::unexpected(Failure::Invalid);
    if (byte && (!out.large() || *byte>=initial->bytes ||
        (*byte/kChunkBytes!=chunk && *byte/kChunkBytes!=chunk+1))) return std::unexpected(Failure::Invalid);
    out.readOnly = !writable || out.large();
    out.offset = chunk * kChunkBytes;
    const auto remaining = initial->bytes - out.offset;
    const auto n = out.large() ? std::min(kChunkBytes + 3, remaining) : remaining;
    std::ifstream stream(path, std::ios::binary);
    if (!stream) return std::unexpected(Failure::Denied);
    char preceding='\0';
    stream.seekg(static_cast<std::streamoff>(out.offset-(chunk ? 1U : 0U)));
    if (chunk && !stream.get(preceding)) return std::unexpected(Failure::Changed);
    out.text.resize(n);
    if (!stream.read(out.text.data(), static_cast<std::streamsize>(n)) || inspect(path,nullptr,true) != initial)
      return std::unexpected(Failure::Changed);
    if (out.large()) {
      std::size_t begin = 0, end = std::min(n, kChunkBytes);
      if (chunk) while (begin < n && continuation(out.text[begin])) ++begin;
      while (end < n && continuation(out.text[end])) ++end;
      if (begin > 3 || end < begin) return std::unexpected(Failure::Invalid);
      if (chunk && preceding=='\r' && out.text.front()=='\n') ++begin;
      if (end && end<n && out.text[end-1]=='\r' && out.text[end]=='\n') ++end;
      out.text.resize(end);
      out.text.erase(0, begin);
      out.offset += begin;
      if (byte) {
        // A scalar or CRLF spanning a chunk boundary belongs to the preceding chunk.
        if (*byte<out.offset && chunk && *byte/kChunkBytes==chunk) return load(path,chunk-1,byte);
        if (*byte<out.offset || *byte-out.offset>=out.text.size()) return std::unexpected(Failure::Invalid);
        out.cursor=static_cast<std::size_t>(*byte-out.offset);
        while (out.cursor && continuation(out.text[out.cursor])) --out.cursor;
      }
    }
    if (!out.large()) out.version.digest=checksum(out.text);
    if (!chunk && (out.text.starts_with(le) || out.text.starts_with(be))) {
      if (out.large() || out.text.size()%2) return std::unexpected(Failure::Invalid);
      out.bom=true;
      out.encoding=out.text.starts_with(le) ? Encoding::Utf16LE : Encoding::Utf16BE;
      auto utf8=transcode(std::string_view(out.text).substr(2),out.encoding,true);
      if (!utf8) return std::unexpected(utf8.error());
      out.text=std::move(*utf8);
    }
    if (!g_utf8_validate(out.text.data(), static_cast<gssize>(out.text.size()), nullptr))
      return std::unexpected(Failure::Invalid);
    if (!chunk && out.text.starts_with("\x7f" "ELF")) return std::unexpected(Failure::Invalid);
    normalize(out);
    return out;
  }

  Result<Version> publish(const Path& path,const Path& staging,const Version& staged,
                          const std::optional<Version>& expected) {
    if (staging.parent_path()!=path.parent_path() || staging==path || staged.identity.empty() ||
        version(staging,false)!=staged) return std::unexpected(Failure::Retained);
    if (!expected) {
      // A short write must never expose a partial file. A completed private sibling linked
      // into place is indivisible and cannot replace a competing creator, including a link.
      std::error_code ec;
      std::filesystem::create_hard_link(staging,path,ec);
      if (ec) return std::unexpected(ec==std::errc::file_exists ? Failure::Changed : Failure::IO);
      if (version(path,false)!=staged) return std::unexpected(Failure::Retained);
      return staged;
    }
    if (!andromeda::exchangeExistingFiles(staging,path)) {
      const auto current=inspect(path,nullptr);
      return std::unexpected(current ? Failure::IO : current.error());
    }
    // Inspect what was displaced by the atomic swap, not just a stale preflight result.
    const auto old=version(staging,false);
    if (version(path,false)!=staged) return std::unexpected(Failure::Retained);
    if (old && *old==*expected) return staged;
    if (!andromeda::exchangeExistingFiles(staging,path) || version(staging,false)!=staged)
      return std::unexpected(Failure::Retained);
    return std::unexpected(Failure::Changed);
  }

  Result<Version> save(const Path& requested, const Draft& draft, std::optional<Version> expected,Path* retained) {
    bool writable = false;
    if (!supported(draft)) return std::unexpected(Failure::Invalid);
    // A symbolic link is the user's name for its target: write the target and keep the link.
    Path path=requested;
    std::error_code linkError;
    if (std::filesystem::is_symlink(requested,linkError)) {
      path=std::filesystem::canonical(requested,linkError);
      if (linkError) return std::unexpected(Failure::Denied);
    }
    const auto meta=inspect(path,&writable);
    if (expected && !meta) return std::unexpected(meta.error());
    if (meta && (!expected || version(path,false)!=*expected)) return std::unexpected(Failure::Changed);
    if (meta && !writable) return std::unexpected(Failure::Denied);
    if (!meta && meta.error()!=Failure::Missing) return std::unexpected(meta.error());
    auto text = draft.text.read();
    if (draft.ending!="Mixed" && text.find('\r')!=std::string::npos) {
      std::size_t written=0;
      for (std::size_t i=0;i<text.size();++i) {
        if (text[i]!='\r') { text[written++]=text[i]; continue; }
        if (i+1<text.size() && text[i+1]=='\n') ++i;
        text[written++]='\n';
      }
      text.resize(written);
    }
    if (draft.ending == "CR") std::replace(text.begin(), text.end(), '\n', '\r');
    if (draft.ending == "CRLF") {
      std::string bytes;
      bytes.reserve(text.size() + draft.text.lines());
      for (const char c : text) {
        if (c == '\n') bytes += '\r';
        bytes += c;
      }
      text = std::move(bytes);
    }
    if (draft.encoding!=Encoding::Utf8) {
      auto encoded=transcode(text,draft.encoding,false);
      if (!encoded) return std::unexpected(encoded.error());
      text=std::move(*encoded);
      text.insert(0,draft.encoding==Encoding::Utf16LE ? le : be);
    } else if (draft.bom) text.insert(0, "\xef\xbb\xbf");
    if (text.size()>kEditableBytes) return std::unexpected(Failure::Invalid);
    const Str uuid(g_uuid_string_random(),g_free);
    const Path staging=path.parent_path()/(".andromeda-recovery-"+std::string(uuid.get()));
    GError* error=nullptr;
    const std::unique_ptr<GFileOutputStream,decltype(&g_object_unref)> output(
        g_file_create(file(staging).get(),expected ? G_FILE_CREATE_PRIVATE : G_FILE_CREATE_NONE,nullptr,&error),g_object_unref);
    if (!output) return std::unexpected(reason(error));
    const auto clean=[&] {
      std::error_code ec;
      std::filesystem::remove(staging,ec);
      return !ec;
    };
    if (!g_output_stream_write_all(G_OUTPUT_STREAM(output.get()),text.data(),text.size(),nullptr,nullptr,&error) ||
        !g_output_stream_close(G_OUTPUT_STREAM(output.get()),nullptr,&error)) {
      clean();
      return std::unexpected(reason(error));
    }
    if (expected) {
      // Never copy set-id bits, grant ownership, or accept an accidental symlink. GIO's
      // COPY_ALL_METADATA also tries to write standard::size on some backends, so ask for
      // just the writable mode and user attributes. The owner must already match; the group
      // is set to the original's, and a refused group change fails the save.
      const auto original=file(path);
      const auto sibling=file(staging);
      const auto query=[&](GFile* f) {
        return Info(g_file_query_info(f,"standard::type,unix::mode,unix::uid,unix::gid,xattr::*",
                        G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,nullptr,nullptr),g_object_unref);
      };
      const auto src=query(original.get()), dst=query(sibling.get());
      const auto value=[](const Info& info,const char* attr) { return g_file_info_get_attribute_uint32(info.get(),attr); };
      if (!src || !dst || g_file_info_get_file_type(src.get())!=G_FILE_TYPE_REGULAR ||
          g_file_info_get_file_type(dst.get())!=G_FILE_TYPE_REGULAR ||
          !g_file_info_has_attribute(src.get(),G_FILE_ATTRIBUTE_UNIX_MODE) ||
          (value(src,G_FILE_ATTRIBUTE_UNIX_MODE)&07000U) ||
          value(src,G_FILE_ATTRIBUTE_UNIX_UID)!=value(dst,G_FILE_ATTRIBUTE_UNIX_UID)) {
        clean();
        return std::unexpected(Failure::Denied);
      }
      if (const auto group=value(src,G_FILE_ATTRIBUTE_UNIX_GID); group!=value(dst,G_FILE_ATTRIBUTE_UNIX_GID) &&
          !g_file_set_attribute_uint32(sibling.get(),G_FILE_ATTRIBUTE_UNIX_GID,group,G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,nullptr,&error)) {
        clean();
        return std::unexpected(reason(error));
      }
      const auto mode=value(src,G_FILE_ATTRIBUTE_UNIX_MODE)&0777U;
      g_file_info_remove_attribute(src.get(),G_FILE_ATTRIBUTE_STANDARD_TYPE);
      g_file_info_remove_attribute(src.get(),G_FILE_ATTRIBUTE_UNIX_UID);
      g_file_info_remove_attribute(src.get(),G_FILE_ATTRIBUTE_UNIX_GID);
      g_file_info_set_attribute_uint32(src.get(),G_FILE_ATTRIBUTE_UNIX_MODE,mode);
      if (!g_file_set_attributes_from_info(sibling.get(),src.get(),G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,nullptr,&error)) {
        clean();
        return std::unexpected(reason(error));
      }
    }
    // The swap may reach the disk before the bytes: a power cut would then leave an empty file under the name.
    if (!andromeda::syncPublishedPath(staging)) {
      clean();
      return std::unexpected(Failure::IO);
    }
    const auto stageError=[&]() -> Result<Version> {
      if (retained) *retained=staging;
      return std::unexpected(Failure::Retained);
    };
    const auto staged=version(staging,false);
    if (!staged || staged->digest!=checksum(text)) return stageError();
    const auto result=publish(path,staging,*staged,expected);
    if (!result && result.error()==Failure::Retained) return stageError();
    // The caller drops its draft after this, and the original goes below: the new name must be safe first.
    if (result && !andromeda::syncPublishedPath(path.parent_path())) return stageError();
    // After a successful exchange the sibling is the displaced original. After a
    // failed exchange or successful link it is our own staged file. Never knowingly
    // unlink a later writer's data if the sibling changed in the meantime.
    const auto& disposable=result && expected ? *expected : *staged;
    if (version(staging,false)!=disposable || !clean()) return stageError();
    return result;
  }

  Result<Version> saveAs(const Path& path, const Draft& draft, Path* retained) {
    const auto current=version(path);
    if (current) return save(path,draft,*current,retained);
    if (current.error()!=Failure::Missing) return std::unexpected(current.error());
    return save(path,draft,std::nullopt,retained);
  }

  Path draftPath(const Path& directory) {
    const Str uuid(g_uuid_string_random(), g_free);
    return directory / (std::string(uuid.get()) + ".draft");
  }

  bool checkpoint(const Path& path, const Draft& draft) {
    if (!supported(draft) || !path.is_absolute() || draft.text.size() > 2 * kEditableBytes || !draft.text.boundary(draft.selection.caret) || !draft.text.boundary(draft.selection.anchor) ||
        (draft.split && (!draft.text.boundary(draft.other.caret) || !draft.text.boundary(draft.other.anchor))))
      return false;
    const auto body = draft.text.read();
    const nlohmann::json fields = {{"schema", 1}, {"path", draft.path.string()}, {"etag", draft.original.tag},
        {"identity",draft.original.identity},{"digest",draft.original.digest},{"size", draft.original.bytes}, {"caret", draft.selection.caret}, {"anchor", draft.selection.anchor},
        {"encoding",draft.encoding},{"sequence",draft.sequence},{"split",draft.split},{"secondary",draft.secondary},
        {"peerAnchor",draft.other.anchor},{"peerCaret",draft.other.caret},{"bom", draft.bom}, {"ending", draft.ending}, {"sha256", checksum(body)}};
    const std::string header = fields.dump() + "\n";
    if (header.size() > kHeaderLimit) return false;
    return andromeda::writeFileReplacing(path, {header, body}, 0600, 0700, true);
  }

  Result<Draft> recover(const Path& path) {
    const auto info = inspect(path,nullptr);
    if (!info || info->bytes > (2 * kEditableBytes + kHeaderLimit)) return std::unexpected(Failure::Invalid);
    std::ifstream stream(path, std::ios::binary);
    std::string header;
    char c;
    while (header.size() < kHeaderLimit && stream.get(c) && c != '\n') header += c;
    if (!stream || header.size() >= kHeaderLimit || header.size()+1 > info->bytes) return std::unexpected(Failure::Invalid);
    std::string body(info->bytes - header.size() - 1, '\0');
    if (!stream.read(body.data(), static_cast<std::streamsize>(body.size()))) return std::unexpected(Failure::Invalid);
    try {
      const auto j = nlohmann::json::parse(header);
      if (j.at("schema") != 1 || j.at("sha256") != checksum(body)) return std::unexpected(Failure::Invalid);
      Draft draft{.path = j.at("path").get<std::string>(),
                  .original = {j.at("etag").get<std::string>(), j.at("size").get<std::uintmax_t>(),j.value("identity",""),j.value("digest","")},
                  .selection = {j.at("anchor").get<std::size_t>(), j.at("caret").get<std::size_t>()},
                  .text = Snapshot(std::move(body)), .bom = j.at("bom").get<bool>(),
                  .ending = j.at("ending").get<std::string>(), .sequence=j.value("sequence",std::uint64_t{}),
                  .split=j.value("split",false), .secondary=j.value("secondary",false),
                  .other={j.value("peerAnchor",std::size_t{}),j.value("peerCaret",std::size_t{})},.encoding=j.value("encoding",Encoding::Utf8)};
      if (!supported(draft)) return std::unexpected(Failure::Invalid);
      if ((!draft.path.empty() && (!draft.path.is_absolute() || draft.path.string().find('\0')!=std::string::npos)) ||
          (draft.secondary && !draft.split) || !draft.text.boundary(draft.other.anchor) || !draft.text.boundary(draft.other.caret) || !draft.text.boundary(draft.selection.caret) ||
          !draft.text.boundary(draft.selection.anchor)) return std::unexpected(Failure::Invalid);
      return draft;
    } catch (const nlohmann::json::exception&) {
      return std::unexpected(Failure::Invalid);
    } catch (const std::invalid_argument&) {
      return std::unexpected(Failure::Invalid);
    }
  }

  std::vector<Path> drafts(const Path& directory) {
    std::vector<Path> result;
    std::error_code ec;
    for (auto it = std::filesystem::directory_iterator(directory, ec);
         !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
      if (it->path().extension() == ".draft" && !it->is_symlink(ec) && it->is_regular_file(ec))
        result.push_back(it->path());
    }
    std::sort(result.begin(), result.end());
    return result;
  }
}
