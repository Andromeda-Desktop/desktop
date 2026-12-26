#include "photo_save.h"

#include "core/log.h"
#include "protocols/async_file_writer.h"
#include "protocols/xdg_dirs.h"
#include "render/core/raw_preview.h"
#include "state_file.h"
#include "ui/files/photo_marks.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <format>
#include <fstream>
#include <gio/gio.h>
#include <glib.h>
#include <iterator>
#include <memory>
#include <nlohmann/json.hpp>
#include <ranges>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace photo_save {

  namespace {
    constexpr Logger kLog("photo-save");
    constexpr const char* kAttribute = "user.andromeda.edit";
    constexpr std::size_t kAttributeMost = 3072; // ext4 keeps about 4 KB for all attributes of a file
    constexpr std::uintmax_t kMaxBytes = 512ULL << 20;
    constexpr std::int64_t kSecondNs = 1'000'000'000;

    class Fd {
    public:
      explicit Fd(int number) noexcept : m_number(number) {}
      ~Fd() { (void)close(); }
      Fd(const Fd&) = delete;
      Fd& operator=(const Fd&) = delete;
      [[nodiscard]] int get() const noexcept { return m_number; }
      bool close() noexcept {
        const int number = std::exchange(m_number, -1);
        return number < 0 || ::close(number) == 0;
      }

    private:
      int m_number;
    };

    std::string sha256(std::string_view bytes) {
      gchar* sum = g_compute_checksum_for_data(G_CHECKSUM_SHA256, reinterpret_cast<const guchar*>(bytes.data()), bytes.size());
      std::string out = sum != nullptr ? sum : "";
      g_free(sum);
      return out;
    }

    // Turning a JPEG in Photos changes its Orientation value and nothing else: it stays the same photo.
    std::string checkOf(std::string_view bytes) { return sha256(photo_meta::withoutOrientation(bytes)); }

    std::optional<std::string> readAll(const fs::path& file) {
      std::error_code ec;
      const auto size = fs::file_size(file, ec);
      if (ec || size == 0 || size > kMaxBytes || !fs::is_regular_file(file, ec)) {
        return std::nullopt;
      }
      std::ifstream in(file, std::ios::binary);
      std::string bytes(static_cast<std::size_t>(size), '\0');
      in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
      return static_cast<std::uintmax_t>(in.gcount()) == size ? std::optional(std::move(bytes)) : std::nullopt;
    }

    std::string lowerExtension(const fs::path& file) {
      std::string ext = file.extension().string();
      std::ranges::transform(ext, ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      return ext;
    }

    Problem problemFrom(int error) {
      switch (error) {
      case ENOSPC: case EDQUOT: return Problem::NoSpace;
      case EROFS: case EACCES: case EPERM: return Problem::ReadOnly;
      default: return Problem::Failed;
      }
    }

    bool writeWhole(int fd, std::string_view bytes, bool at0) {
      for (std::size_t done = 0; done < bytes.size();) {
        const ssize_t n = at0 ? ::pwrite(fd, bytes.data() + done, bytes.size() - done, static_cast<off_t>(done))
                              : ::write(fd, bytes.data() + done, bytes.size() - done);
        if (n < 0 && errno == EINTR) {
          continue;
        }
        if (n <= 0) {
          return false;
        }
        done += static_cast<std::size_t>(n);
      }
      return true;
    }

    std::int64_t mtimeNs(const struct stat& st) { return (std::int64_t{st.st_mtim.tv_sec} * kSecondNs) + st.st_mtim.tv_nsec; }

    bool setMtime(int fd, std::int64_t ns) {
      const std::array<timespec, 2> times{timespec{.tv_sec = 0, .tv_nsec = UTIME_OMIT},
                                          timespec{.tv_sec = static_cast<time_t>(ns / kSecondNs), .tv_nsec = static_cast<long>(ns % kSecondNs)}};
      return ::futimens(fd, times.data()) == 0;
    }

    // Tags and the like (user.xdg.tags) stay on the photo; how it was edited is written anew each time.
    void copyAttributes(const fs::path& from, int to) {
      std::array<char, 8192> names{};
      const ssize_t n = ::listxattr(from.c_str(), names.data(), names.size());
      for (ssize_t at = 0; n > 0 && at < n; at += static_cast<ssize_t>(std::strlen(names.data() + at)) + 1) {
        const char* name = names.data() + at;
        std::array<char, 65536> value{};
        if (std::string_view(name).starts_with("user.") && std::string_view(name) != kAttribute) {
          if (const ssize_t length = ::getxattr(from.c_str(), name, value.data(), value.size()); length >= 0) {
            (void)::fsetxattr(to, name, value.data(), static_cast<std::size_t>(length), 0);
          }
        }
      }
    }

    void syncFolder(const fs::path& folder) {
      const Fd fd(::open(folder.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
      if (fd.get() >= 0) {
        (void)::fsync(fd.get());
      }
    }

    // A hidden file next to where it will go, so the last step is a rename.
    fs::path partFor(const fs::path& target) {
      return target.parent_path() / std::format(".{}.{}.part", target.filename().string().substr(0, 200), ::getpid());
    }

    struct Write {
      std::string_view bytes;
      std::int64_t mtimeNs = 0;
      std::string edit; // the attribute; empty: none
      const fs::path* like = nullptr; // its rights and attributes
      const fs::path* from = nullptr; // for a copy: nobody else may read it who cannot read this one
      bool replace = false; // else the target must not exist
    };

    // Ours to read and write; the others read it if they can read the photo it was made from.
    mode_t rightsOfCopy(int copy, const fs::path* from) {
      struct stat photo{};
      struct stat mine{};
      if (from == nullptr || ::stat(from->c_str(), &photo) != 0) {
        return 0600;
      }
      // The group's right is for the photo's group: without that group nobody gets it.
      const bool group = (photo.st_mode & 0040) != 0 && ::fstat(copy, &mine) == 0 &&
          (mine.st_gid == photo.st_gid || ::fchown(copy, static_cast<uid_t>(-1), photo.st_gid) == 0);
      return 0600 | (group ? 0040U : 0U) | (photo.st_mode & 0004);
    }

    std::expected<void, Problem> writeFile(const fs::path& target, const Write& w) {
      andromeda::noteBlockingWrite(target); // callers run it on the blocking pool; elsewhere the log says so
      struct stat st{};
      const bool known = w.like != nullptr && ::stat(w.like->c_str(), &st) == 0;
      if (w.replace && known && st.st_nlink > 1) {
        // Hard links are one file under several names: only writing into it keeps them one. The space is taken first,
        // so a full disk fails before a byte changes; the original is already kept by then.
        Fd fd(::open(target.c_str(), O_WRONLY | O_CLOEXEC));
        if (fd.get() < 0) {
          return std::unexpected(problemFrom(errno));
        }
        if (const int e = ::posix_fallocate(fd.get(), 0, static_cast<off_t>(w.bytes.size())); e != 0 && e != EOPNOTSUPP && e != EINVAL) {
          return std::unexpected(problemFrom(e));
        }
        if (!writeWhole(fd.get(), w.bytes, true) || ::ftruncate(fd.get(), static_cast<off_t>(w.bytes.size())) != 0) {
          return std::unexpected(problemFrom(errno));
        }
        (void)(w.edit.empty() ? ::fremovexattr(fd.get(), kAttribute) : ::fsetxattr(fd.get(), kAttribute, w.edit.data(), w.edit.size(), 0));
        (void)setMtime(fd.get(), w.mtimeNs);
        if (::fsync(fd.get()) != 0 || !fd.close()) {
          return std::unexpected(problemFrom(errno));
        }
        return {};
      }
      const fs::path part = partFor(target);
      (void)::unlink(part.c_str()); // left by a crash of a process with our number
      Fd fd(::open(part.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
      if (fd.get() < 0) {
        return std::unexpected(problemFrom(errno));
      }
      const auto give_up = [&part](int error) -> std::expected<void, Problem> {
        (void)::unlink(part.c_str());
        return std::unexpected(problemFrom(error));
      };
      if (!writeWhole(fd.get(), w.bytes, false)) {
        return give_up(errno);
      }
      if (known) {
        (void)!::fchown(fd.get(), st.st_uid, st.st_gid); // another owner's file in a shared folder: as far as we may
        (void)::fchmod(fd.get(), st.st_mode & 07777);
        copyAttributes(*w.like, fd.get());
      } else {
        (void)::fchmod(fd.get(), rightsOfCopy(fd.get(), w.from));
      }
      if (!w.edit.empty()) {
        (void)::fsetxattr(fd.get(), kAttribute, w.edit.data(), w.edit.size(), 0);
      }
      (void)setMtime(fd.get(), w.mtimeNs);
      if (::fsync(fd.get()) != 0 || !fd.close()) {
        return give_up(errno);
      }
      if (w.replace) {
        if (::rename(part.c_str(), target.c_str()) != 0) {
          return give_up(errno);
        }
      } else if (::renameat2(AT_FDCWD, part.c_str(), AT_FDCWD, target.c_str(), RENAME_NOREPLACE) != 0) {
        // Some drives (FAT, network) know no such rename: the name was free a moment ago.
        std::error_code ec;
        if (errno == EEXIST || fs::exists(target, ec) || ::rename(part.c_str(), target.c_str()) != 0) {
          return give_up(errno == 0 ? EEXIST : errno);
        }
      }
      syncFolder(target.parent_path());
      return {};
    }

    // A part's mask in the note: deflated, in base64. Mostly even areas, so 1024 by 768 comes to some 20 to 60 KB.
    std::string packed(const std::vector<std::uint8_t>& cover) {
      GConverter* converter = G_CONVERTER(g_zlib_compressor_new(G_ZLIB_COMPRESSOR_FORMAT_ZLIB, 6));
      std::vector<std::uint8_t> out(cover.size() + (cover.size() / 100) + 64);
      std::size_t in = 0;
      std::size_t have = 0;
      GConverterResult result = G_CONVERTER_CONVERTED;
      while (result == G_CONVERTER_CONVERTED && have < out.size()) {
        gsize read = 0;
        gsize written = 0;
        result = g_converter_convert(converter, cover.data() + in, cover.size() - in, out.data() + have, out.size() - have,
                                     G_CONVERTER_INPUT_AT_END, &read, &written, nullptr);
        in += read;
        have += written;
      }
      g_object_unref(converter);
      if (result != G_CONVERTER_FINISHED) {
        return {};
      }
      gchar* text = g_base64_encode(out.data(), have);
      std::string base64 = text;
      g_free(text);
      return base64;
    }
    // Exactly `size` bytes, or none: the note says how large the mask is, and nothing larger is unpacked.
    std::vector<std::uint8_t> unpacked(const std::string& base64, std::size_t size) {
      gsize length = 0;
      guchar* bytes = g_base64_decode(base64.c_str(), &length);
      GConverter* converter = G_CONVERTER(g_zlib_decompressor_new(G_ZLIB_COMPRESSOR_FORMAT_ZLIB));
      std::vector<std::uint8_t> out(size + 1); // one more: a longer one does not end in it
      std::size_t in = 0;
      std::size_t have = 0;
      GConverterResult result = G_CONVERTER_CONVERTED;
      while (result == G_CONVERTER_CONVERTED && have < out.size()) {
        gsize read = 0;
        gsize written = 0;
        result = g_converter_convert(converter, bytes + in, length - in, out.data() + have, out.size() - have, G_CONVERTER_INPUT_AT_END,
                                     &read, &written, nullptr);
        in += read;
        have += written;
      }
      g_object_unref(converter);
      g_free(bytes);
      out.resize(result == G_CONVERTER_FINISHED && have == size ? size : 0);
      return out;
    }

    // What stands in place of something that was taken out: where it covers the photo, then its colours, each as its
    // difference from the pixel before it, which deflates to about half.
    nlohmann::json toJson(const photo_edit::Patch& patch) {
      const auto& rgba = patch.picture.rgba;
      std::vector<std::uint8_t> covers;
      std::vector<std::uint8_t> colours;
      std::array<std::uint8_t, 3> last{};
      for (std::size_t i = 0; i + 3 < rgba.size(); i += 4) {
        covers.push_back(rgba[i + 3]);
        if (rgba[i + 3] != 0) {
          for (std::size_t c = 0; c < 3; ++c) {
            colours.push_back(static_cast<std::uint8_t>(rgba[i + c] - last[c]));
            last[c] = rgba[i + c];
          }
        }
      }
      return {{"x", patch.x}, {"y", patch.y}, {"width", patch.picture.width}, {"height", patch.picture.height}, {"attempt", patch.attempt},
              {"covers", packed(covers)}, {"colors", packed(colours)}};
    }
    photo_edit::PatchPtr patchOf(const nlohmann::json& j) {
      const auto number = [&j](const char* key) { return j.is_object() && j.contains(key) && j[key].is_number_unsigned() ? j[key].get<std::uint64_t>() : 0; };
      const auto word = [&j](const char* key) { return j.is_object() && j.contains(key) && j[key].is_string() ? j[key].get<std::string>() : std::string(); };
      constexpr std::uint64_t kMostSide = 65536;
      constexpr std::uint64_t kMostPixels = 1ULL << 28;
      if (number("width") < 1 || number("height") < 1 || number("width") > kMostSide || number("height") > kMostSide || number("x") > kMostSide ||
          number("y") > kMostSide || number("width") * number("height") > kMostPixels) {
        return nullptr;
      }
      const auto covers = unpacked(word("covers"), number("width") * number("height"));
      const auto count = static_cast<std::size_t>(std::ranges::count_if(covers, [](std::uint8_t v) { return v != 0; }));
      const auto colours = count == 0 ? std::vector<std::uint8_t>{} : unpacked(word("colors"), count * 3);
      if (colours.empty()) {
        return nullptr;
      }
      auto out = std::make_shared<photo_edit::Patch>(photo_edit::Patch{.x = static_cast<int>(number("x")), .y = static_cast<int>(number("y")),
          .attempt = static_cast<int>(std::min<std::uint64_t>(number("attempt"), 1000)),
          .picture = {.rgba = std::vector<std::uint8_t>(covers.size() * 4), .width = static_cast<int>(number("width")), .height = static_cast<int>(number("height"))}});
      std::array<std::uint8_t, 3> last{};
      std::size_t from = 0;
      for (std::size_t i = 0; i < covers.size(); ++i) {
        if (covers[i] != 0) {
          for (std::size_t c = 0; c < 3; ++c) {
            last[c] = static_cast<std::uint8_t>(last[c] + colours[from++]);
            out->picture.rgba[(i * 4) + c] = last[c];
          }
          out->picture.rgba[(i * 4) + 3] = 255;
        }
      }
      return out;
    }

    void addGrade(nlohmann::json& j, const photo_edit::Grade& grade) {
      for (const auto& v : photo_edit::kGradeValues) {
        j[v.name] = grade.*v.at;
      }
      if (grade.look != 0) {
        j["look"] = photo_edit::kLooks[static_cast<std::size_t>(grade.look)].name;
        j["strength"] = grade.strength;
      }
    }
    photo_edit::Grade gradeOf(const nlohmann::json& j) {
      const auto number = [&j](const char* key) { return j.contains(key) && j[key].is_number() ? j[key].get<float>() : 0.0F; };
      photo_edit::Grade out;
      for (const auto& v : photo_edit::kGradeValues) {
        out.*v.at = number(v.name);
      }
      const std::string name = j.contains("look") && j["look"].is_string() ? j["look"].get<std::string>() : std::string();
      if (const auto look = std::ranges::find(photo_edit::kLooks, name, &photo_edit::Look::name); look != photo_edit::kLooks.end()) {
        out.look = static_cast<int>(look - photo_edit::kLooks.begin());
        out.strength = number("strength");
      }
      return out;
    }

    std::string toJson(const Kept& k, const std::string& check) {
      const photo_edit::Recipe& r = k.recipe;
      nlohmann::json j{{"version", 1}, {"photo", check}, {"original", k.original}, {"base", k.base}, {"extension", k.extension},
                       {"mtime", k.mtimeNs}, {"turns", r.turns}, {"mirror", r.mirror}, {"degrees", r.degrees},
                       {"crop", {r.cx, r.cy, r.cw, r.ch}}};
      addGrade(j, r.grade);
      for (const photo_edit::PatchPtr& patch : r.patches) {
        j["removed"].push_back(toJson(*patch));
      }
      for (const photo_edit::Part& part : r.parts) {
        nlohmann::json p{{"width", part.mask->width}, {"height", part.mask->height}, {"mask", packed(part.mask->cover)}};
        addGrade(p, part.grade);
        j["parts"].push_back(std::move(p));
      }
      for (const photo_edit::Mark& mark : r.marks) {
        nlohmann::json points = nlohmann::json::array();
        for (const photo_edit::Point& p : mark.points) {
          points.push_back(std::round(static_cast<double>(p.x) * 1e5) / 1e5); // short, and far finer than a pixel
          points.push_back(std::round(static_cast<double>(p.y) * 1e5) / 1e5);
        }
        j["marks"].push_back({{"kind", photo_edit::kMarkNames[static_cast<std::size_t>(mark.kind)]}, {"ink", mark.ink}, {"size", mark.size},
                              {"degrees", mark.degrees}, {"points", std::move(points)}, {"text", mark.text}});
      }
      return j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    }
    // What fits in the photo's own attribute. Drawings can be long, and parts and what was taken out always are: then it names the original alone, for no photo in
    // particular, and the recipe comes from the note.
    std::string attributeOf(Kept k, const std::string& check) {
      if (k.recipe.parts.empty() && k.recipe.patches.empty()) {
        if (std::string all = toJson(k, check); all.size() <= kAttributeMost) {
          return all;
        }
      }
      k.recipe.marks.clear();
      k.recipe.parts.clear();
      k.recipe.patches.clear();
      return toJson(k, {});
    }

    bool isSum(const std::string& s) {
      return s.size() == 64 && std::ranges::all_of(s, [](unsigned char c) { return std::isdigit(c) != 0 || (c >= 'a' && c <= 'f'); });
    }

    struct Note {
      Kept kept;
      std::string check; // the photo it was written for
    };
    // A note comes from a file anyone can write: its names go into paths only in the shape we give them.
    std::optional<Note> fromJson(std::string_view text) {
      const auto j = nlohmann::json::parse(text, nullptr, false);
      if (!j.is_object()) {
        return std::nullopt;
      }
      const auto word = [&j](const char* key) { return j.contains(key) && j[key].is_string() ? j[key].get<std::string>() : std::string(); };
      const auto number = [&j](const char* key) { return j.contains(key) && j[key].is_number() ? j[key].get<float>() : 0.0F; };
      Note out{.kept = {.original = word("original"), .base = word("base"), .extension = word("extension")}, .check = word("photo")};
      const std::string& ext = out.kept.extension;
      const bool plain = ext.size() <= 8 && (ext.empty() || ext.front() == '.') &&
          std::ranges::all_of(ext | std::views::drop(1), [](unsigned char c) { return std::isalnum(c) != 0; });
      if (!isSum(out.kept.original) || !isSum(out.kept.base) || !plain) {
        return std::nullopt;
      }
      if (j.contains("mtime") && j["mtime"].is_number_integer()) {
        out.kept.mtimeNs = std::max<std::int64_t>(0, j["mtime"].get<std::int64_t>());
      }
      photo_edit::Recipe& r = out.kept.recipe;
      r.turns = static_cast<int>(std::clamp(number("turns"), 0.0F, 3.0F));
      r.mirror = j.contains("mirror") && j["mirror"].is_boolean() && j["mirror"].get<bool>();
      r.degrees = number("degrees");
      r.grade = gradeOf(j);
      if (j.contains("removed") && j["removed"].is_array()) {
        for (const auto& p : j["removed"]) {
          if (auto patch = patchOf(p); patch != nullptr && r.patches.size() < photo_edit::kMostPatches) {
            r.patches.push_back(std::move(patch));
          }
        }
      }
      if (j.contains("parts") && j["parts"].is_array()) {
        for (const auto& p : j["parts"]) {
          const auto side = [&p](const char* key) { return p.contains(key) && p[key].is_number_unsigned() ? p[key].template get<std::uint64_t>() : 0; };
          if (!p.is_object() || r.parts.size() == photo_edit::kMostParts || !p.contains("mask") || !p["mask"].is_string() ||
              side("width") < 1 || side("width") > photo_edit::kMaskPx || side("height") < 1 || side("height") > photo_edit::kMaskPx) {
            continue;
          }
          photo_edit::Mask mask{.width = static_cast<int>(side("width")), .height = static_cast<int>(side("height")),
                                .cover = unpacked(p["mask"].template get<std::string>(), side("width") * side("height"))};
          if (!mask.cover.empty()) {
            r.parts.push_back({.mask = std::make_shared<const photo_edit::Mask>(std::move(mask)), .grade = gradeOf(p)});
          }
        }
      }
      if (j.contains("marks") && j["marks"].is_array()) {
        for (const auto& m : j["marks"]) {
          const auto value = [&m](const char* key) { return m.contains(key) && m[key].is_number() ? m[key].template get<float>() : 0.0F; };
          const auto kind = m.is_object() && m.contains("kind") && m["kind"].is_string()
              ? std::ranges::find(photo_edit::kMarkNames, m["kind"].template get<std::string>())
              : photo_edit::kMarkNames.end();
          if (kind == photo_edit::kMarkNames.end() || !m.contains("points") || !m["points"].is_array()) {
            continue;
          }
          photo_edit::Mark mark{.kind = static_cast<photo_edit::Mark::Kind>(kind - photo_edit::kMarkNames.begin()),
                                .ink = m.contains("ink") && m["ink"].is_number_unsigned() ? m["ink"].template get<std::uint32_t>() : 0,
                                .size = value("size"), .degrees = value("degrees"), .points = {},
                                .text = m.contains("text") && m["text"].is_string() ? m["text"].template get<std::string>() : std::string()};
          const auto& points = m["points"];
          for (std::size_t i = 0; i + 1 < points.size() && points[i].is_number() && points[i + 1].is_number(); i += 2) {
            mark.points.push_back({.x = points[i].template get<float>(), .y = points[i + 1].template get<float>()});
          }
          r.marks.push_back(std::move(mark));
        }
      }
      if (j.contains("crop") && j["crop"].is_array() && j["crop"].size() == 4 && std::ranges::all_of(j["crop"], [](const auto& v) { return v.is_number(); })) {
        r.cx = j["crop"][0].template get<float>();
        r.cy = j["crop"][1].template get<float>();
        r.cw = j["crop"][2].template get<float>();
        r.ch = j["crop"][3].template get<float>();
      }
      return out;
    }

    fs::path storedAs(const std::string& sum, const std::string& extension) { return originalsFolder() / (sum + extension); }
    fs::path noteFor(const std::string& check) { return originalsFolder() / "edits" / (check + ".json"); }

    std::optional<Kept> noteOf(const fs::path& file, const std::string& check) {
      std::array<char, kAttributeMost> value{};
      std::optional<Note> own;
      if (const ssize_t n = ::getxattr(file.c_str(), kAttribute, value.data(), value.size()); n > 0) {
        own = fromJson({value.data(), static_cast<std::size_t>(n)});
      }
      if (!own || own->check != check) {
        if (const auto text = readAll(noteFor(check))) {
          own = fromJson(*text);
        }
      }
      std::error_code ec;
      if (!own || !fs::is_regular_file(storedAs(own->kept.original, own->kept.extension), ec)) {
        return std::nullopt;
      }
      if (own->check != check) {
        own->kept.base.clear(); // some app wrote over the edited photo: its recipe no longer describes the file
      }
      return own->kept;
    }

    // The last edit of a raw file, which has nothing kept beside it: it is its own untouched original.
    photo_edit::Recipe rawRecipe(const std::string& check) {
      const auto text = readAll(noteFor(check));
      const auto note = text ? fromJson(*text) : std::nullopt;
      return note && note->check == check && note->kept.base == check ? note->kept.recipe : photo_edit::Recipe{};
    }

    void keepRawRecipe(const std::string& check, const std::string& extension, const photo_edit::Recipe& recipe) {
      std::error_code ec;
      fs::create_directories(noteFor(check).parent_path(), ec);
      (void)writeStateFile(noteFor(check), toJson({.original = check, .base = check, .extension = extension, .recipe = recipe}, check));
    }

    // Copies the untouched file away and makes sure it is on the disk.
    std::expected<std::string, Problem> keep(std::string_view bytes, const std::string& extension) {
      const std::string sum = sha256(bytes);
      const fs::path at = storedAs(sum, extension);
      std::error_code ec;
      if (fs::file_size(at, ec) == bytes.size() && !ec) {
        return sum;
      }
      fs::create_directories(at.parent_path(), ec);
      fs::permissions(at.parent_path(), fs::perms::owner_all, ec);
      const Fd check(::open(at.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
      if (check.get() < 0) {
        return std::unexpected(problemFrom(errno));
      }
      errno = 0;
      if (!writeStateFile(at, bytes)) {
        return std::unexpected(errno == ENOSPC || errno == EDQUOT ? Problem::NoSpace : Problem::Failed);
      }
      syncFolder(at.parent_path());
      return sum;
    }

    bool takesFiles(const fs::path& folder) { return ::access(folder.c_str(), W_OK | X_OK) == 0; }

    // "Lake.jpg" -> "Lake (edited).jpg", "Lake (edited 2).jpg", or "Lake.jpg" itself for a new format or folder.
    fs::path freeName(const fs::path& folder, const std::string& stem, const std::string& extension, bool plainFirst) {
      std::error_code ec;
      for (int i = plainFirst ? 0 : 1; i < 10000; ++i) {
        const std::string mark = i == 0 ? "" : i == 1 ? " (edited)" : std::format(" (edited {})", i);
        fs::path at = folder / (stem + mark + extension);
        if (!fs::exists(fs::symlink_status(at, ec))) {
          return at;
        }
      }
      return {};
    }

    photo_edit::Recipe turnedSince(photo_edit::Recipe r, photo_meta::Turn t) {
      for (int i = 0; i < t.turns; ++i) {
        r = photo_edit::turnedClockwise(r);
      }
      return t.mirror ? photo_edit::mirrored(r) : r;
    }
  } // namespace

  fs::path originalsFolder() { return fs::path(xdg::dataHome()) / "andromeda" / "originals"; }

  bool editable(const fs::path& file) {
    constexpr std::array kStill{".jpg", ".jpeg", ".jpe", ".jfif", ".png", ".webp", ".heic", ".heif", ".avif", ".jxl", ".tif", ".tiff", ".bmp"};
    return std::ranges::contains(kStill, lowerExtension(file)) || raw_preview::isRaw(file.native());
  }

  std::expected<Opened, Problem> open(const fs::path& file, const Codec& codec) {
    std::error_code ec;
    Opened out;
    out.path = fs::canonical(file, ec); // a link's edit goes to the photo it points at
    if (ec) {
      return std::unexpected(Problem::Unreadable);
    }
    auto bytes = readAll(out.path);
    if (!bytes) {
      return std::unexpected(Problem::Unreadable);
    }
    if (photo_meta::animated(*bytes)) {
      return std::unexpected(Problem::Animated);
    }
    out.check = checkOf(*bytes);
    out.bytes = std::move(*bytes);
    out.raw = raw_preview::isRaw(out.path.native());
    if (out.raw) {
      out.recipe = rawRecipe(out.check);
    } else {
      out.kept = noteOf(out.path, out.check);
    }
    if (out.kept && !out.kept->base.empty()) {
      auto base = readAll(storedAs(out.kept->base, out.kept->extension));
      if (base && sha256(*base) == out.kept->base) {
        out.recipe = turnedSince(out.kept->recipe, photo_meta::orientationOf(out.bytes));
        out.bytes = std::move(*base);
      } else {
        out.kept->base.clear();
      }
    }
    // The decoder may read the file itself when it cannot use the bytes, so the path has to be of the same picture: with
    // the edited photo's, the edit would be made on top of itself.
    const bool again = out.kept && !out.kept->base.empty();
    auto photo = codec.decode(again ? storedAs(out.kept->base, out.kept->extension) : out.path, out.bytes);
    if (out.raw && codec.develop) {
      // Some cameras keep only a small picture: an edit of that would end up on another one.
      constexpr int kLarge = 2600;
      out.developing = photo && std::max(photo->width, photo->height) >= kLarge;
      if (!out.developing) {
        if (auto made = codec.develop(out.bytes, photo ? *photo : photo_edit::Picture{})) {
          photo = std::move(made->shown);
          out.beyond = std::move(made->beyond);
        }
      }
    }
    if (!photo || photo->width <= 0 || photo->height <= 0 ||
        photo->rgba.size() != static_cast<std::size_t>(photo->width) * static_cast<std::size_t>(photo->height) * 4) {
      return std::unexpected(Problem::Unreadable);
    }
    out.photo = std::move(*photo);
    out.top = out.beyond.rgba.empty() ? 1.0F : photo_edit::topOf(out.beyond.rgba.data(), out.size());
    out.recipe = photo_edit::cleaned(out.recipe, out.size());
    if (!takesFiles(out.path.parent_path())) {
      out.place = Place::Pictures;
    } else if (out.raw || photo_meta::formatOf(out.bytes) == photo_meta::Format::Other) {
      out.place = Place::Beside;
    } else if (::access(out.path.c_str(), W_OK) != 0) {
      out.place = Place::Beside; // a file marked read-only is left as it is
    }
    return out;
  }

  std::optional<Opened> developed(const Opened& photo, const Codec& codec) {
    if (!photo.raw || !codec.develop) {
      return std::nullopt;
    }
    auto made = codec.develop(photo.bytes, photo.photo);
    // An edit made meanwhile counts in the pixels of the first picture.
    if (!made || made->shown.width != photo.photo.width || made->shown.height != photo.photo.height) {
      return std::nullopt;
    }
    Opened out{.path = photo.path, .check = photo.check, .bytes = photo.bytes, .photo = std::move(made->shown), .beyond = std::move(made->beyond),
               .raw = true, .recipe = photo.recipe, .kept = photo.kept, .place = photo.place};
    out.top = photo_edit::topOf(out.beyond.rgba.data(), out.size());
    return out;
  }

  std::expected<Saved, Problem> save(const Opened& photo, const photo_edit::Recipe& wanted, bool copy, const fs::path& pictures, const Codec& codec) {
    const photo_edit::Recipe recipe = photo_edit::cleaned(wanted, photo.size());
    if (recipe.marks.size() != wanted.marks.size() || recipe.parts.size() != wanted.parts.size()) {
      return std::unexpected(Problem::Failed); // never a file without something that hides a part of it, or without an edit
    }
    Undo undo{.check = {}, .kept = photo.kept, .turn = photo_meta::orientationOf(photo.bytes), .mtimeNs = 0};
    if (undo.kept && undo.kept->base.empty()) {
      undo.kept->base = sha256(photo.bytes); // what another app made of the edit; it is kept below
    }
    if (undo.kept) {
      undo.kept->recipe = photo.recipe;
    }
    const Place place = photo.place == Place::Here && copy ? Place::Beside : photo.place;
    if (place == Place::Here && recipe.untouched() && photo.kept && !photo.kept->base.empty() && photo.kept->base == photo.kept->original) {
      // Every change taken back: the photo is its original again, to the byte.
      if (auto back = backToOriginal(photo.path); !back) {
        return std::unexpected(back.error());
      }
      undo.check = checkOf(photo.bytes);
      return Saved{.path = photo.path, .undo = std::move(undo)};
    }
    struct stat st{};
    const auto now = readAll(photo.path);
    if (!now || ::stat(photo.path.c_str(), &st) != 0 || checkOf(*now) != photo.check) {
      return std::unexpected(Problem::Changed);
    }

    photo_meta::Format format = photo_meta::formatOf(photo.bytes);
    const bool foreign = photo.raw || format == photo_meta::Format::Other;
    std::string file;
    // Turned by its tag, the pixels stay as they are, and turning back gives the same file: nothing has to be kept beside
    // it. With something kept, the turn belongs to the recipe alone: in the tag too, the next edit would count it twice.
    // A file with several names is written in place, where a power cut could leave half of it: that one is kept first.
    const bool original = photo.kept.has_value();
    const bool byTag = place != Place::Here || (st.st_nlink == 1 && (!original || photo.kept->base == photo.kept->original));
    bool stored = false; // the pixels are still the ones of the base file
    if (!foreign && format == photo_meta::Format::Jpeg && recipe.onlyTurned() && byTag) {
      if (auto turned = photo_meta::turnedJpeg(photo.bytes, recipe.turns, recipe.mirror)) {
        file = std::move(*turned);
        stored = true;
      }
    }
    if (file.empty()) {
      const photo_edit::Picture picture = photo_marks::finished(photo.photo.rgba.data(), photo.size(), recipe,
                                                                 {.rgba = photo.beyond.rgba.empty() ? nullptr : photo.beyond.rgba.data(), .top = photo.top});
      if (picture.rgba.empty()) {
        return std::unexpected(Problem::Failed);
      }
      const photo_edit::Size size{.width = picture.width, .height = picture.height};
      if (foreign) {
        format = photo_meta::Format::Jpeg;
      }
      const std::string encoded = codec.encode(picture, format, photo_meta::losslessWebp(photo.bytes));
      if (encoded.empty()) {
        return std::unexpected(Problem::Failed);
      }
      file = foreign ? photo_meta::jpegWithExif(encoded, photo_meta::exifOf(photo.bytes), size) : photo_meta::carriedOver(photo.bytes, encoded, size);
      if (format == photo_meta::Format::Jpeg && photo_meta::exifOf(file).empty()) {
        // With the tag in place, a later turn in Photos leaves this the same photo.
        file = photo_meta::turnedJpeg(file, 0, false).value_or(std::move(file));
      }
    }
    // One second later than before: thumbnails and backups see a new file, and the photo keeps its place among the
    // others, which are sorted by this time.
    const std::int64_t time = mtimeNs(st) + kSecondNs;
    undo.mtimeNs = mtimeNs(st);

    if (place != Place::Here) {
      const fs::path folder = place == Place::Pictures ? pictures : photo.path.parent_path();
      const std::string extension = foreign ? ".jpg" : photo.path.extension().string();
      for (int attempt = 0; attempt < 8; ++attempt) {
        const fs::path target = freeName(folder, photo.path.stem().string(), extension, foreign || place == Place::Pictures);
        if (target.empty()) {
          break;
        }
        std::error_code ec;
        fs::create_directories(folder, ec);
        const auto written = writeFile(target, {.bytes = file, .mtimeNs = time, .from = &photo.path});
        if (written) {
          kLog.info("photo copy saved, {} bytes", file.size());
          if (photo.raw) {
            // The next edit of the raw file goes on from here.
            keepRawRecipe(photo.check, lowerExtension(photo.path), recipe);
            undo.kept = Kept{.original = photo.check, .base = photo.check, .extension = lowerExtension(photo.path), .recipe = photo.recipe};
          }
          undo.check = checkOf(file);
          return Saved{.path = target, .place = place, .undo = std::move(undo)};
        }
        if (!fs::exists(target, ec)) {
          return std::unexpected(written.error());
        }
      }
      return std::unexpected(Problem::Failed);
    }

    if (stored) {
      if (auto written = writeFile(photo.path, {.bytes = file, .mtimeNs = time, .like = &photo.path, .replace = true}); !written) {
        return std::unexpected(written.error());
      }
      kLog.info("photo turned by its tag");
      undo.check = checkOf(file);
      return Saved{.path = photo.path, .undo = std::move(undo)};
    }
    Kept kept;
    if (original) {
      kept = *photo.kept;
    } else {
      kept.extension = lowerExtension(photo.path);
      kept.mtimeNs = mtimeNs(st);
    }
    // First the untouched file is safe on the disk, then the photo changes.
    const auto base = keep(photo.bytes, kept.extension);
    if (!base) {
      return std::unexpected(base.error());
    }
    kept.base = *base;
    if (!original) {
      // The file itself, with a turn that Photos wrote into it since: photo.bytes is that same file here.
      kept.original = *base;
    }
    kept.recipe = recipe;
    const std::string check = checkOf(file);
    const std::string note = toJson(kept, check);
    if (!writeStateFile(noteFor(check), note)) {
      return std::unexpected(Problem::Failed);
    }
    if (auto written = writeFile(photo.path, {.bytes = file, .mtimeNs = time, .edit = attributeOf(kept, check), .like = &photo.path, .replace = true}); !written) {
      return std::unexpected(written.error());
    }
    kLog.info("photo saved, {} bytes, original kept", file.size());
    undo.check = check;
    return Saved{.path = photo.path, .original = true, .undo = std::move(undo)};
  }

  std::expected<std::optional<Saved>, Problem> paste(const fs::path& file, const photo_edit::Grade& grade, const fs::path& pictures, const Codec& codec) {
    auto photo = open(file, codec);
    if (!photo) {
      return std::unexpected(photo.error());
    }
    if (photo->recipe.grade == grade) {
      return std::nullopt;
    }
    if (photo->developing) {
      if (auto made = developed(*photo, codec)) {
        *photo = std::move(*made);
      }
    }
    photo_edit::Recipe recipe = photo->recipe;
    recipe.grade = grade;
    return save(*photo, recipe, false, pictures, codec);
  }

  std::expected<void, Problem> takeBack(const Saved& saved, const Codec& codec) {
    if (saved.place == Place::Here) {
      return undo(saved.path, saved.undo, codec);
    }
    const auto bytes = readAll(saved.path);
    if (!bytes || checkOf(*bytes) != saved.undo.check) {
      return std::unexpected(Problem::Changed);
    }
    std::error_code ec;
    if (!fs::remove(saved.path, ec)) {
      return std::unexpected(Problem::Failed);
    }
    if (const auto& raw = saved.undo.kept) {
      keepRawRecipe(raw->original, raw->extension, raw->recipe);
    }
    return {};
  }

  bool edited(const fs::path& file) { return ::getxattr(file.c_str(), kAttribute, nullptr, 0) > 0; }

  std::optional<Kept> keptOf(const fs::path& file) {
    std::error_code ec;
    const fs::path path = fs::canonical(file, ec);
    if (ec || !fs::is_directory(originalsFolder(), ec)) {
      return std::nullopt; // nothing was ever edited: no need to read the photo
    }
    const auto bytes = readAll(path);
    return bytes ? noteOf(path, checkOf(*bytes)) : std::nullopt;
  }

  std::optional<fs::path> originalOf(const fs::path& file) {
    const auto kept = keptOf(file);
    return kept ? std::optional(storedAs(kept->original, kept->extension)) : std::nullopt;
  }

  std::expected<Undo, Problem> backToOriginal(const fs::path& file) {
    std::error_code ec;
    const fs::path path = fs::canonical(file, ec);
    const auto bytes = ec ? std::nullopt : readAll(path);
    if (!bytes) {
      return std::unexpected(Problem::Unreadable);
    }
    auto kept = noteOf(path, checkOf(*bytes));
    const auto original = kept ? readAll(storedAs(kept->original, kept->extension)) : std::nullopt;
    if (!original || sha256(*original) != kept->original) {
      return std::unexpected(Problem::Unreadable);
    }
    if (kept->base.empty()) {
      const auto base = keep(*bytes, kept->extension);
      if (!base) {
        return std::unexpected(base.error());
      }
      kept->base = *base;
      kept->recipe = {};
    } else {
      kept->recipe = turnedSince(kept->recipe, photo_meta::orientationOf(*bytes));
    }
    struct stat st{};
    (void)::stat(path.c_str(), &st);
    if (auto written = writeFile(path, {.bytes = *original, .mtimeNs = kept->mtimeNs, .like = &path, .replace = true}); !written) {
      return std::unexpected(written.error());
    }
    kLog.info("photo back to its original");
    return Undo{.check = checkOf(*original), .kept = std::move(kept), .turn = {}, .mtimeNs = mtimeNs(st)};
  }

  std::expected<void, Problem> undo(const fs::path& file, const Undo& undo, const Codec& codec) {
    std::error_code ec;
    const fs::path path = fs::canonical(file, ec);
    const auto bytes = ec ? std::nullopt : readAll(path);
    if (!bytes || checkOf(*bytes) != undo.check) {
      return std::unexpected(Problem::Changed);
    }
    if (undo.kept) {
      // The edit it had, made again from the file it started from.
      auto base = readAll(storedAs(undo.kept->base, undo.kept->extension));
      if (!base || sha256(*base) != undo.kept->base) {
        return std::unexpected(Problem::Unreadable);
      }
      Opened before{.path = path, .check = undo.check, .bytes = std::move(*base), .photo = {}, .recipe = undo.kept->recipe, .kept = undo.kept};
      auto photo = codec.decode(storedAs(undo.kept->base, undo.kept->extension), before.bytes);
      if (!photo) {
        return std::unexpected(Problem::Unreadable);
      }
      before.photo = std::move(*photo);
      const auto saved = save(before, before.recipe, false, {}, codec);
      return saved ? std::expected<void, Problem>{} : std::unexpected(saved.error());
    }
    if (noteOf(path, undo.check)) {
      const auto back = backToOriginal(path);
      return back ? std::expected<void, Problem>{} : std::unexpected(back.error());
    }
    // It was only turned by its tag: the turn that gives the former orientation.
    for (int i = 0; i < 8; ++i) {
      const auto turned = photo_meta::turnedJpeg(*bytes, i & 3, i > 3);
      if (!turned) {
        break;
      }
      if (const auto t = photo_meta::orientationOf(*turned); t.turns == undo.turn.turns && t.mirror == undo.turn.mirror) {
        return writeFile(path, {.bytes = *turned, .mtimeNs = undo.mtimeNs, .like = &path, .replace = true});
      }
    }
    return std::unexpected(Problem::Failed);
  }

} // namespace photo_save
