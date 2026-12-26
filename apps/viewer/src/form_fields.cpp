#include "form_fields.h"

#include <algorithm>
#include <cstring>
#include <set>

namespace viewer {

  std::vector<Field> readFields(std::span<const std::uint8_t> bytes, std::size_t count) {
    struct Record {
      RectF box;
      float size;
      std::uint32_t id, group, page, kind, flags, rgb, align, face, longest, value, label, options;
    };
    static_assert(sizeof(Record) == 5 * sizeof(float) + 12 * sizeof(std::uint32_t)); // as the helper writes it
    if (count > bytes.size() / sizeof(Record)) {
      return {};
    }
    std::vector<Field> out;
    out.reserve(count);
    std::size_t at = count * sizeof(Record);
    for (std::size_t i = 0; i < count; ++i) {
      Record r;
      std::memcpy(&r, bytes.data() + i * sizeof(Record), sizeof(Record));
      const auto text = [&](std::uint32_t length) -> std::optional<std::string> {
        if (length > bytes.size() - at) {
          return std::nullopt;
        }
        std::string s(bytes.begin() + static_cast<std::ptrdiff_t>(at), bytes.begin() + static_cast<std::ptrdiff_t>(at + length));
        at += length;
        return s;
      };
      auto value = text(r.value);
      auto label = value ? text(r.label) : std::nullopt;
      const auto options = label ? text(r.options) : std::nullopt;
      if (!options || r.kind < 1 || r.kind > static_cast<std::uint32_t>(Field::Kind::Signature)) {
        return {};
      }
      Field f{.box = r.box, .size = r.size, .id = r.id, .group = r.group, .page = r.page,
              .kind = static_cast<Field::Kind>(r.kind), .flags = r.flags, .rgb = r.rgb, .align = r.align,
              .face = (r.face & 0xff) == 1 ? Field::Face::Serif : (r.face & 0xff) == 2 ? Field::Face::Mono : Field::Face::Sans,
              .bold = (r.face & 0x100) != 0, .longest = r.longest, .value = std::move(*value), .label = std::move(*label)};
      for (std::size_t from = 0; from < options->size();) {
        const std::size_t end = std::min(options->find('\n', from), options->size());
        f.options.push_back(options->substr(from, end - from));
        from = end + 1;
      }
      out.push_back(std::move(f));
    }
    return out;
  }

  const Field* fieldAt(const std::vector<Field>& fields, std::size_t page, float x, float y) {
    constexpr float kReach = 14.0F; // points: a box to tick is often smaller than a fingertip
    const auto size = [](const Field& f) { return (f.box.x1 - f.box.x0) * (f.box.y1 - f.box.y0); };
    const Field* found = nullptr;
    for (const Field& f : fields) {
      if (f.page != page || !f.open()) {
        continue;
      }
      const float beside = f.button() ? std::max(0.0F, (kReach - std::min(f.box.x1 - f.box.x0, f.box.y1 - f.box.y0)) / 2.0F) : 0.0F;
      if (x >= f.box.x0 - beside && x <= f.box.x1 + beside && y >= f.box.y0 - beside && y <= f.box.y1 + beside
          && (found == nullptr || size(f) < size(*found))) {
        found = &f;
      }
    }
    return found;
  }

  namespace {
    // What stands for a question in the count: its first box; null for a box that is no question.
    template <typename Visit>
    void eachQuestion(const std::vector<Field>& fields, const Signed& isSigned, Visit visit) {
      std::set<std::uint32_t> asked;
      for (const Field& f : fields) {
        if (!f.open() || f.kind == Field::Kind::Check || !asked.insert(f.kind == Field::Kind::Radio ? f.group : f.id).second) {
          continue;
        }
        bool done = !f.value.empty();
        if (f.kind == Field::Kind::Radio) {
          done = std::ranges::any_of(fields, [&](const Field& other) {
            return other.kind == Field::Kind::Radio && other.group == f.group && !other.value.empty();
          });
        } else if (f.kind == Field::Kind::Signature) {
          done = done || isSigned(f);
        }
        if (!visit(f, done)) {
          return;
        }
      }
    }
  } // namespace

  Filled countFilled(const std::vector<Field>& fields, const Signed& isSigned) {
    Filled out;
    eachQuestion(fields, isSigned, [&](const Field&, bool done) {
      ++out.all;
      out.done += done ? 1 : 0;
      return true;
    });
    return out;
  }

  const Field* nextEmpty(const std::vector<Field>& fields, std::uint32_t after, const Signed& isSigned) {
    const Field* first = nullptr;
    const Field* next = nullptr;
    bool past = after == 0;
    eachQuestion(fields, isSigned, [&](const Field& f, bool done) {
      if (!done) {
        first = first == nullptr ? &f : first;
        if (past) {
          next = &f;
          return false;
        }
      }
      past = past || f.id == after;
      return true;
    });
    return next != nullptr ? next : first;
  }

  const Field* nextField(const std::vector<Field>& fields, std::uint32_t from, bool forward) {
    const auto at = std::ranges::find(fields, from, &Field::id);
    if (at == fields.end()) {
      return nullptr;
    }
    const Field* found = nullptr;
    for (auto i = at - fields.begin() + (forward ? 1 : -1); i >= 0 && i < std::ssize(fields); i += forward ? 1 : -1) {
      const Field& f = fields[static_cast<std::size_t>(i)];
      // One stop for the buttons of a question.
      if (f.open() && !(f.kind == Field::Kind::Radio && at->kind == Field::Kind::Radio && f.group == at->group)) {
        found = &f;
        break;
      }
    }
    return found;
  }

} // namespace viewer
