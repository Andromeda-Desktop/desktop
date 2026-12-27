#include "photo_raw.h"

#include "core/log.h"
#include "render/core/image_decoder.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <gio/gio.h>
#include <limits>
#include <string>

namespace {
  constexpr Logger kLog("photo-raw");
  constexpr int kSample = 1600; // andromeda_raw::SAMPLE

  std::string helperPath() {
    const char* override = std::getenv("ANDROMEDA_RAW");
    return override != nullptr && *override != '\0' ? override : "/usr/lib/andromeda/andromeda-raw";
  }

  // In kB; as much as can be when it is not known.
  std::uint64_t freeMemory() {
    std::ifstream in("/proc/meminfo");
    for (std::string name; in >> name;) {
      std::uint64_t kb = 0;
      in >> kb;
      if (name == "MemAvailable:") {
        return kb;
      }
      in.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
    }
    return std::numeric_limits<std::uint64_t>::max();
  }

  template <typename T> void append(std::string& out, T v) {
    out.append(reinterpret_cast<const char*>(&v), sizeof(v)); // little-endian, as every computer we run on
  }
} // namespace

std::optional<photo_raw::Photo> photo_raw::developed(std::string_view file, const photo_edit::Picture& camera) {
  // A raw file holds 12 to 14 bits a pixel, often packed to half of that; developing takes about 25 bytes for each.
  const std::uint64_t needs = (file.size() * 30 / 1024) + 300'000;
  if (freeMemory() < needs) {
    kLog.info("too little memory to develop a raw file: {} MB wanted", needs / 1024);
    return std::nullopt;
  }
  const std::string helper = helperPath();
  const std::array<const char*, 3> argv{helper.c_str(), "develop", nullptr};
  GError* error = nullptr;
  GSubprocess* process = g_subprocess_newv(argv.data(), static_cast<GSubprocessFlags>(G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE), &error);
  if (process == nullptr) {
    kLog.warn("{}: {}", helper, error->message);
    g_error_free(error);
    return std::nullopt;
  }
  std::string head;
  append(head, static_cast<std::uint64_t>(file.size()));
  std::string tail;
  photo_edit::Picture small;
  if (!camera.rgba.empty()) {
    small = photo_edit::preview(camera.rgba.data(), {.width = camera.width, .height = camera.height}, kSample);
  }
  for (const int v : {camera.rgba.empty() ? 0 : camera.width, camera.rgba.empty() ? 0 : camera.height, small.width, small.height}) {
    append(tail, static_cast<std::uint32_t>(v));
  }
  // It answers only once it has read everything.
  const auto put = [&](const void* data, std::size_t size) {
    return g_output_stream_write_all(g_subprocess_get_stdin_pipe(process), data, size, nullptr, nullptr, nullptr) != FALSE;
  };
  const auto get = [&](void* data, std::size_t size) {
    gsize read = 0;
    return g_input_stream_read_all(g_subprocess_get_stdout_pipe(process), data, size, &read, nullptr, nullptr) != FALSE && read == size;
  };
  std::optional<Photo> out;
  std::array<std::uint32_t, 2> size{};
  if (put(head.data(), head.size()) && put(file.data(), file.size()) && put(tail.data(), tail.size()) &&
      (small.rgba.empty() || put(small.rgba.data(), small.rgba.size())) &&
      g_output_stream_close(g_subprocess_get_stdin_pipe(process), nullptr, nullptr) != FALSE && get(size.data(), sizeof(size)) && size[0] > 0 &&
      size[1] > 0 && size[0] < 100'000 && size[1] < 100'000 && static_cast<std::uint64_t>(size[0]) * size[1] <= kMaxDecodePixels) {
    Photo photo;
    bool whole = true;
    for (photo_edit::Picture* p : {&photo.shown, &photo.beyond}) {
      *p = {.rgba = std::vector<std::uint8_t>(static_cast<std::size_t>(size[0]) * size[1] * 4), .width = static_cast<int>(size[0]), .height = static_cast<int>(size[1])};
      whole = whole && get(p->rgba.data(), p->rgba.size());
    }
    if (whole) {
      out = std::move(photo);
    }
  }
  if (!out) {
    g_subprocess_force_exit(process);
    kLog.info("a raw file was not developed: the camera's own picture stays");
  }
  g_subprocess_wait(process, nullptr, nullptr);
  g_object_unref(process);
  return out;
}
