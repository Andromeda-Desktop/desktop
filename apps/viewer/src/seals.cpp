#include "seals.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace viewer {

  namespace {
    constexpr std::uint32_t kNone = std::numeric_limits<std::uint32_t>::max();

    // Values one after another; after the first one that is not there, nothing is.
    class Bytes {
    public:
      explicit Bytes(std::span<const std::uint8_t> bytes) : m_left(bytes) {}
      template <typename T> T get() {
        T v{};
        if (m_good && m_left.size() >= sizeof(T)) {
          std::memcpy(&v, m_left.data(), sizeof(T));
          m_left = m_left.subspan(sizeof(T));
        } else {
          m_good = false;
        }
        return v;
      }
      std::string text() {
        const auto length = get<std::uint32_t>();
        if (!m_good || length > m_left.size()) {
          m_good = false;
          return {};
        }
        std::string out(m_left.begin(), m_left.begin() + length);
        m_left = m_left.subspan(length);
        return out;
      }
      [[nodiscard]] bool good() const noexcept { return m_good; }
      [[nodiscard]] bool done() const noexcept { return m_good && m_left.empty(); }

    private:
      std::span<const std::uint8_t> m_left;
      bool m_good = true;
    };

    std::optional<std::size_t> pageOf(std::uint32_t v) { return v == kNone ? std::nullopt : std::optional<std::size_t>(v); }

    template <typename T> void put(std::vector<std::uint8_t>& out, const T& v) {
      const auto* p = reinterpret_cast<const std::uint8_t*>(&v);
      out.insert(out.end(), p, p + sizeof(T));
    }
    void put(std::vector<std::uint8_t>& out, const std::string& text) {
      put(out, static_cast<std::uint32_t>(text.size()));
      out.insert(out.end(), text.begin(), text.end());
    }
  } // namespace

  std::vector<Seal> readSeals(std::span<const std::uint8_t> bytes, std::size_t count) {
    Bytes in(bytes);
    std::vector<Seal> out;
    for (std::size_t i = 0; i < count && in.good(); ++i) {
      Seal s;
      const auto state = in.get<std::uint32_t>();
      const auto trust = in.get<std::uint32_t>();
      const auto flags = in.get<std::uint32_t>();
      if (state > static_cast<std::uint32_t>(Seal::State::Outdated) || trust > static_cast<std::uint32_t>(Seal::Trust::Own)) {
        return {};
      }
      s.state = static_cast<Seal::State>(state);
      s.trust = static_cast<Seal::Trust>(trust);
      s.valid = (flags & 1U) != 0;
      s.stamped = (flags & 2U) != 0;
      s.altered = (flags & 4U) != 0;
      s.timeOnly = (flags & 8U) != 0;
      s.page = pageOf(in.get<std::uint32_t>());
      s.box = in.get<RectF>();
      s.made = in.get<std::int64_t>();
      s.until = in.get<std::int64_t>();
      s.print = in.get<Seal::Print>();
      const auto changes = in.get<std::uint32_t>();
      s.name = in.text();
      s.company = in.text();
      s.issuer = in.text();
      s.reason = in.text();
      for (std::uint32_t c = 0; c < changes && in.good(); ++c) {
        const auto kind = in.get<std::uint32_t>();
        const auto page = pageOf(in.get<std::uint32_t>());
        std::string field = in.text();
        if (kind < 1 || kind > static_cast<std::uint32_t>(SealChange::Kind::Sealed)) {
          return {};
        }
        s.changes.push_back({.kind = static_cast<SealChange::Kind>(kind), .page = page, .field = std::move(field)});
      }
      out.push_back(std::move(s));
    }
    return in.done() ? out : std::vector<Seal>{};
  }

  Sealed standing(const std::vector<Seal>& seals) {
    Sealed worst = Sealed::None;
    for (const Seal& s : seals) {
      const Sealed one = s.state == Seal::State::Broken ? Sealed::Broken
          : s.altered                                   ? Sealed::Altered
          : s.state != Seal::State::Sound               ? Sealed::Unclear
          : !s.changes.empty()                          ? Sealed::Added
                                                        : Sealed::Holds;
      worst = std::max(worst, one);
    }
    return worst;
  }

  std::vector<std::uint8_t> sealBody(const SealLook& look) {
    std::vector<std::uint8_t> out;
    put(out, look.field);
    put(out, look.page ? static_cast<std::uint32_t>(*look.page) : kNone);
    put(out, look.box);
    put(out, look.width);
    put(out, look.height);
    put(out, look.alone ? 1U : 0U);
    put(out, look.name);
    put(out, look.line);
    put(out, look.reason);
    out.insert(out.end(), look.pixels.begin(), look.pixels.end());
    return out;
  }

} // namespace viewer
