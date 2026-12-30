#include "clipboard/clipboard_journal.h"

#include "security/encrypted_file_store.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <fcntl.h>
#include <format>
#include <fstream>
#include <iterator>
#include <sodium.h>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

// File: magic | id | records. Record: envelope size (4 bytes, big endian) | envelope.
namespace clipboard_journal {
  namespace {
    constexpr std::string_view kMagic = "ANDROMEDACLIPLOG";
    constexpr std::size_t kIdSize = 32;
    constexpr std::size_t kHeaderSize = kMagic.size() + kIdSize;
    constexpr std::size_t kLengthSize = 4;
    constexpr std::uint64_t kMaxFileBytes = 64ULL * 1024 * 1024;

    // The id and the number bind a record to its journal and to its place in it.
    security::EncryptionContext contextOf(const std::string& id, std::uint32_t number) {
      return {.purpose = "clipboard-journal-v1", .objectId = std::format("{}:{}", id, number)};
    }

    bool writeAll(int fd, std::span<const std::uint8_t> bytes, std::uint64_t offset) {
      while (!bytes.empty()) {
        const ssize_t written = ::pwrite(fd, bytes.data(), bytes.size(), static_cast<off_t>(offset));
        if (written < 0 && errno == EINTR) {
          continue;
        }
        if (written <= 0) {
          return false;
        }
        bytes = bytes.subspan(static_cast<std::size_t>(written));
        offset += static_cast<std::uint64_t>(written);
      }
      return true;
    }
  } // namespace

  std::string newId() {
    std::array<std::uint8_t, kIdSize / 2> random{};
    randombytes_buf(random.data(), random.size());
    std::string id;
    for (const std::uint8_t byte : random) {
      id += std::format("{:02x}", byte);
    }
    return id;
  }

  bool append(
      const std::filesystem::path& path, const security::SecureKey& key, Position& at,
      std::span<const std::uint8_t> record
  ) {
    const auto envelope = security::sealEnvelope(record, key, contextOf(at.id, at.records));
    if (!envelope || at.id.size() != kIdSize || envelope->size() > kMaxFileBytes) {
      return false;
    }
    std::vector<std::uint8_t> bytes;
    if (at.bytes == 0) {
      bytes.insert(bytes.end(), kMagic.begin(), kMagic.end());
      bytes.insert(bytes.end(), at.id.begin(), at.id.end());
    }
    for (int shift = 24; shift >= 0; shift -= 8) {
      bytes.push_back(static_cast<std::uint8_t>(envelope->size() >> static_cast<unsigned>(shift)));
    }
    bytes.insert(bytes.end(), envelope->begin(), envelope->end());

    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, S_IRUSR | S_IWUSR);
    if (fd < 0) {
      return false;
    }
    struct stat info {};
    // A file left by another index goes with the first record.
    bool ok = ::fstat(fd, &info) == 0 && S_ISREG(info.st_mode)
        && (at.bytes == 0 ? ::ftruncate(fd, 0) == 0 : static_cast<std::uint64_t>(info.st_size) == at.bytes);
    if (ok && !writeAll(fd, bytes, at.bytes)) {
      ok = false;
      (void)::ftruncate(fd, static_cast<off_t>(at.bytes));
    }
    ok = ::close(fd) == 0 && ok;
    if (ok) {
      at.bytes += bytes.size();
      ++at.records;
    }
    return ok;
  }

  std::optional<ReadResult>
  read(const std::filesystem::path& path, const security::SecureKey& key, const std::string& id) {
    std::error_code ec;
    const std::uint64_t size = std::filesystem::file_size(path, ec);
    if (ec == std::errc::no_such_file_or_directory) {
      return ReadResult{.records = {}, .next = Position{.id = id}};
    }
    if (ec) {
      return std::nullopt;
    }
    if (size > kMaxFileBytes) {
      return ReadResult{};
    }
    std::ifstream file(path, std::ios::binary);
    const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    if (!file.is_open() || file.bad() || bytes.size() != size) {
      return std::nullopt;
    }
    if (bytes.size() < kHeaderSize) {
      return ReadResult{};
    }
    const std::string_view header(reinterpret_cast<const char*>(bytes.data()), kHeaderSize);
    if (!header.starts_with(kMagic) || header.substr(kMagic.size()) != id) {
      return ReadResult{.records = {}, .next = Position{.id = id}, .foreign = true};
    }

    ReadResult result;
    bool whole = true;
    std::uint32_t number = 0;
    auto rest = std::span(bytes).subspan(kHeaderSize);
    while (!rest.empty()) {
      std::size_t length = 0;
      for (std::size_t i = 0; i < kLengthSize && i < rest.size(); ++i) {
        length = length << 8U | rest[i];
      }
      if (rest.size() < kLengthSize || length == 0 || length > rest.size() - kLengthSize) {
        whole = false; // cut off: a crash ended the last append
        break;
      }
      auto opened =
          security::openEnvelope(rest.subspan(kLengthSize, length), key, contextOf(id, number++), length);
      if (opened.succeeded()) {
        result.records.push_back(std::move(opened.plaintext));
      } else {
        whole = false; // the records after it stand on their own
      }
      rest = rest.subspan(kLengthSize + length);
    }
    if (whole) {
      result.next = Position{.id = id, .records = number, .bytes = size};
    }
    return result;
  }

} // namespace clipboard_journal
