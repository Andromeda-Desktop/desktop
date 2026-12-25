#include "markup/markup_wire.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace markup_wire {
  namespace {
    constexpr int kSeals = F_SEAL_SEAL | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE;
  } // namespace

  std::optional<sdbus::UnixFd> seal(std::span<const std::uint8_t> rgba) {
    const int raw = memfd_create("andromeda-markup", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (raw < 0) {
      return std::nullopt;
    }
    sdbus::UnixFd fd(raw, sdbus::adopt_fd);
    for (std::size_t written = 0; written < rgba.size();) {
      const ssize_t count = ::write(raw, rgba.data() + written, rgba.size() - written);
      if (count < 0 && errno == EINTR) {
        continue;
      }
      if (count <= 0) {
        return std::nullopt;
      }
      written += static_cast<std::size_t>(count);
    }
    if (fcntl(raw, F_ADD_SEALS, kSeals) != 0) {
      return std::nullopt;
    }
    return fd;
  }

  std::optional<std::vector<std::uint8_t>> read(const sdbus::UnixFd& fd, std::uint32_t width, std::uint32_t height) {
    if (width == 0
        || height == 0
        || width > kMaxSide
        || height > kMaxSide
        || static_cast<std::uint64_t>(width) * height > kMaxPixels) {
      return std::nullopt;
    }
    const std::size_t size = static_cast<std::size_t>(width) * height * 4U;
    constexpr int kNeeded = F_SEAL_SHRINK | F_SEAL_WRITE;
    const int seals = fcntl(fd.get(), F_GET_SEALS);
    struct stat info{};
    if (seals < 0
        || (seals & kNeeded) != kNeeded
        || fstat(fd.get(), &info) != 0
        || info.st_size < 0
        || static_cast<std::size_t>(info.st_size) < size) {
      return std::nullopt;
    }
    void* mapped = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd.get(), 0);
    if (mapped == MAP_FAILED) {
      return std::nullopt;
    }
    std::vector<std::uint8_t> rgba(size);
    std::memcpy(rgba.data(), mapped, size);
    munmap(mapped, size);
    return rgba;
  }

  bool neverOpened(std::string_view error) {
    // The bus knows no such app, or couldn't start it; the app has no such method yet; the app refused.
    constexpr std::string_view kBus = "org.freedesktop.DBus.Error.";
    if (error == kNotOpened) {
      return true;
    }
    if (!error.starts_with(kBus)) {
      return false;
    }
    error.remove_prefix(kBus.size());
    return error == "ServiceUnknown"
        || error == "NameHasNoOwner"
        || error == "UnknownObject"
        || error == "UnknownInterface"
        || error == "UnknownMethod"
        || error == "AccessDenied"
        || error.starts_with("Spawn.");
  }

} // namespace markup_wire
