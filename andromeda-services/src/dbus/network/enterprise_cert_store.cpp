#include "dbus/network/enterprise_cert_store.h"

#include "core/log.h"
#include "core/sys/secure_wipe.h"
#include "protocols/async_file_writer.h"
#include "protocols/xdg_dirs.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <fcntl.h>
#include <span>
#include <sys/random.h>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>

namespace network_enterprise {

  namespace {

    constexpr Logger kLog("network");

    // A certificate chain or PKCS#12 bundle is a few kilobytes; anything near this is not one.
    constexpr std::size_t kMaxCertificateBytes = 1U << 20U;
    constexpr std::size_t kMaxExtensionChars = 6;

    bool readWholeFile(const std::string& path, std::string& out) {
      const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOCTTY);
      if (fd < 0) {
        return false;
      }
      struct stat info{};
      bool ok = ::fstat(fd, &info) == 0
          && S_ISREG(info.st_mode)
          && info.st_size > 0
          && static_cast<std::size_t>(info.st_size) <= kMaxCertificateBytes;
      if (ok) {
        out.resize(static_cast<std::size_t>(info.st_size));
        std::size_t offset = 0;
        while (offset < out.size()) {
          const ssize_t got = ::read(fd, out.data() + offset, out.size() - offset);
          if (got < 0 && errno == EINTR) {
            continue;
          }
          if (got <= 0) {
            ok = false;
            break;
          }
          offset += static_cast<std::size_t>(got);
        }
        if (ok) {
          out.resize(offset);
        }
      }
      ::close(fd);
      return ok;
    }

    std::string randomName() {
      std::array<std::uint8_t, 16> bytes{};
      std::size_t filled = 0;
      while (filled < bytes.size()) {
        const ssize_t got = ::getrandom(bytes.data() + filled, bytes.size() - filled, 0);
        if (got < 0 && errno == EINTR) {
          continue;
        }
        if (got <= 0) {
          return {};
        }
        filled += static_cast<std::size_t>(got);
      }
      constexpr std::string_view kHex = "0123456789abcdef";
      std::string name;
      for (const std::uint8_t byte : bytes) {
        name += kHex[byte >> 4U];
        name += kHex[byte & 0x0fU];
      }
      return name;
    }

    // Keeps the source's type hint (.p12, .pem, .crt) when it is short and plain.
    std::string extensionOf(std::string_view sourcePath) {
      std::string ext = std::filesystem::path(sourcePath).extension().string();
      if (ext.size() < 2 || ext.size() > kMaxExtensionChars + 1) {
        return ".pem";
      }
      const bool plain = std::all_of(ext.begin() + 1, ext.end(), [](char ch) {
        return std::isalnum(static_cast<unsigned char>(ch)) != 0;
      });
      if (!plain) {
        return ".pem";
      }
      std::transform(ext.begin(), ext.end(), ext.begin(), [](char ch) {
        return static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
      });
      return ext;
    }

    std::optional<std::string> writeToStore(std::string_view content, const std::string& extension) {
      const std::filesystem::path dir = certStoreDirectory();
      if (dir.empty()) {
        kLog.warn("no data directory for the certificate store");
        return std::nullopt;
      }
      const std::string name = randomName();
      if (name.empty()) {
        return std::nullopt;
      }
      const std::filesystem::path destination = dir / (name + extension);
      if (!andromeda::writeFileReplacing(destination, content, {.fileMode = 0600, .dirMode = 0700, .synced = true})) {
        kLog.warn("certificate copy failed: {}", destination.string());
        return std::nullopt;
      }
      return destination.string();
    }

  } // namespace

  std::filesystem::path certStoreDirectory() {
    const std::string data = xdg::dataHome();
    if (data.empty()) {
      return {};
    }
    return std::filesystem::path(data) / "andromeda" / "wifi-certs";
  }

  std::optional<std::string> storeCertificateCopy(std::string_view sourcePath) {
    std::string content;
    if (!readWholeFile(std::string(sourcePath), content)) {
      util::secureWipe(content);
      kLog.warn("certificate file unreadable: {}", sourcePath);
      return std::nullopt;
    }
    auto stored = writeToStore(content, extensionOf(sourcePath));
    util::secureWipe(content);
    return stored;
  }

  std::optional<std::string> storeCertificateBytes(std::span<const std::uint8_t> bytes) {
    if (bytes.empty() || bytes.size() > kMaxCertificateBytes) {
      return std::nullopt;
    }
    return writeToStore(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), ".der");
  }

  void removeStoredCertificate(std::string_view path) {
    const std::filesystem::path dir = certStoreDirectory();
    if (dir.empty() || path.empty()) {
      return;
    }
    const std::filesystem::path file{std::string(path)};
    if (file.parent_path() != dir || file.filename().empty()) {
      return;
    }
    std::error_code ec;
    std::filesystem::remove(file, ec);
  }

} // namespace network_enterprise
