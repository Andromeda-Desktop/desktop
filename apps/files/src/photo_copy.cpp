#include "photo_copy.h"

#include "exif_date.h"
#include "media_facts.h"
#include "photo_meta.h"
#include "protocols/async_file_writer.h"
#include "render/core/raw_preview.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <fcntl.h>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <unistd.h>

namespace fs = std::filesystem;
using photo_save::Problem;

namespace {
  // A small photo that takes no more than this is sent as it is.
  constexpr std::size_t kSmall = 1'500'000;

  std::string ending(const fs::path& file) {
    std::string out = file.extension().string();
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
  }

  Problem problemOf(const std::error_code& ec) {
    return ec == std::errc::no_space_on_device || ec.value() == EDQUOT ? Problem::NoSpace
        : ec == std::errc::permission_denied || ec == std::errc::read_only_file_system ? Problem::ReadOnly
                                                                                       : Problem::Failed;
  }

  // An empty file under a name that is free. Made at once: copies of two photos with one name are made at the same time.
  std::expected<fs::path, Problem> claimed(const fs::path& folder, const std::string& stem, const std::string& extension) {
    for (int i = 1;; ++i) {
      fs::path at = folder / (i == 1 ? stem + extension : std::format("{} ({}){}", stem, i, extension));
      if (const int fd = ::open(at.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0644); fd >= 0) {
        ::close(fd);
        return at;
      }
      if (errno != EEXIST) {
        return std::unexpected(problemOf(std::error_code(errno, std::generic_category())));
      }
    }
  }

  // Keeps the date, so the copy stands where the photo does.
  std::expected<fs::path, Problem> written(std::expected<fs::path, Problem> to, const std::string& bytes, const fs::path& like) {
    if (!to) {
      return to;
    }
    errno = 0;
    const bool whole = andromeda::writeFileReplacing(*to, bytes, 0644);
    std::error_code ec(errno, std::generic_category());
    if (!whole) {
      const Problem problem = problemOf(ec);
      fs::remove(*to, ec);
      return std::unexpected(problem);
    }
    fs::last_write_time(*to, fs::last_write_time(like, ec), ec);
    return to;
  }

  std::expected<fs::path, Problem> copied(const fs::path& file, const fs::path& folder) {
    auto to = claimed(folder, file.stem().string(), file.extension().string());
    if (!to) {
      return to;
    }
    std::error_code ec;
    if (!fs::copy_file(file, *to, fs::copy_options::overwrite_existing, ec)) {
      const Problem problem = problemOf(ec);
      fs::remove(*to, ec);
      return std::unexpected(problem);
    }
    fs::last_write_time(*to, fs::last_write_time(file, ec), ec);
    return to;
  }

  bool film(const std::string& ext) {
    constexpr std::array kFilms{".mp4", ".mov", ".m4v", ".3gp", ".3g2", ".qt"};
    return std::ranges::contains(kFilms, ext);
  }

  // XMP says it in words of its own.
  bool tellsPlace(std::string_view bytes) {
    return parsePhotoExif(photo_meta::exifOf(bytes)).gps || bytes.contains("GPSLatitude") || bytes.contains("photoshop:City") ||
        bytes.contains("Iptc4xmpCore:Location");
  }
} // namespace

std::expected<fs::path, Problem> photo_copy::make(const fs::path& file, const fs::path& folder, Want want, const photo_save::Codec& codec) {
  const std::string ext = ending(file);
  if (film(ext) && !want.place) {
    auto copy = copied(file, folder);
    if (copy && (!blankMoviePlace(*copy) || readMediaFacts(*copy, "video/mp4", 0).gps)) {
      std::error_code ec;
      fs::remove(*copy, ec);
      return std::unexpected(Problem::Failed);
    }
    return copy;
  }
  if (want.asItIs() || !photo_save::editable(file)) {
    return copied(file, folder); // a drawing, a GIF or another kind of video has no place, and is not made smaller
  }
  std::ifstream in(file, std::ios::binary);
  const std::string bytes{std::istreambuf_iterator<char>(in), {}};
  if (bytes.empty()) {
    return std::unexpected(Problem::Unreadable);
  }
  const bool told = !want.place && tellsPlace(bytes);
  const bool jpeg = photo_meta::formatOf(bytes) == photo_meta::Format::Jpeg;
  const auto unmoved = [&]() -> std::expected<fs::path, Problem> {
    if (!told) {
      return copied(file, folder);
    }
    const auto clean = photo_meta::jpegWithoutPlace(bytes);
    if (!clean || tellsPlace(*clean)) {
      return std::unexpected(Problem::Failed);
    }
    return written(claimed(folder, file.stem().string(), file.extension().string()), *clean, file);
  };
  if (photo_meta::animated(bytes) || (!want.smaller && (!told || jpeg))) {
    return unmoved();
  }
  auto photo = codec.decode(file, bytes);
  if (!photo || photo->rgba.empty()) {
    return std::unexpected(Problem::Unreadable);
  }
  const bool large = std::max(photo->width, photo->height) > kLongest;
  if (!large && bytes.size() <= kSmall && jpeg) {
    return unmoved();
  }
  if (want.smaller && large) {
    *photo = photo_edit::preview(photo->rgba.data(), {.width = photo->width, .height = photo->height}, kLongest);
  }
  if (codec.toSrgb && !raw_preview::isRaw(file.native())) {
    codec.toSrgb(bytes, *photo); // the copy has no colour profile, and apps that send photos often drop one
  }
  bool clear = false;
  for (std::size_t i = 3; i < photo->rgba.size() && !clear; i += 4) {
    clear = photo->rgba[i] != 255;
  }
  const auto format = clear ? photo_meta::Format::Png : photo_meta::Format::Jpeg;
  std::string out = want.smaller && !clear && codec.encodeSmall ? codec.encodeSmall(*photo) : codec.encode(*photo, format, false);
  if (out.empty()) {
    return std::unexpected(Problem::Failed);
  }
  if (!clear) {
    const std::string exif = photo_meta::exifOf(bytes);
    out = photo_meta::jpegWithExif(out, want.place ? exif : photo_meta::exifWithoutPlace(exif), {.width = photo->width, .height = photo->height});
  }
  if (!want.place && tellsPlace(out)) {
    return std::unexpected(Problem::Failed);
  }
  return written(claimed(folder, file.stem().string(), clear ? ".png" : ".jpg"), out, file);
}
