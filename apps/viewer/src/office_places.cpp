#include "office_places.h"

#include <cmath>
#include <cstring>

namespace viewer {

  std::optional<std::vector<OfficePlace>> readOfficePlaces(std::span<const std::uint8_t> bytes, std::size_t count, std::size_t pages) {
    struct Record {
      std::uint32_t why;
      std::uint32_t page;
      std::uint32_t last;
      RectF area;
    };
    static_assert(sizeof(Record) == 28);
    if (bytes.size() / sizeof(Record) != count || bytes.size() % sizeof(Record) != 0) {
      return std::nullopt;
    }
    std::vector<OfficePlace> out;
    out.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
      Record r{};
      std::memcpy(&r, bytes.data() + i * sizeof(Record), sizeof(Record));
      const bool sound = r.why >= 1 && r.why <= static_cast<std::uint32_t>(OfficePlace::Why::Lost) && r.page <= r.last && r.last < pages && std::isfinite(r.area.x0) && std::isfinite(r.area.y0)
          && std::isfinite(r.area.x1) && std::isfinite(r.area.y1) && r.area.x0 < r.area.x1 && r.area.y0 < r.area.y1;
      if (!sound) {
        return std::nullopt;
      }
      out.push_back({.why = static_cast<OfficePlace::Why>(r.why), .page = r.page, .last = r.last, .area = r.area});
    }
    return out;
  }

} // namespace viewer
