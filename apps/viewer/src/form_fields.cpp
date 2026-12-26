#include "form_fields.h"

#include <algorithm>
#include <cstring>
#include <set>

namespace viewer {

  std::vector<Field> readFields(std::span<const std::uint8_t> bytes, std::size_t count) {
    struct Record {
      RectF box;
      float size;
      std::uint32_t id, group, page, kind, flags, rgb, align, face, longest, value, label, options, family;
    };
    static_assert(sizeof(Record) == 5 * sizeof(float) + 13 * sizeof(std::uint32_t)); // as the helper writes it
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
      auto family = options ? text(r.family) : std::nullopt;
      if (!family || r.kind < 1 || r.kind > static_cast<std::uint32_t>(Field::Kind::Signature)) {
        return {};
      }
      Field f{.box = r.box, .size = r.size, .id = r.id, .group = r.group, .page = r.page,
              .kind = static_cast<Field::Kind>(r.kind), .flags = r.flags, .rgb = r.rgb, .align = r.align,
              .bold = (r.face & 0x100) != 0, .longest = r.longest, .value = std::move(*value), .label = std::move(*label), .family = std::move(*family)};
      for (std::size_t from = 0; from < options->size();) {
        const std::size_t end = std::min(options->find('\n', from), options->size());
        f.options.push_back(options->substr(from, end - from));
        from = end + 1;
      }
      out.push_back(std::move(f));
    }
    return out;
  }

  std::vector<std::uint8_t> makingBytes(std::span<const Making> all) {
    std::vector<std::uint8_t> out;
    const auto put = [&](const auto& v) {
      static_assert(sizeof(v) == 4);
      std::uint8_t raw[4];
      std::memcpy(raw, &v, 4);
      out.insert(out.end(), raw, raw + 4);
    };
    std::string texts;
    put(static_cast<std::uint32_t>(all.size()));
    for (const Making& m : all) {
      for (const float v : {m.box.x0, m.box.y0, m.box.x1, m.box.y1}) {
        put(v);
      }
      std::string options;
      for (const std::string& o : m.options) {
        options += (options.empty() ? "" : "\n") + o;
      }
      for (const std::size_t v : {std::size_t{m.id}, m.page, static_cast<std::size_t>(m.kind), std::size_t{m.flags}, std::size_t{m.longest},
                                  std::size_t{m.group}, static_cast<std::size_t>(m.edge), m.label.size(), options.size(),
                                  m.value ? m.value->size() + 1 : 0}) {
        put(static_cast<std::uint32_t>(v));
      }
      texts += m.label + options + m.value.value_or("");
    }
    out.insert(out.end(), texts.begin(), texts.end());
    return out;
  }

  Making makingOf(const Field& f, const RectF& box) {
    return {.box = box, .id = f.place() ? 0 : f.id, .page = f.page, .kind = f.kind, .flags = f.flags, .longest = f.longest, .group = f.group,
            .label = f.label, .options = f.options};
  }

  void sortAsRead(std::vector<Field>& fields) {
    std::ranges::stable_sort(fields, [](const Field& a, const Field& b) { return a.page != b.page ? a.page < b.page : a.box.y1 < b.box.y1; });
    for (auto row = fields.begin(); row != fields.end();) {
      const float high = row->box.y1 - row->box.y0;
      const auto end = std::find_if(row + 1, fields.end(), [&](const Field& f) {
        return f.page != row->page || f.box.y1 - row->box.y1 >= std::max(2.0F, 0.5F * std::min(high, f.box.y1 - f.box.y0));
      });
      std::stable_sort(row, end, [](const Field& a, const Field& b) { return a.box.x0 < b.box.x0; });
      row = end;
    }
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
