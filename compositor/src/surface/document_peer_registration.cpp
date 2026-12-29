#include "surface/document_peer_registration.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <sys/random.h>

namespace andromeda::document_peer {
  namespace {
    constexpr std::size_t kBytes = 24;
    constexpr std::string_view kHex = "0123456789abcdef";
  }

  std::string createRegistration() {
    std::array<unsigned char, kBytes> randomness{};
    auto* bytes = randomness.data();
    std::size_t remaining = randomness.size();
    while (remaining != 0) {
      const auto got = getrandom(bytes, remaining, GRND_NONBLOCK);
      if (got < 0 && errno == EINTR) continue;
      if (got <= 0) return {}; // Never fall back to a guessable id.
      bytes += got;
      remaining -= static_cast<std::size_t>(got);
    }
    std::string out;
    out.reserve(2 * randomness.size());
    for (auto byte : randomness) {
      out.push_back(kHex[byte >> 4]);
      out.push_back(kHex[byte & 15]);
    }
    return out;
  }

  bool validRegistration(std::string_view registration) {
    return registration.size() == 2 * kBytes
        && std::ranges::all_of(registration, [](char c) { return kHex.find(c) != std::string_view::npos; });
  }

} // namespace andromeda::document_peer
