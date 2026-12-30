#include "render/live/live_svg.h"

#include "core/log.h"

#include <algorithm>
#include <atomic>
#include <cairo.h>
#include <charconv>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <numbers>
#include <ranges>
#include <system_error>
#include <utility>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wold-style-cast"
#pragma GCC diagnostic ignored "-Wuseless-cast"
#include <librsvg/rsvg.h>
#pragma GCC diagnostic pop

namespace live {

  namespace {

    constexpr Logger kLog("live-svg");
    // A picture is never larger than this on a side: any GPU takes it.
    constexpr int kMaxSide = 8192;

    struct Element {
      std::string_view name;
      std::vector<std::pair<std::string_view, std::string_view>> attributes;
      std::size_t start = 0;    // of "<name"
      std::size_t open = 0;     // after the start tag's ">"
      std::size_t close = 0;    // of "</name"; == open when empty
      std::size_t end = 0;      // after the element
      int parent = -1;
      std::vector<int> children;
      std::vector<Motion> motions;
      std::vector<Motion> fades;
      bool sum = false;         // the motions come after the transform attribute, not in its place
      bool movesInside = false; // it or something in it moves

      [[nodiscard]] std::optional<std::string_view> get(std::string_view key) const {
        const auto it = std::ranges::find(attributes, key, &std::pair<std::string_view, std::string_view>::first);
        return it != attributes.end() ? std::optional(it->second) : std::nullopt;
      }
    };

    constexpr bool space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

    std::string_view trim(std::string_view s) {
      while (!s.empty() && space(s.front())) {
        s.remove_prefix(1);
      }
      while (!s.empty() && space(s.back())) {
        s.remove_suffix(1);
      }
      return s;
    }

    // The elements of an XML text, by place. No entity is expanded and nothing is copied; librsvg is the parser that
    // decides whether the file is well formed.
    std::expected<std::vector<Element>, std::string> scan(std::string_view text, const SvgLimits& limits) {
      std::vector<Element> all;
      std::vector<int> open;
      std::size_t at = 0;
      const auto skipTo = [&](std::string_view mark) {
        const std::size_t end = text.find(mark, at);
        at = end == std::string_view::npos ? text.size() : end + mark.size();
        return end != std::string_view::npos;
      };
      while ((at = text.find('<', at)) != std::string_view::npos) {
        const std::string_view rest = text.substr(at);
        if (rest.starts_with("<!--")) {
          at += 4;
          skipTo("-->");
          continue;
        }
        if (rest.starts_with("<![CDATA[")) {
          skipTo("]]>");
          continue;
        }
        if (rest.starts_with("<?")) {
          skipTo("?>");
          continue;
        }
        if (rest.starts_with("<!")) {
          const std::size_t end = text.find('>', at);
          if (end == std::string_view::npos || text.substr(at, end - at).contains('[')) {
            return std::unexpected("a document type with its own entities");
          }
          at = end + 1;
          continue;
        }
        if (rest.starts_with("</")) {
          const std::size_t end = text.find('>', at);
          if (end == std::string_view::npos || open.empty()) {
            return std::unexpected("an end tag without its start");
          }
          Element& e = all[static_cast<std::size_t>(open.back())];
          if (trim(text.substr(at + 2, end - at - 2)) != e.name) {
            return std::unexpected("tags that cross");
          }
          e.close = at;
          e.end = at = end + 1;
          open.pop_back();
          continue;
        }
        Element e{.start = at};
        ++at;
        const std::size_t nameStart = at;
        while (at < text.size() && !space(text[at]) && text[at] != '>' && text[at] != '/') {
          ++at;
        }
        e.name = text.substr(nameStart, at - nameStart);
        if (e.name.empty()) {
          return std::unexpected("a tag without a name");
        }
        bool closed = false;
        while (true) {
          while (at < text.size() && space(text[at])) {
            ++at;
          }
          if (at >= text.size()) {
            return std::unexpected("a tag that does not end");
          }
          if (text[at] == '>') {
            ++at;
            break;
          }
          if (text[at] == '/') {
            if (at + 1 >= text.size() || text[at + 1] != '>') {
              return std::unexpected("a stray slash");
            }
            at += 2;
            closed = true;
            break;
          }
          const std::size_t keyStart = at;
          while (at < text.size() && !space(text[at]) && text[at] != '=' && text[at] != '>') {
            ++at;
          }
          const std::string_view key = text.substr(keyStart, at - keyStart);
          while (at < text.size() && space(text[at])) {
            ++at;
          }
          if (at >= text.size() || text[at] != '=') {
            return std::unexpected("an attribute without a value");
          }
          ++at;
          while (at < text.size() && space(text[at])) {
            ++at;
          }
          if (at >= text.size() || (text[at] != '"' && text[at] != '\'')) {
            return std::unexpected("an attribute without quotes");
          }
          const char quote = text[at++];
          const std::size_t end = text.find(quote, at);
          if (end == std::string_view::npos) {
            return std::unexpected("a value that does not end");
          }
          e.attributes.emplace_back(key, text.substr(at, end - at));
          at = end + 1;
        }
        e.open = e.close = e.end = at;
        if (all.size() >= limits.elements) {
          return std::unexpected("too many elements");
        }
        const int index = static_cast<int>(all.size());
        if (!open.empty()) {
          e.parent = open.back();
          all[static_cast<std::size_t>(e.parent)].children.push_back(index);
        } else if (!all.empty()) {
          return std::unexpected("more than one root");
        }
        all.push_back(std::move(e));
        if (!closed) {
          if (open.size() >= limits.depth) {
            return std::unexpected("groups too deep");
          }
          open.push_back(index);
        }
      }
      if (!open.empty() || all.empty() || all.front().name != "svg") {
        return std::unexpected("not one svg element");
      }
      return all;
    }

    // Takes a number from the front of `s`, with the commas and spaces before it.
    std::optional<double> number(std::string_view& s) {
      while (!s.empty() && (space(s.front()) || s.front() == ',')) {
        s.remove_prefix(1);
      }
      if (s.starts_with('+')) {
        s.remove_prefix(1);
      }
      double value = 0.0;
      const auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), value);
      if (error != std::errc{} || !std::isfinite(value) || std::abs(value) > 1e7) {
        return std::nullopt;
      }
      s.remove_prefix(static_cast<std::size_t>(end - s.data()));
      return value;
    }

    // A plain length: a number, or px.
    std::optional<double> length(std::string_view s) {
      s = trim(s);
      const auto value = number(s);
      return value.has_value() && (s.empty() || s == "px") ? value : std::nullopt;
    }

    std::optional<Mat3> transformOf(std::string_view s) {
      Mat3 out = Mat3::identity();
      while (true) {
        while (!s.empty() && (space(s.front()) || s.front() == ',')) {
          s.remove_prefix(1);
        }
        if (s.empty()) {
          return out;
        }
        const std::size_t paren = s.find('(');
        const std::size_t end = s.find(')');
        if (paren == std::string_view::npos || end == std::string_view::npos || end < paren) {
          return std::nullopt;
        }
        const std::string_view name = trim(s.substr(0, paren));
        std::string_view inside = s.substr(paren + 1, end - paren - 1);
        s.remove_prefix(end + 1);
        std::vector<float> v;
        while (!trim(inside).empty()) {
          const auto value = number(inside);
          if (!value.has_value() || v.size() == 6) {
            return std::nullopt;
          }
          v.push_back(static_cast<float>(*value));
        }
        const float degree = std::numbers::pi_v<float> / 180.0F;
        Mat3 m;
        if (name == "matrix" && v.size() == 6) {
          m.m = {v[0], v[1], 0.0F, v[2], v[3], 0.0F, v[4], v[5], 1.0F};
        } else if (name == "translate" && (v.size() == 1 || v.size() == 2)) {
          m = Mat3::translation(v[0], v.size() == 2 ? v[1] : 0.0F);
        } else if (name == "scale" && (v.size() == 1 || v.size() == 2)) {
          m = Mat3::scale(v[0], v.back());
        } else if (name == "rotate" && (v.size() == 1 || v.size() == 3)) {
          m = Motion::matrix(Motion::Kind::Rotate, {v[0], v.size() == 3 ? v[1] : 0.0F, v.size() == 3 ? v[2] : 0.0F});
        } else if (name == "skewX" && v.size() == 1) {
          m.m[3] = std::tan(v[0] * degree);
        } else if (name == "skewY" && v.size() == 1) {
          m.m[1] = std::tan(v[0] * degree);
        } else {
          return std::nullopt;
        }
        out = out * m;
      }
    }

    // "4s", "250ms", "1.5min", "0:02:30".
    std::optional<double> seconds(std::string_view s) {
      s = trim(s);
      if (s.contains(':')) {
        double total = 0.0;
        while (true) {
          const auto value = number(s);
          if (!value.has_value() || *value < 0.0) {
            return std::nullopt;
          }
          total = total * 60.0 + *value;
          if (s.empty()) {
            return total;
          }
          if (s.front() != ':') {
            return std::nullopt;
          }
          s.remove_prefix(1);
        }
      }
      const auto value = number(s);
      if (!value.has_value()) {
        return std::nullopt;
      }
      s = trim(s);
      const double unit = s.empty() || s == "s" ? 1.0 : s == "ms" ? 0.001 : s == "min" ? 60.0 : s == "h" ? 3600.0 : 0.0;
      return unit > 0.0 ? std::optional(*value * unit) : std::nullopt;
    }

    std::vector<std::string_view> list(std::string_view s) {
      std::vector<std::string_view> out;
      while (!trim(s).empty() && out.size() < 1024) {
        const std::size_t end = s.find(';');
        const std::string_view item = trim(s.substr(0, end));
        if (!item.empty()) {
          out.push_back(item);
        }
        s = end == std::string_view::npos ? std::string_view{} : s.substr(end + 1);
      }
      return out;
    }

    std::optional<std::array<float, 3>> valueOf(Motion::Kind kind, std::string_view s) {
      std::vector<float> v;
      while (!trim(s).empty()) {
        const auto value = number(s);
        if (!value.has_value() || v.size() == 3) {
          return std::nullopt;
        }
        v.push_back(static_cast<float>(*value));
      }
      if (v.empty()) {
        return std::nullopt;
      }
      const std::size_t given = v.size();
      v.resize(3, 0.0F);
      if (kind == Motion::Kind::Scale && given == 1) {
        v[1] = v[0];
      }
      if (kind == Motion::Kind::Rotate && given == 2) {
        return std::nullopt;
      }
      return std::array<float, 3>{v[0], v[1], v[2]};
    }

    // An animation that this can play, or nothing.
    std::optional<Motion> motionOf(const Element& e) {
      Motion out;
      if (e.name == "animateTransform") {
        const std::string_view type = e.get("type").value_or("translate");
        if (type == "translate") {
          out.kind = Motion::Kind::Translate;
        } else if (type == "rotate") {
          out.kind = Motion::Kind::Rotate;
        } else if (type == "scale") {
          out.kind = Motion::Kind::Scale;
        } else {
          return std::nullopt;
        }
      } else if (e.name == "animate" && e.get("attributeName") == "opacity") {
        out.kind = Motion::Kind::Opacity;
      } else {
        return std::nullopt;
      }
      if (e.get("href").has_value() || e.get("xlink:href").has_value() || e.get("repeatCount") != "indefinite"
          || e.get("accumulate") == "sum") {
        return std::nullopt;
      }
      const auto duration = seconds(e.get("dur").value_or(""));
      const auto begin = seconds(e.get("begin").value_or("0s"));
      if (!duration.has_value() || !begin.has_value() || *duration < 0.05) {
        return std::nullopt;
      }
      out.duration = *duration;
      out.begin = *begin;

      if (const auto values = e.get("values"); values.has_value()) {
        for (const std::string_view item : list(*values)) {
          const auto value = valueOf(out.kind, item);
          if (!value.has_value()) {
            return std::nullopt;
          }
          out.values.push_back(*value);
        }
      } else {
        const auto from = valueOf(out.kind, e.get("from").value_or(out.kind == Motion::Kind::Scale ? "1" : "0"));
        auto to = valueOf(out.kind, e.get("to").value_or(""));
        if (const auto by = valueOf(out.kind, e.get("by").value_or("")); !to.has_value() && by.has_value() && from) {
          to = std::array<float, 3>{(*from)[0] + (*by)[0], (*from)[1] + (*by)[1], (*from)[2] + (*by)[2]};
        }
        if (!from.has_value() || !to.has_value()) {
          return std::nullopt;
        }
        out.values = {*from, *to};
      }
      if (out.values.empty()) {
        return std::nullopt;
      }
      const std::string_view mode = e.get("calcMode").value_or("linear");
      out.discrete = mode == "discrete";
      const std::size_t count = out.values.size();
      if (const auto times = e.get("keyTimes"); times.has_value() && mode != "paced") {
        double last = 0.0;
        for (std::string_view item : list(*times)) {
          const auto value = number(item);
          if (!value.has_value() || *value < last || *value > 1.0) {
            return std::nullopt;
          }
          out.times.push_back(last = *value);
        }
        if (out.times.size() != count || out.times.front() != 0.0) {
          return std::nullopt;
        }
      } else {
        const std::size_t steps = out.discrete ? count : std::max<std::size_t>(count - 1, 1);
        for (std::size_t i = 0; i < count; ++i) {
          out.times.push_back(static_cast<double>(i) / static_cast<double>(steps));
        }
      }
      if (mode == "spline") {
        for (std::string_view item : list(e.get("keySplines").value_or(""))) {
          std::array<float, 4> spline{};
          for (float& part : spline) {
            const auto value = number(item);
            if (!value.has_value() || *value < 0.0 || *value > 1.0) {
              return std::nullopt;
            }
            part = static_cast<float>(*value);
          }
          out.splines.push_back(spline);
        }
        if (out.splines.size() + 1 != count) {
          return std::nullopt;
        }
      }
      // Endless but the same all the time.
      const bool changes = std::ranges::any_of(out.values, [&](const auto& v) { return v != out.values.front(); });
      return changes ? std::optional(std::move(out)) : std::nullopt;
    }

    [[nodiscard]] bool isGroup(const Element& e) { return e.name == "g" || e.name == "a"; }

    // A group can be taken apart only when it draws its content one by one.
    [[nodiscard]] bool separable(const Element& e) {
      for (const auto& [key, value] : e.attributes) {
        if (key == "opacity" || key == "filter" || key == "mask" || key == "clip-path" || key == "style"
            || key == "class" || key == "display" || key == "visibility" || key == "transform-origin") {
          return false;
        }
      }
      return true;
    }

    [[nodiscard]] bool isAnimation(const Element& e) {
      return e.name == "animate" || e.name == "animateTransform" || e.name == "animateMotion" || e.name == "set"
          || e.name == "animateColor";
    }

    // What is drawn nowhere by itself, and what others refer to.
    [[nodiscard]] bool isDefinition(const Element& e) {
      static constexpr std::array<std::string_view, 15> kNames{
          "defs", "style", "title", "desc", "metadata", "linearGradient", "radialGradient", "pattern", "clipPath",
          "mask", "filter", "symbol", "marker", "script", "view"};
      return std::ranges::contains(kNames, e.name);
    }

    struct Ink {
      std::array<std::uint8_t, 3> color{};
      double alpha = 1.0;
      double width = 1.0;
      bool drawn = false;
    };

    std::optional<std::array<std::uint8_t, 3>> colorOf(std::string_view s) {
      s = trim(s);
      if (s == "white") {
        return std::array<std::uint8_t, 3>{255, 255, 255};
      }
      if (s == "black") {
        return std::array<std::uint8_t, 3>{0, 0, 0};
      }
      if (!s.starts_with('#') || (s.size() != 4 && s.size() != 7)) {
        return std::nullopt;
      }
      unsigned value = 0;
      const auto [end, error] = std::from_chars(s.data() + 1, s.data() + s.size(), value, 16);
      if (error != std::errc{} || end != s.data() + s.size()) {
        return std::nullopt;
      }
      if (s.size() == 4) {
        return std::array<std::uint8_t, 3>{
            static_cast<std::uint8_t>(((value >> 8U) & 15U) * 17U), static_cast<std::uint8_t>(((value >> 4U) & 15U) * 17U),
            static_cast<std::uint8_t>((value & 15U) * 17U)};
      }
      return std::array<std::uint8_t, 3>{
          static_cast<std::uint8_t>(value >> 16U), static_cast<std::uint8_t>((value >> 8U) & 255U),
          static_cast<std::uint8_t>(value & 255U)};
    }

    struct Pen {
      bool fill = true; // the initial value: black
      Ink ink;
    };

    class Reader {
    public:
      Reader(std::string_view text, std::vector<Element> elements, int width, int height, const SvgLimits& limits)
          : m_text(text), m_all(std::move(elements)), m_screenWidth(width), m_screenHeight(height), m_limits(limits) {}

      std::expected<std::shared_ptr<const Scene>, std::string> read();

    private:
      // Something to draw in one go: elements next to each other that move together.
      struct Unit {
        std::vector<int> elements;
        std::vector<int> path; // the groups that move them, and the element itself when it moves
        bool moves = false;
        bool lines = false;
      };

      [[nodiscard]] const Element& at(int i) const { return m_all[static_cast<std::size_t>(i)]; }
      [[nodiscard]] Element& at(int i) { return m_all[static_cast<std::size_t>(i)]; }

      bool box();
      void findMotions();
      void collect(int index, std::vector<int>& path);
      [[nodiscard]] std::shared_ptr<const Step> stepOf(int index);
      bool linesOf(int index, const Pen& inherited, const Mat3& place, float tolerance, std::vector<Vertex>* out) const;
      [[nodiscard]] static bool pen(const Element& e, Pen& pen);
      [[nodiscard]] std::optional<Pen> penAt(int index) const;
      std::expected<Part, std::string> draw(const Unit& unit, float& budget);
      [[nodiscard]] std::string documentOf(const Unit& unit, const DamageRect& view, int width, int height) const;
      void write(std::string& out, int index, const std::vector<bool>& keep, int from) const;
      [[nodiscard]] std::optional<DamageRect> reach(const Part& part) const;

      std::string_view m_text;
      std::vector<Element> m_all;
      int m_screenWidth;
      int m_screenHeight;
      SvgLimits m_limits;
      double m_x = 0.0;
      double m_y = 0.0;
      double m_width = 0.0;
      double m_height = 0.0;
      bool m_styled = false; // a style sheet can colour anything
      std::size_t m_skipped = 0;
      std::vector<Unit> m_units;
      std::map<int, std::shared_ptr<const Step>> m_steps;
    };

    bool Reader::box() {
      const Element& root = m_all.front();
      if (auto view = root.get("viewBox"); view.has_value()) {
        const auto x = number(*view);
        const auto y = number(*view);
        const auto w = number(*view);
        const auto h = number(*view);
        if (!x || !y || !w || !h || *w <= 0.0 || *h <= 0.0) {
          return false;
        }
        m_x = *x;
        m_y = *y;
        m_width = *w;
        m_height = *h;
        return true;
      }
      const auto w = length(root.get("width").value_or(""));
      const auto h = length(root.get("height").value_or(""));
      if (!w || !h || *w <= 0.0 || *h <= 0.0) {
        return false;
      }
      m_width = *w;
      m_height = *h;
      return true;
    }

    void Reader::findMotions() {
      for (std::size_t i = 1; i < m_all.size(); ++i) {
        Element& e = m_all[i];
        if (e.name == "style") {
          m_styled = true;
        }
        if (!isAnimation(e)) {
          continue;
        }
        auto motion = motionOf(e);
        // What it moves, and the groups around that, must come apart.
        bool usable = motion.has_value() && e.parent > 0 && !isDefinition(at(e.parent));
        for (int up = usable ? at(e.parent).parent : 0; usable && up > 0; up = at(up).parent) {
          usable = isGroup(at(up)) && separable(at(up)) && transformOf(at(up).get("transform").value_or("")).has_value();
        }
        Element& owner = at(std::max(e.parent, 0));
        if (usable && motion->kind != Motion::Kind::Opacity) {
          const bool sum = e.get("additive") == "sum";
          usable = !owner.get("transform-origin").has_value()
              && transformOf(owner.get("transform").value_or("")).has_value() && !owner.get("style").has_value();
          if (usable && owner.motions.empty()) {
            owner.sum = sum;
          } else if (usable && !sum) {
            // The later one takes the place of all before it.
            owner.motions.clear();
            owner.sum = false;
          }
        } else if (usable) {
          usable = !owner.get("style").has_value() && !owner.get("class").has_value();
        }
        if (!usable) {
          ++m_skipped;
          continue;
        }
        if (motion->kind == Motion::Kind::Opacity) {
          owner.fades = {std::move(*motion)};
        } else {
          owner.motions.push_back(std::move(*motion));
        }
        for (int up = e.parent; up >= 0; up = at(up).parent) {
          at(up).movesInside = true;
        }
      }
      // A fading group is one picture: what moves in it stands still.
      const std::function<void(int)> still = [&](int i) {
        for (const int child : at(i).children) {
          if (at(child).movesInside) {
            at(child).motions.clear();
            at(child).fades.clear();
            at(child).movesInside = false;
            still(child);
          }
        }
      };
      for (std::size_t i = 1; i < m_all.size(); ++i) {
        if (!m_all[i].fades.empty()) {
          still(static_cast<int>(i));
        }
      }
    }

    void Reader::collect(int index, std::vector<int>& path) {
      for (const int child : at(index).children) {
        const Element& e = at(child);
        if (isAnimation(e) || isDefinition(e)) {
          continue;
        }
        const bool own = !e.motions.empty() || !e.fades.empty();
        const bool inside = std::ranges::any_of(e.children, [this](int c) { return at(c).movesInside; });
        if (inside) {
          path.push_back(child);
          collect(child, path);
          path.pop_back();
          continue;
        }
        Unit unit{.elements = {child}, .path = path};
        if (own) {
          unit.path.push_back(child);
        }
        unit.moves = std::ranges::any_of(unit.path, [this](int i) {
          return !at(i).motions.empty() || !at(i).fades.empty();
        });
        if (unit.moves) {
          const auto inherited = penAt(e.parent);
          unit.lines = !m_styled && inherited.has_value() && linesOf(child, *inherited, Mat3::identity(), 1.0F, nullptr);
        } else {
          // Steady: the groups around it stay in its own small document.
          unit.path.clear();
        }
        const bool same = !m_units.empty() && !own && !unit.lines && !m_units.back().lines
            && m_units.back().path == unit.path && m_units.back().moves == unit.moves;
        if (same) {
          m_units.back().elements.push_back(child);
        } else {
          m_units.push_back(std::move(unit));
        }
      }
    }

    std::shared_ptr<const Step> Reader::stepOf(int index) {
      auto& step = m_steps[index];
      if (step == nullptr) {
        const Element& e = at(index);
        auto made = std::make_shared<Step>();
        made->rest = transformOf(e.get("transform").value_or("")).value_or(Mat3::identity());
        made->placed = e.sum || e.motions.empty() ? made->rest : Mat3::identity();
        made->motions = e.motions;
        step = std::move(made);
      }
      return step;
    }

    // Reads the paint of `e` onto what it inherits; false when it paints in a way that lines cannot show.
    bool Reader::pen(const Element& e, Pen& pen) {
      for (const auto& [key, value] : e.attributes) {
        if (key == "fill") {
          pen.fill = trim(value) != "none";
        } else if (key == "stroke") {
          pen.ink.drawn = trim(value) != "none";
          if (pen.ink.drawn) {
            const auto color = colorOf(value);
            if (!color.has_value()) {
              return false;
            }
            pen.ink.color = *color;
          }
        } else if (key == "stroke-width" || key == "stroke-opacity" || key == "opacity") {
          const auto number = length(value);
          if (!number.has_value() || *number < 0.0) {
            return false;
          }
          if (key == "stroke-width") {
            pen.ink.width = *number;
          } else if (key == "stroke-opacity") {
            pen.ink.alpha = std::min(*number, 1.0);
          } else if (isGroup(e)) {
            return false; // of the whole group at once
          }
        } else if (key == "style" || key == "class" || key == "stroke-dasharray" || key == "stroke-linecap"
                   || key == "filter" || key == "mask" || key == "clip-path" || key == "vector-effect"
                   || key == "display" || key == "visibility" || key == "transform-origin" || key.starts_with("marker")) {
          return false;
        }
      }
      return true;
    }

    // The paint that the content of `index` inherits.
    std::optional<Pen> Reader::penAt(int index) const {
      std::vector<int> way;
      for (int up = index; up >= 0; up = at(up).parent) {
        way.push_back(up);
      }
      Pen out;
      for (const int i : way | std::views::reverse) {
        if (!pen(at(i), out)) {
          return std::nullopt;
        }
      }
      return out;
    }

    // The outline of a shape as points; closed ones end where they start.
    bool outline(const Element& e, float tolerance, std::vector<Vec2>& points, bool& closed) {
      const auto get = [&e](std::string_view key, double fallback) -> std::optional<double> {
        const auto value = e.get(key);
        return value.has_value() ? length(*value) : std::optional(fallback);
      };
      if (e.name == "circle" || e.name == "ellipse") {
        const auto cx = get("cx", 0.0);
        const auto cy = get("cy", 0.0);
        const auto rx = e.name == "circle" ? get("r", 0.0) : get("rx", 0.0);
        const auto ry = e.name == "circle" ? rx : get("ry", 0.0);
        if (!cx || !cy || !rx || !ry || *rx < 0.0 || *ry < 0.0) {
          return false;
        }
        const double r = std::max(*rx, *ry);
        if (r <= 0.0) {
          return true;
        }
        const double step = std::acos(std::clamp(1.0 - static_cast<double>(tolerance) / r, -1.0, 1.0)) * 2.0;
        const int count = std::clamp(static_cast<int>(std::ceil(2.0 * std::numbers::pi / std::max(step, 1e-3))), 12, 1024);
        for (int i = 0; i < count; ++i) {
          const double a = 2.0 * std::numbers::pi * i / count;
          points.push_back({static_cast<float>(*cx + *rx * std::cos(a)), static_cast<float>(*cy + *ry * std::sin(a))});
        }
        closed = true;
        return true;
      }
      if (e.name == "line") {
        const auto x1 = get("x1", 0.0);
        const auto y1 = get("y1", 0.0);
        const auto x2 = get("x2", 0.0);
        const auto y2 = get("y2", 0.0);
        if (!x1 || !y1 || !x2 || !y2) {
          return false;
        }
        points = {{static_cast<float>(*x1), static_cast<float>(*y1)}, {static_cast<float>(*x2), static_cast<float>(*y2)}};
        return true;
      }
      return false;
    }

    bool Reader::linesOf(
        int index, const Pen& inherited, const Mat3& place, float tolerance, std::vector<Vertex>* out
    ) const {
      const Element& e = at(index);
      if (isAnimation(e) || e.name == "title" || e.name == "desc") {
        return true;
      }
      Pen pen = inherited;
      if (!Reader::pen(e, pen)) {
        return false;
      }
      if (isGroup(e)) {
        return std::ranges::all_of(e.children, [&](int child) {
          Mat3 inner = place;
          if (!isGroup(at(child)) && !at(child).motions.empty()) {
            return false;
          }
          const auto own = transformOf(at(child).get("transform").value_or(""));
          if (!own.has_value()) {
            return false;
          }
          inner = inner * *own;
          return linesOf(child, pen, inner, tolerance, out);
        });
      }
      std::vector<Vec2> points;
      bool closed = false;
      if (pen.fill || !outline(e, tolerance, points, closed)) {
        return false;
      }
      double alpha = pen.ink.alpha;
      if (e.fades.empty()) {
        alpha *= std::min(length(e.get("opacity").value_or("1")).value_or(1.0), 1.0);
      }
      if (out == nullptr || !pen.ink.drawn || pen.ink.width <= 0.0 || alpha <= 0.0 || points.size() < 2) {
        return true;
      }
      if (out->size() + points.size() * 2 > m_limits.vertices) {
        return false;
      }
      const float half = static_cast<float>(pen.ink.width) / 2.0F;
      std::array<std::uint8_t, 4> color{};
      for (std::size_t i = 0; i < 3; ++i) {
        color[i] = static_cast<std::uint8_t>(std::lround(pen.ink.color[i] * alpha));
      }
      color[3] = static_cast<std::uint8_t>(std::lround(255.0 * alpha));
      const std::size_t n = points.size();
      const std::size_t count = closed ? n + 1 : n;
      const Mat3 turn = [&] {
        Mat3 m = place;
        m.m[6] = m.m[7] = 0.0F;
        return m;
      }();
      const std::size_t first = out->size();
      for (std::size_t i = 0; i < count; ++i) {
        const Vec2 p = points[i % n];
        const Vec2 before = points[closed ? (i + n - 1) % n : i == 0 ? 0 : i - 1];
        const Vec2 after = points[closed ? (i + 1) % n : std::min(i + 1, n - 1)];
        const float dx = after.x - before.x;
        const float dy = after.y - before.y;
        const float size = std::max(std::hypot(dx, dy), 1e-6F);
        const Vec2 q = place.transformPoint(p.x, p.y);
        const Vec2 normal = turn.transformPoint(-dy / size * half, dx / size * half);
        for (const float side : {-1.0F, 1.0F}) {
          out->push_back({.x = q.x, .y = q.y, .nx = normal.x * side, .ny = normal.y * side, .side = side, .color = color});
        }
        if (i == 0 && first > 0) {
          // The strip jumps here: triangles without an area.
          const Vertex last = (*out)[first - 1];
          const Vertex next = (*out)[first];
          out->insert(out->begin() + static_cast<std::ptrdiff_t>(first), {last, next});
        }
      }
      return true;
    }

    // Where the part's pixels can be seen at some time, before its steps.
    std::optional<DamageRect> Reader::reach(const Part& part) const {
      double longest = 0.0;
      for (const auto& step : part.steps) {
        for (const Motion& motion : step->motions) {
          longest = std::max(longest, motion.begin + motion.duration);
        }
      }
      const float scale = std::max(
          static_cast<float>(m_screenWidth) / static_cast<float>(m_width),
          static_cast<float>(m_screenHeight) / static_cast<float>(m_height)
      );
      // All of the drawing: how much of it a screen crops is not known for every fill mode.
      const DamageRect screen{.x0 = 0.0F, .y0 = 0.0F, .x1 = static_cast<float>(m_width), .y1 = static_cast<float>(m_height)};
      std::optional<DamageRect> out;
      constexpr int kLooks = 480;
      for (int i = 0; i <= (longest > 0.0 ? kLooks : 0); ++i) {
        // Several rounds, for motions of different lengths.
        const double t = longest * 5.0 * i / kLooks;
        const Mat3 now = part.transform(t);
        if (std::abs(now.determinant()) < 1e-6F) {
          continue;
        }
        const Mat3 back = now.inverse();
        for (const float x : {screen.x0, screen.x1}) {
          for (const float y : {screen.y0, screen.y1}) {
            const Vec2 p = back.transformPoint(x, y);
            const DamageRect point{.x0 = p.x, .y0 = p.y, .x1 = p.x, .y1 = p.y};
            out = out.has_value() ? DamageRect{.x0 = std::min(out->x0, point.x0), .y0 = std::min(out->y0, point.y0),
                                               .x1 = std::max(out->x1, point.x1), .y1 = std::max(out->y1, point.y1)}
                                  : point;
          }
        }
      }
      if (out.has_value() && longest > 0.0) {
        // Between two looks.
        const float margin = std::max({out->x1 - out->x0, out->y1 - out->y0, 8.0F / scale}) * 0.02F;
        out->x0 -= margin;
        out->y0 -= margin;
        out->x1 += margin;
        out->y1 += margin;
      }
      return out;
    }

    // The start tag of `e` without these attributes.
    void tagWithout(std::string& out, const Element& e, std::initializer_list<std::string_view> drop) {
      out += '<';
      out += e.name;
      for (const auto& [key, value] : e.attributes) {
        if (!std::ranges::contains(drop, key)) {
          const char quote = value.contains('"') ? '\'' : '"';
          out += std::format(" {}={}{}{}", key, quote, value, quote);
        }
      }
    }

    // Copies element `index` with only what `keep` marks and all definitions. The transforms from the root down to
    // `from` are left out: the part's steps are those.
    void Reader::write(std::string& out, int index, const std::vector<bool>& keep, int from) const {
      const Element& e = at(index);
      std::size_t copied = e.open;
      for (const int child : e.children) {
        const Element& c = at(child);
        out += m_text.substr(copied, c.start - copied);
        copied = c.end;
        if (isDefinition(c)) {
          out += m_text.substr(c.start, c.end - c.start);
          continue;
        }
        if (isAnimation(c) || !keep[static_cast<std::size_t>(child)]) {
          // Definitions inside of what is left out stay known.
          for (const int inner : c.children) {
            if (isDefinition(at(inner))) {
              out += m_text.substr(at(inner).start, at(inner).end - at(inner).start);
            }
          }
          continue;
        }
        const bool moved = !c.motions.empty() || !c.fades.empty();
        const bool onPath = from >= 0;
        if (onPath || moved) {
          tagWithout(out, c, moved || onPath ? std::initializer_list<std::string_view>{"transform", c.fades.empty() ? "" : "opacity"}
                                             : std::initializer_list<std::string_view>{});
          out += '>';
        } else {
          out += m_text.substr(c.start, c.open - c.start);
          if (c.open == c.end) {
            continue; // <x/>
          }
        }
        const bool deeper = from >= 0 && child != from;
        write(out, child, keep, deeper ? from : -1);
        out += std::format("</{}>", c.name);
      }
      out += m_text.substr(copied, e.close - copied);
    }

    std::string Reader::documentOf(const Unit& unit, const DamageRect& view, int width, int height) const {
      std::vector<bool> keep(m_all.size(), false);
      const std::function<void(int)> all = [&](int i) {
        keep[static_cast<std::size_t>(i)] = true;
        for (const int child : at(i).children) {
          all(child);
        }
      };
      for (const int element : unit.elements) {
        all(element);
        for (int up = at(element).parent; up > 0; up = at(up).parent) {
          keep[static_cast<std::size_t>(up)] = true;
        }
      }
      std::string out;
      tagWithout(out, m_all.front(), {"width", "height", "viewBox", "preserveAspectRatio", "x", "y"});
      out += std::format(
          R"( width="{}" height="{}" viewBox="{} {} {} {}" preserveAspectRatio="none">)", width, height,
          view.x0 + (unit.moves ? 0.0 : m_x), view.y0 + (unit.moves ? 0.0 : m_y), view.x1 - view.x0, view.y1 - view.y0
      );
      write(out, 0, keep, unit.moves && !unit.path.empty() ? unit.path.back() : -1);
      return out + "</svg>";
    }

    struct Surface {
      cairo_surface_t* surface = nullptr;
      cairo_t* context = nullptr;
      Surface(int width, int height)
          : surface(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height)), context(cairo_create(surface)) {}
      ~Surface() {
        cairo_destroy(context);
        cairo_surface_destroy(surface);
      }
      Surface(const Surface&) = delete;
      Surface& operator=(const Surface&) = delete;
    };

    struct Handle {
      GError* error = nullptr; // before the handle, which sets it
      RsvgHandle* handle = nullptr;
      explicit Handle(const std::string& text)
          : handle(rsvg_handle_new_from_data(reinterpret_cast<const guint8*>(text.data()), text.size(), &error)) {}
      ~Handle() {
        if (handle != nullptr) {
          g_object_unref(handle);
        }
        g_clear_error(&error);
      }
      Handle(const Handle&) = delete;
      Handle& operator=(const Handle&) = delete;
      [[nodiscard]] std::string message() const { return error != nullptr ? error->message : "it does not parse"; }
    };

    std::expected<Part, std::string> Reader::draw(const Unit& unit, float& budget) {
      Part part;
      if (unit.moves) {
        // The view box starts at its own corner; the steps work in the coordinates of the file.
        auto corner = std::make_shared<Step>();
        corner->rest = corner->placed = Mat3::translation(static_cast<float>(-m_x), static_cast<float>(-m_y));
        part.steps.push_back(std::move(corner));
        // Every group on the way, moving or not.
        std::vector<int> way;
        for (int up = unit.path.back(); up > 0; up = at(up).parent) {
          way.push_back(up);
        }
        for (const int index : way | std::views::reverse) {
          part.steps.push_back(stepOf(index));
        }
        if (const Element& own = at(unit.path.back()); !own.fades.empty()) {
          part.fades = own.fades;
          part.opacity = static_cast<float>(std::clamp(length(own.get("opacity").value_or("1")).value_or(1.0), 0.0, 1.0));
        }
      }
      const float fit = std::max(
          static_cast<float>(m_screenWidth) / static_cast<float>(m_width),
          static_cast<float>(m_screenHeight) / static_cast<float>(m_height)
      );
      float largest = 1.0F;
      if (unit.moves) {
        largest = 0.0F;
        for (int i = 0; i <= 64; ++i) {
          double longest = 1.0;
          for (const auto& step : part.steps) {
            for (const Motion& motion : step->motions) {
              longest = std::max(longest, motion.begin + motion.duration);
            }
          }
          largest = std::max(largest, stretch(part.transform(longest * i / 64.0))[0]);
        }
      }

      if (unit.lines) {
        const int element = unit.elements.front();
        const bool own = unit.path.back() == element;
        const Mat3 place = own ? Mat3::identity()
                               : transformOf(at(element).get("transform").value_or("")).value_or(Mat3::identity());
        // An eighth of a pixel off a true curve.
        if (!linesOf(
                element, penAt(at(element).parent).value_or(Pen{}), place, 0.12F / std::max(fit * largest, 1e-3F), &part.lines
            )) {
          return std::unexpected("too many lines");
        }
        if (part.lines.empty()) {
          return part;
        }
        part.bounds = {.x0 = 1e9F, .y0 = 1e9F, .x1 = -1e9F, .y1 = -1e9F};
        for (const Vertex& v : part.lines) {
          part.bounds.x0 = std::min(part.bounds.x0, v.x + v.nx);
          part.bounds.y0 = std::min(part.bounds.y0, v.y + v.ny);
          part.bounds.x1 = std::max(part.bounds.x1, v.x + v.nx);
          part.bounds.y1 = std::max(part.bounds.y1, v.y + v.ny);
        }
        return part;
      }

      const DamageRect page{.x0 = 0.0F, .y0 = 0.0F, .x1 = static_cast<float>(m_width), .y1 = static_cast<float>(m_height)};
      DamageRect area = page;
      if (unit.moves) {
        const std::string whole = documentOf(unit, page, static_cast<int>(std::ceil(m_width)), static_cast<int>(std::ceil(m_height)));
        const Handle handle(whole);
        if (handle.handle == nullptr) {
          return std::unexpected(handle.message());
        }
        const RsvgRectangle viewport{.x = 0.0, .y = 0.0, .width = m_width, .height = m_height};
        RsvgRectangle ink{};
        GError* error = nullptr;
        if (rsvg_handle_get_geometry_for_layer(handle.handle, nullptr, &viewport, &ink, nullptr, &error) == FALSE) {
          const std::string message = error != nullptr ? error->message : "no size";
          g_clear_error(&error);
          return std::unexpected(message);
        }
        area = {.x0 = static_cast<float>(ink.x), .y0 = static_cast<float>(ink.y),
                .x1 = static_cast<float>(ink.x + ink.width), .y1 = static_cast<float>(ink.y + ink.height)};
        if (const auto seen = reach(part); seen.has_value()) {
          area = {.x0 = std::max(area.x0, seen->x0), .y0 = std::max(area.y0, seen->y0),
                  .x1 = std::min(area.x1, seen->x1), .y1 = std::min(area.y1, seen->y1)};
        }
      }
      if (area.empty() || !(largest > 0.0F)) {
        return part; // never seen
      }
      float scale = fit * std::min(largest, 4.0F);
      // A pixel of nothing around it, so that its edge is smooth while it moves.
      const float edge = unit.moves ? 1.5F / scale : 0.0F;
      area = {.x0 = area.x0 - edge, .y0 = area.y0 - edge, .x1 = area.x1 + edge, .y1 = area.y1 + edge};
      const float w = area.x1 - area.x0;
      const float h = area.y1 - area.y0;
      const auto screen = static_cast<float>(m_screenWidth) * static_cast<float>(m_screenHeight);
      const float room = std::max(budget, 0.05F) * screen;
      if (w * h * scale * scale > room) {
        scale = std::sqrt(room / (w * h));
      }
      scale = std::min({scale, kMaxSide / w, kMaxSide / h});
      part.width = std::clamp(static_cast<int>(std::ceil(w * scale)), 1, kMaxSide);
      part.height = std::clamp(static_cast<int>(std::ceil(h * scale)), 1, kMaxSide);
      part.bounds = area;
      budget -= static_cast<float>(part.width) * static_cast<float>(part.height) / screen;

      const std::string text = documentOf(unit, area, part.width, part.height);
      const Handle handle(text);
      if (handle.handle == nullptr) {
        return std::unexpected(handle.message());
      }
      const Surface target(part.width, part.height);
      if (cairo_surface_status(target.surface) != CAIRO_STATUS_SUCCESS) {
        return std::unexpected("no memory for its picture");
      }
      const RsvgRectangle viewport{
          .x = 0.0, .y = 0.0, .width = static_cast<double>(part.width), .height = static_cast<double>(part.height)};
      GError* error = nullptr;
      if (rsvg_handle_render_document(handle.handle, target.context, &viewport, &error) == FALSE) {
        const std::string message = error != nullptr ? error->message : "it does not draw";
        g_clear_error(&error);
        return std::unexpected(message);
      }
      cairo_surface_flush(target.surface);
      const auto* data = cairo_image_surface_get_data(target.surface);
      const auto stride = static_cast<std::size_t>(cairo_image_surface_get_stride(target.surface));
      part.pixels.resize(static_cast<std::size_t>(part.width) * static_cast<std::size_t>(part.height) * 4);
      part.opaque = true;
      std::uint8_t* to = part.pixels.data();
      for (int y = 0; y < part.height; ++y) {
        const std::uint8_t* row = data + static_cast<std::size_t>(y) * stride;
        for (int x = 0; x < part.width; ++x, row += 4, to += 4) {
          std::uint32_t pixel = 0;
          std::memcpy(&pixel, row, sizeof(pixel));
          to[0] = static_cast<std::uint8_t>(pixel >> 16U);
          to[1] = static_cast<std::uint8_t>(pixel >> 8U);
          to[2] = static_cast<std::uint8_t>(pixel);
          to[3] = static_cast<std::uint8_t>(pixel >> 24U);
          part.opaque = part.opaque && to[3] == 255;
        }
      }
      return part;
    }

    std::expected<std::shared_ptr<const Scene>, std::string> Reader::read() {
      if (!box()) {
        return std::unexpected("no size");
      }
      findMotions();
      if (m_skipped > 0) {
        kLog.info("{} of its animations stand still", m_skipped);
      }
      if (!m_all.front().movesInside) {
        return nullptr;
      }
      std::vector<int> path;
      collect(0, path);

      const auto lineParts = static_cast<std::size_t>(std::ranges::count_if(m_units, &Unit::lines));
      if (lineParts > m_limits.lineParts || m_units.size() - lineParts > m_limits.pictures) {
        return std::unexpected("too many moving parts");
      }
      std::size_t keys = 0;
      for (const Unit& unit : m_units) {
        for (const int i : unit.path) {
          for (const auto* motions : {&at(i).motions, &at(i).fades}) {
            for (const Motion& motion : *motions) {
              keys += motion.times.size();
            }
          }
        }
      }
      if (keys > m_limits.keys) {
        return std::unexpected("too much that moves");
      }
      auto scene = std::make_shared<Scene>();
      static std::atomic<std::uint64_t> lastId = 0;
      scene->id = ++lastId;
      scene->width = static_cast<float>(m_width);
      scene->height = static_cast<float>(m_height);
      float budget = m_limits.screens;
      std::size_t vertices = 0;
      for (const Unit& unit : m_units) {
        auto part = draw(unit, budget);
        if (!part.has_value()) {
          return std::unexpected(part.error());
        }
        vertices += part->lines.size();
        if (vertices > m_limits.vertices) {
          return std::unexpected("too many lines");
        }
        if (!part->pixels.empty() || !part->lines.empty()) {
          scene->parts.push_back(std::move(*part));
        }
      }
      const bool moves = std::ranges::any_of(scene->parts, &Part::moves);
      return moves ? std::move(scene) : nullptr;
    }

    std::expected<std::string, std::string> readFile(const std::filesystem::path& path, std::size_t limit) {
      std::error_code ec;
      const auto size = std::filesystem::file_size(path, ec);
      if (ec || !std::filesystem::is_regular_file(path, ec) || size > limit) {
        return std::unexpected(ec ? ec.message() : "too large");
      }
      std::ifstream file(path, std::ios::binary);
      std::string text(static_cast<std::size_t>(size), '\0');
      file.read(text.data(), static_cast<std::streamsize>(size));
      text.resize(static_cast<std::size_t>(std::max<std::streamsize>(file.gcount(), 0)));
      return text;
    }

  } // namespace

  std::expected<std::shared_ptr<const Scene>, std::string>
  readSvg(std::string_view text, int width, int height, const SvgLimits& limits) {
    if (text.size() > limits.fileBytes || width <= 0 || height <= 0) {
      return std::unexpected("too large");
    }
    if (text.starts_with("\xEF\xBB\xBF")) {
      text.remove_prefix(3);
    }
    auto elements = scan(text, limits);
    if (!elements.has_value()) {
      return std::unexpected(elements.error());
    }
    return Reader(text, std::move(*elements), width, height, limits).read();
  }

  std::expected<std::shared_ptr<const Scene>, std::string>
  readSvgFile(const std::filesystem::path& path, int width, int height, const SvgLimits& limits) {
    const auto text = readFile(path, limits.fileBytes);
    if (!text.has_value()) {
      return std::unexpected(text.error());
    }
    return readSvg(*text, width, height, limits);
  }

} // namespace live
