#include "notes/links.h"

#include "protocols/uri.h"

#include <algorithm>
#include <array>
#include <glib.h>
#include <set>

namespace desk::notes {

  std::size_t pastCode(std::string_view text, std::size_t at) {
    const std::size_t open = std::min(text.find_first_not_of('`', at), text.size());
    for (std::size_t i = text.find('`', open); i != std::string_view::npos;) {
      const std::size_t end = std::min(text.find_first_not_of('`', i), text.size());
      if (end - i == open - at) {
        return end;
      }
      i = text.find('`', end);
    }
    return open;
  }

  namespace {

    // A longer target is no path.
    constexpr std::size_t kMaxTarget = 4096;
    constexpr std::array<std::string_view, 3> kWebSchemes{"http://", "https://", "mailto:"};

    bool blank(char c) { return c == ' ' || c == '\t'; }

    // For each `[`, its `]` outside code spans.
    std::vector<std::size_t> brackets(std::string_view line) {
      std::vector<std::size_t> match(line.size(), std::string_view::npos);
      std::vector<std::size_t> open;
      for (std::size_t i = 0; i < line.size();) {
        if (line[i] == '`') {
          i = pastCode(line, i);
          continue;
        }
        if (line[i] == '[') {
          open.push_back(i);
        } else if (line[i] == ']' && !open.empty()) {
          match[open.back()] = i;
          open.pop_back();
        }
        i += line[i] == '\\' ? 2 : 1;
      }
      return match;
    }

    struct Destination {
      Range target;
      std::size_t end = 0; // past `)`
    };

    std::size_t pastBlanks(std::string_view text, std::size_t at) {
      while (at < text.size() && blank(text[at])) {
        ++at;
      }
      return at;
    }

    // For each place in the line, the blank or unbalanced `)` that ends a target from there; the line's size without one.
    // From the end, so that a line of unclosed links stays linear.
    std::vector<std::size_t> targetEnds(std::string_view line) {
      std::vector<std::size_t> ends(line.size() + 1, line.size());
      for (std::size_t i = line.size(); i-- > 0;) {
        if (blank(line[i]) || line[i] == ')') {
          ends[i] = i;
        } else if (line[i] == '\\') {
          ends[i] = ends[std::min(i + 2, line.size())];
        } else {
          ends[i] = ends[i + 1];
          if (line[i] == '(' && ends[i] < line.size() && line[ends[i]] == ')') {
            ends[i] = ends[ends[i] + 1];
          }
        }
      }
      return ends;
    }

    // The target that starts at `at`, inside `<>` or up to its end in `ends`. `text` is the start of the line of `ends`.
    std::optional<std::pair<Range, std::size_t>>
    targetAt(std::string_view text, const std::vector<std::size_t>& ends, std::size_t at) {
      if (at < text.size() && text[at] == '<') {
        const std::size_t close = text.substr(0, at + kMaxTarget).find('>', at + 1);
        if (close == std::string_view::npos) {
          return std::nullopt;
        }
        return std::pair{Range{at + 1, close}, close + 1};
      }
      const std::size_t end = std::min(ends[at], text.size());
      if (end - at > kMaxTarget) {
        return std::nullopt;
      }
      return std::pair{Range{at, end}, end};
    }

    // Past a `"title"`, `'title'` or `(title)` at `at`; `at` when none starts there.
    std::optional<std::size_t> pastTitle(std::string_view text, std::size_t at) {
      if (at >= text.size() || (text[at] != '"' && text[at] != '\'' && text[at] != '(')) {
        return at;
      }
      const std::size_t close = text.substr(0, at + kMaxTarget).find(text[at] == '(' ? ')' : text[at], at + 1);
      return close == std::string_view::npos ? std::nullopt : std::optional(pastBlanks(text, close + 1));
    }

    // `(target "title")` from its `(`.
    std::optional<Destination> destination(std::string_view text, const std::vector<std::size_t>& ends, std::size_t at) {
      const auto target = targetAt(text, ends, pastBlanks(text, at + 1));
      if (!target || target->first.begin >= target->first.end) {
        return std::nullopt;
      }
      const auto end = pastTitle(text, pastBlanks(text, target->second));
      if (!end || *end >= text.size() || text[*end] != ')') {
        return std::nullopt;
      }
      return Destination{target->first, *end + 1};
    }

    // `[label]: target` alone on its line.
    std::optional<Link> definition(std::string_view line) {
      const std::size_t open = pastBlanks(line, 0);
      if (open > 3 || open >= line.size() || line[open] != '[') {
        return std::nullopt;
      }
      const std::size_t close = line.find(']', open + 1);
      if (close == std::string_view::npos || close == open + 1 || close + 1 >= line.size() || line[close + 1] != ':') {
        return std::nullopt;
      }
      const auto target = targetAt(line, targetEnds(line), pastBlanks(line, close + 2));
      if (!target || target->first.begin >= target->first.end) {
        return std::nullopt;
      }
      const auto end = pastTitle(line, pastBlanks(line, target->second));
      if (!end || *end != line.size()) {
        return std::nullopt;
      }
      return Link{Link::Kind::Definition, {open, line.size()}, {open + 1, close}, target->first};
    }

    // Where the bare address that starts at `at` ends; `at` when none does.
    std::size_t addressEnd(std::string_view line, std::size_t at) {
      if (at > 0 && g_ascii_isalnum(line[at - 1]) != 0) {
        return at;
      }
      const auto scheme = std::ranges::find_if(kWebSchemes, [&](std::string_view known) {
        return line.size() - at > known.size() && g_ascii_strncasecmp(line.data() + at, known.data(), known.size()) == 0;
      });
      if (scheme == kWebSchemes.end()) {
        return at;
      }
      std::size_t end = std::min(line.find_first_of(" \t<>`", at), line.size());
      const auto unbalanced = [&](char open, char close) {
        const std::string_view address = line.substr(at, end - at);
        return std::ranges::count(address, open) < std::ranges::count(address, close);
      };
      while (end > at) {
        const char last = line[end - 1];
        if (std::string_view(".,;:!?\"'*_~").find(last) != std::string_view::npos || (last == ')' && unbalanced('(', ')'))
            || (last == ']' && unbalanced('[', ']'))) {
          --end;
        } else {
          break;
        }
      }
      // A highlight around the address.
      if (at >= 2 && line.substr(at - 2, 2) == "==" && line.substr(0, end).ends_with("==")) {
        end -= 2;
      }
      return end > at + scheme->size() ? end : at;
    }

    void scan(std::string_view line, const std::vector<std::size_t>& match, const std::vector<std::size_t>& ends,
              std::size_t from, std::size_t to, std::vector<Link>& found) {
      const std::string_view text = line.substr(0, to);
      for (std::size_t i = from; i < to;) {
        if (line[i] == '\\') {
          i += 2;
        } else if (line[i] == '`') {
          i = pastCode(text, i);
        } else if (line[i] == '[') {
          const std::size_t close = match[i];
          std::optional<Destination> target;
          if (close < to && close + 1 < to && line[close + 1] == '(') {
            target = destination(text, ends, close + 1);
          }
          if (!target) {
            ++i;
            continue;
          }
          const bool picture = i > 0 && line[i - 1] == '!' && !(i > 1 && line[i - 2] == '\\');
          found.push_back(
              {picture ? Link::Kind::Picture : Link::Kind::Words,
               {picture ? i - 1 : i, target->end},
               {i + 1, close},
               target->target}
          );
          scan(line, match, ends, i + 1, close, found);
          i = target->end;
        } else if (std::size_t end = addressEnd(text, i); end > i) {
          // A link written against an address is not part of it.
          for (std::size_t open = text.find('[', i); open < end; open = text.find('[', open + 1)) {
            const std::size_t close = match[open];
            if (close < to && close + 1 < to && line[close + 1] == '(' && destination(text, ends, close + 1)) {
              end = addressEnd(line.substr(0, open), i);
              break;
            }
          }
          if (end > i) {
            found.push_back({Link::Kind::Address, {i, end}, {i, end}, {i, end}});
            i = end;
          } else {
            ++i;
          }
        } else {
          ++i;
        }
      }
    }

    // The length of a scheme and its `:`, 0 without one. One letter is a drive, not a scheme.
    std::size_t schemeLength(std::string_view target) {
      if (target.empty() || g_ascii_isalpha(target.front()) == 0) {
        return 0;
      }
      std::size_t end = 1;
      while (end < target.size() && (g_ascii_isalnum(target[end]) != 0 || std::string_view("+.-").find(target[end]) != std::string_view::npos)) {
        ++end;
      }
      return end >= 2 && end < target.size() && target[end] == ':' ? end + 1 : 0;
    }

    std::vector<std::string> names(const std::filesystem::path& folder) {
      std::vector<std::string> out;
      for (const auto& part : folder) {
        if (!part.empty() && part != ".") {
          out.push_back(part.string());
        }
      }
      return out;
    }

    // `target` as written from the folder `from`, written for the folder `to`; segments it keeps stay as they are.
    std::string rebased(std::string_view target, bool angled, const std::vector<std::string>& from,
                        const std::vector<std::string>& to) {
      const std::size_t suffix = std::min(target.find_first_of("#?"), target.size());
      std::string_view path = target.substr(0, suffix);
      if (path.empty() || path.front() == '/' || schemeLength(target) > 0) {
        return std::string(target);
      }
      const bool dot = path.starts_with("./");
      if (dot) {
        path.remove_prefix(2);
      }
      struct Segment {
        std::string name;
        std::string written;
      };
      std::vector<Segment> at;
      for (const std::string& name : from) {
        const bool raw = angled && name.find_first_of("<>") == std::string::npos;
        at.push_back({name, raw ? name : uri::encodeComponent(name)});
      }
      for (std::size_t begin = 0; begin <= path.size();) {
        const std::size_t end = std::min(path.find('/', begin), path.size());
        const std::string_view written = path.substr(begin, end - begin);
        std::string name = uri::decodeComponent(written);
        if (name == ".." && !at.empty() && at.back().name != "..") {
          at.pop_back();
        } else if (!name.empty() && name != ".") {
          at.push_back({std::move(name), std::string(written)});
        }
        begin = end + 1;
      }
      std::size_t common = 0;
      while (common < at.size() && common < to.size() && at[common].name == to[common]) {
        ++common;
      }
      std::string out;
      const auto add = [&](std::string_view segment) {
        if (!out.empty()) {
          out += '/';
        }
        out += segment;
      };
      for (std::size_t i = common; i < to.size(); ++i) {
        add("..");
      }
      for (std::size_t i = common; i < at.size(); ++i) {
        add(at[i].written);
      }
      if (out.empty()) {
        out = ".";
      }
      if (path.ends_with('/')) {
        out += '/';
      }
      return (dot ? "./" : "") + out + std::string(target.substr(suffix));
    }

    std::string lowered(std::string_view text) {
      std::string out(text);
      std::ranges::transform(out, out.begin(), [](char c) { return g_ascii_tolower(c); });
      return out;
    }

    // The labels that `[words][label]` and `[label][]` use: a definition line nothing uses is prose.
    std::set<std::string> usedLabels(const std::vector<Line>& lines) {
      std::set<std::string> used;
      for (const Line& line : lines) {
        if (line.code) {
          continue;
        }
        const std::string_view text = line.content;
        const auto match = brackets(text);
        for (std::size_t i = 0; i < text.size(); ++i) {
          const std::size_t close = match[i];
          if (close == std::string_view::npos || close + 1 >= text.size() || match[close + 1] == std::string_view::npos) {
            continue;
          }
          const std::size_t second = close + 2;
          const std::size_t length = match[close + 1] - second;
          used.insert(lowered(length > 0 ? text.substr(second, length) : text.substr(i + 1, close - i - 1)));
        }
      }
      return used;
    }

  } // namespace

  std::vector<Link> links(std::string_view line) {
    if (const auto defined = definition(line)) {
      return {*defined};
    }
    std::vector<Link> found;
    scan(
        line, brackets(line), line.contains("](") ? targetEnds(line) : std::vector<std::size_t>{}, 0, line.size(), found
    );
    return found;
  }

  bool webAddress(std::string_view target) {
    return std::ranges::any_of(std::array<std::string_view, 3>{"http:", "https:", "mailto:"}, [&](std::string_view scheme) {
      return target.size() > scheme.size() && g_ascii_strncasecmp(target.data(), scheme.data(), scheme.size()) == 0;
    });
  }

  std::optional<std::filesystem::path> targetPath(std::string_view target) {
    if (schemeLength(target) > 0) {
      return std::nullopt;
    }
    const std::string_view path = target.substr(0, std::min(target.find_first_of("#?"), target.size()));
    if (path.empty()) {
      return std::nullopt;
    }
    std::string decoded = uri::decodeComponent(path);
    if (decoded.find('\0') != std::string::npos) {
      return std::nullopt;
    }
    return std::filesystem::path(std::move(decoded));
  }

  std::string rebaseTargets(std::string_view text, const std::filesystem::path& from, const std::filesystem::path& to) {
    const Note note = Note::parse(std::string(text));
    const std::vector<std::string> source = names(from);
    const std::vector<std::string> destination = names(to);
    const std::set<std::string> used = usedLabels(note.lines());
    std::string out(note.frontMatter());
    for (const Line& line : note.lines()) {
      std::string content = line.content;
      if (!line.code) {
        std::vector<Range> targets;
        for (const Link& link : links(line.content)) {
          const bool unused = link.kind == Link::Kind::Definition
              && !used.contains(lowered(std::string_view(line.content).substr(link.words.begin, link.words.end - link.words.begin)));
          if (link.kind != Link::Kind::Address && !unused) {
            targets.push_back(link.target);
          }
        }
        // From the end, so that the offsets before a change stay good.
        std::ranges::sort(targets, std::ranges::greater{}, &Range::begin);
        for (const Range& range : targets) {
          const bool angled = range.begin > 0 && line.content[range.begin - 1] == '<';
          content.replace(
              range.begin, range.end - range.begin,
              rebased(std::string_view(line.content).substr(range.begin, range.end - range.begin), angled, source, destination)
          );
        }
      }
      out += content;
      out += line.ending;
    }
    return out;
  }

} // namespace desk::notes
