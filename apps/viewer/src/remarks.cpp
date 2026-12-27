#include "remarks.h"

#include <cstring>
#include <limits>

namespace viewer {

  namespace {
    // Reads on until something is missing; from then on everything is empty.
    class Reader {
    public:
      explicit Reader(std::span<const std::uint8_t> bytes) : m_bytes(bytes) {}
      [[nodiscard]] bool whole() const noexcept { return m_whole; }

      template <typename T> T take() {
        T out{};
        if (m_bytes.size() < sizeof(T)) {
          m_whole = false;
          return out;
        }
        std::memcpy(&out, m_bytes.data(), sizeof(T));
        m_bytes = m_bytes.subspan(sizeof(T));
        return out;
      }

      std::string text() {
        const auto size = take<std::uint32_t>();
        if (size > m_bytes.size()) {
          m_whole = false;
          return {};
        }
        std::string out(m_bytes.begin(), m_bytes.begin() + static_cast<std::ptrdiff_t>(size));
        m_bytes = m_bytes.subspan(size);
        return out;
      }

      std::optional<std::int64_t> time() {
        const auto at = take<std::int64_t>();
        return at == std::numeric_limits<std::int64_t>::min() ? std::nullopt : std::optional(at);
      }

    private:
      std::span<const std::uint8_t> m_bytes;
      bool m_whole = true;
    };
  } // namespace

  std::vector<Remark> readRemarks(std::span<const std::uint8_t> bytes, std::size_t count) {
    Reader r(bytes);
    std::vector<Remark> out;
    for (std::size_t i = 0; i < count && r.whole(); ++i) {
      Remark mark;
      mark.id = r.take<std::uint32_t>();
      mark.page = r.take<std::uint32_t>();
      mark.kind = r.take<std::uint32_t>();
      mark.rgb = r.take<std::uint32_t>();
      mark.done = r.take<std::uint32_t>() != 0;
      mark.area = r.take<RectF>();
      mark.time = r.time();
      mark.author = r.text();
      mark.text = r.text();
      mark.quote = r.text();
      const auto answers = r.take<std::uint32_t>();
      for (std::uint32_t k = 0; k < answers && r.whole(); ++k) {
        Answer answer;
        answer.id = r.take<std::uint32_t>();
        answer.time = r.time();
        answer.author = r.text();
        answer.text = r.text();
        mark.answers.push_back(std::move(answer));
      }
      out.push_back(std::move(mark));
    }
    return r.whole() ? out : std::vector<Remark>{};
  }

  RemarkOrder remarkOrder(const std::vector<Remark>& remarks) {
    RemarkOrder out;
    for (std::size_t i = 0; i < remarks.size(); ++i) {
      (remarks[i].done ? out.done : out.open).push_back(i);
    }
    return out;
  }

} // namespace viewer
