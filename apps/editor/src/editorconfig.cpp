#include "editorconfig.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace editor {
  namespace {
    namespace fs = std::filesystem;

    constexpr std::size_t kMaxFileBytes = 64 * 1024;
    constexpr int kMaxLevels = 32;
    constexpr std::size_t kMaxCacheEntries = 1024;
    constexpr std::size_t kMaxKeyLength = 1024;
    constexpr std::size_t kMaxValueLength = 4096;
    constexpr int kMaxSize = 64;

    struct Op {
      enum class Kind : std::uint8_t { Char, AnyNoSlash, AnyChar, Set, Split, Jmp, Range, Fail, Match } kind = Kind::Fail;
      char ch = 0;
      std::size_t a = 0; // Split: preferred target; Jmp: target; Set: index into sets
      std::size_t b = 0; // Split: other target
      long long lo = 0, hi = 0;
    };

    struct CharSet {
      bool negate = false;
      std::vector<std::pair<unsigned char, unsigned char>> ranges;
    };

    // A glob compiled to a small program; matching is a memoised search, so it is O(program * text) with no recursion.
    class Glob {
    public:
      explicit Glob(std::string_view text) {
        if (text.find('/') != std::string_view::npos) {
          anchored_ = true;
          while (!text.empty() && text.front() == '/') {
            text.remove_prefix(1);
          }
        }
        glob_ = text;
        std::size_t i = 0;
        sequence(i, 0);
        emit({Op::Kind::Match});
      }

      [[nodiscard]] bool matches(std::string_view path) const {
        if (!anchored_) {
          path = path.substr(path.rfind('/') == std::string_view::npos ? 0 : path.rfind('/') + 1);
        }
        const std::size_t width = path.size() + 1;
        std::vector<bool> seen(ops_.size() * width, false);
        std::vector<std::pair<std::size_t, std::size_t>> stack{{0, 0}};
        while (!stack.empty()) {
          auto [pc, pos] = stack.back();
          stack.pop_back();
          while (true) {
            if (seen[pc * width + pos]) {
              break;
            }
            seen[pc * width + pos] = true;
            const Op& op = ops_[pc];
            bool dead = false;
            switch (op.kind) {
            case Op::Kind::Match:
              if (pos == path.size()) {
                return true;
              }
              dead = true;
              break;
            case Op::Kind::Fail:
              dead = true;
              break;
            case Op::Kind::Char:
              if (pos < path.size() && path[pos] == op.ch) {
                ++pc;
                ++pos;
              } else {
                dead = true;
              }
              break;
            case Op::Kind::AnyNoSlash:
              if (pos < path.size() && path[pos] != '/') {
                ++pc;
                ++pos;
              } else {
                dead = true;
              }
              break;
            case Op::Kind::AnyChar:
              if (pos < path.size()) {
                ++pc;
                ++pos;
              } else {
                dead = true;
              }
              break;
            case Op::Kind::Set:
              if (pos < path.size() && path[pos] != '/' && inSet(sets_[op.a], static_cast<unsigned char>(path[pos]))) {
                ++pc;
                ++pos;
              } else {
                dead = true;
              }
              break;
            case Op::Kind::Split:
              stack.emplace_back(op.b, pos);
              pc = op.a;
              break;
            case Op::Kind::Jmp:
              pc = op.a;
              break;
            case Op::Kind::Range:
              rangeTargets(op, path, pos, pc + 1, stack);
              dead = true;
              break;
            }
            if (dead) {
              break;
            }
          }
        }
        return false;
      }

    private:
      static bool inSet(const CharSet& set, unsigned char c) {
        bool in = false;
        for (const auto& [from, to] : set.ranges) {
          if (c >= from && c <= to) {
            in = true;
            break;
          }
        }
        return in != set.negate;
      }

      static void rangeTargets(const Op& op, std::string_view path, std::size_t pos, std::size_t next,
                               std::vector<std::pair<std::size_t, std::size_t>>& stack) {
        std::size_t i = pos;
        const bool negative = i < path.size() && path[i] == '-';
        if (negative) {
          ++i;
        }
        long long value = 0;
        std::size_t digits = 0;
        while (i < path.size() && path[i] >= '0' && path[i] <= '9' && digits < 18) {
          value = value * 10 + (path[i] - '0');
          ++digits;
          ++i;
          const long long signedValue = negative ? -value : value;
          if (signedValue >= op.lo && signedValue <= op.hi) {
            stack.emplace_back(next, i);
          }
        }
      }

      std::size_t emit(Op op) {
        ops_.push_back(op);
        return ops_.size() - 1;
      }

      // The index after the closing ']' of a set starting at `open`, or npos when the text there is not a set.
      [[nodiscard]] std::size_t setEnd(std::size_t open) const {
        std::size_t j = open + 1;
        if (j < glob_.size() && glob_[j] == '!') {
          ++j;
        }
        const std::size_t first = j;
        while (j < glob_.size()) {
          if (glob_[j] == '\\' && j + 1 < glob_.size()) {
            j += 2;
            continue;
          }
          if (glob_[j] == '/') {
            return std::string_view::npos;
          }
          if (glob_[j] == ']') {
            return j > first ? j + 1 : std::string_view::npos;
          }
          ++j;
        }
        return std::string_view::npos;
      }

      void set(std::size_t& i, std::size_t end) {
        CharSet s;
        std::size_t j = i + 1;
        if (glob_[j] == '!') {
          s.negate = true;
          ++j;
        }
        const std::size_t close = end - 1;
        auto member = [&](std::size_t& k) {
          if (glob_[k] == '\\' && k + 1 < close) {
            ++k;
          }
          return static_cast<unsigned char>(glob_[k++]);
        };
        while (j < close) {
          const unsigned char from = member(j);
          if (j + 1 < close && glob_[j] == '-') {
            ++j;
            const unsigned char to = member(j);
            s.ranges.emplace_back(std::min(from, to), std::max(from, to));
          } else {
            s.ranges.emplace_back(from, from);
          }
        }
        sets_.push_back(std::move(s));
        Op op{Op::Kind::Set};
        op.a = sets_.size() - 1;
        emit(op);
        i = end;
      }

      // The index of the '}' closing the brace at `open`, or npos.
      [[nodiscard]] std::size_t braceEnd(std::size_t open) const {
        int depth = 0;
        for (std::size_t j = open; j < glob_.size(); ++j) {
          if (glob_[j] == '\\') {
            ++j;
          } else if (glob_[j] == '[') {
            const std::size_t end = setEnd(j);
            if (end != std::string_view::npos) {
              j = end - 1;
            }
          } else if (glob_[j] == '{') {
            ++depth;
          } else if (glob_[j] == '}' && --depth == 0) {
            return j;
          }
        }
        return std::string_view::npos;
      }

      [[nodiscard]] bool hasTopLevelComma(std::size_t open, std::size_t close) const {
        int depth = 0;
        for (std::size_t j = open + 1; j < close; ++j) {
          if (glob_[j] == '\\') {
            ++j;
          } else if (glob_[j] == '[') {
            const std::size_t end = setEnd(j);
            if (end != std::string_view::npos) {
              j = end - 1;
            }
          } else if (glob_[j] == '{') {
            ++depth;
          } else if (glob_[j] == '}') {
            --depth;
          } else if (glob_[j] == ',' && depth == 0) {
            return true;
          }
        }
        return false;
      }

      static std::optional<long long> number(std::string_view s) {
        std::size_t i = 0;
        const bool negative = !s.empty() && (s[0] == '-' || s[0] == '+');
        if (negative) {
          ++i;
        }
        if (i == s.size() || s.size() - i > 18) {
          return std::nullopt;
        }
        long long v = 0;
        for (; i < s.size(); ++i) {
          if (s[i] < '0' || s[i] > '9') {
            return std::nullopt;
          }
          v = v * 10 + (s[i] - '0');
        }
        return s[0] == '-' ? -v : v;
      }

      bool numericRange(std::size_t open, std::size_t close) {
        const std::string_view inner = std::string_view(glob_).substr(open + 1, close - open - 1);
        const std::size_t dots = inner.find("..");
        if (dots == std::string_view::npos) {
          return false;
        }
        const auto lo = number(inner.substr(0, dots));
        const auto hi = number(inner.substr(dots + 2));
        if (!lo || !hi) {
          return false;
        }
        Op op{Op::Kind::Range};
        op.lo = std::min(*lo, *hi);
        op.hi = std::max(*lo, *hi);
        emit(op);
        return true;
      }

      void brace(std::size_t& i, int depth) {
        const std::size_t close = braceEnd(i);
        if (close == std::string_view::npos) {
          emit({Op::Kind::Char, '{'});
          ++i;
          return;
        }
        if (numericRange(i, close)) {
          i = close + 1;
          return;
        }
        if (!hasTopLevelComma(i, close)) {
          emit({Op::Kind::Char, '{'});
          ++i;
          sequence(i, depth + 1);
          emit({Op::Kind::Char, '}'});
          ++i;
          return;
        }
        ++i;
        std::vector<std::size_t> exits;
        std::size_t split = 0;
        while (true) {
          split = emit({Op::Kind::Split});
          ops_[split].a = split + 1;
          sequence(i, depth + 1);
          exits.push_back(emit({Op::Kind::Jmp}));
          ops_[split].b = ops_.size();
          if (i < glob_.size() && glob_[i] == ',') {
            ++i;
            continue;
          }
          break;
        }
        emit({Op::Kind::Fail});
        for (const std::size_t at : exits) {
          ops_[at].a = ops_.size();
        }
        ++i;
      }

      void star(std::size_t& i) {
        const std::size_t start = i;
        const bool deep = i + 1 < glob_.size() && glob_[i + 1] == '*';
        while (i < glob_.size() && glob_[i] == '*') {
          ++i;
        }
        // `**/` after a slash or at the start also matches no folder at all, as editorconfig-core's (/|/.*/).
        if (deep && (start == 0 || glob_[start - 1] == '/') && i < glob_.size() && glob_[i] == '/') {
          ++i;
          const std::size_t skip = emit({Op::Kind::Split});
          ops_[skip].a = skip + 1;
          const std::size_t loop = emit({Op::Kind::Split});
          ops_[loop].a = loop + 1;
          emit({Op::Kind::AnyChar});
          Op back{Op::Kind::Jmp};
          back.a = loop;
          emit(back);
          ops_[loop].b = ops_.size();
          emit({Op::Kind::Char, '/'});
          ops_[skip].b = ops_.size();
          return;
        }
        const std::size_t loop = emit({Op::Kind::Split});
        ops_[loop].a = loop + 1;
        emit({deep ? Op::Kind::AnyChar : Op::Kind::AnyNoSlash});
        Op back{Op::Kind::Jmp};
        back.a = loop;
        emit(back);
        ops_[loop].b = ops_.size();
      }

      void sequence(std::size_t& i, int depth) {
        while (i < glob_.size()) {
          const char c = glob_[i];
          if (depth > 0 && (c == ',' || c == '}')) {
            return;
          }
          switch (c) {
          case '\\':
            if (i + 1 < glob_.size()) {
              emit({Op::Kind::Char, glob_[i + 1]});
              i += 2;
            } else {
              emit({Op::Kind::Char, '\\'});
              ++i;
            }
            break;
          case '*':
            star(i);
            break;
          case '?':
            emit({Op::Kind::AnyNoSlash});
            ++i;
            break;
          case '[': {
            const std::size_t end = setEnd(i);
            if (end == std::string_view::npos) {
              emit({Op::Kind::Char, '['});
              ++i;
            } else {
              set(i, end);
            }
            break;
          }
          case '{':
            brace(i, depth);
            break;
          default:
            emit({Op::Kind::Char, c});
            ++i;
            break;
          }
        }
      }

      std::string glob_;
      bool anchored_ = false;
      std::vector<Op> ops_;
      std::vector<CharSet> sets_;
    };

    enum Key : std::size_t { IndentStyleKey, IndentSizeKey, TabWidthKey, EndOfLineKey, FinalNewlineKey, TrimKey, KeyCount };
    using Values = std::array<std::optional<std::string>, KeyCount>;

    struct Section {
      std::unique_ptr<Glob> glob;
      std::vector<std::pair<Key, std::string>> props;
    };

    struct ParsedFile {
      bool root = false;
      std::vector<Section> sections;
    };

    std::string_view trim(std::string_view s) {
      constexpr std::string_view blanks = " \t\r\f\v";
      const std::size_t first = s.find_first_not_of(blanks);
      if (first == std::string_view::npos) {
        return {};
      }
      return s.substr(first, s.find_last_not_of(blanks) - first + 1);
    }

    std::string lower(std::string_view s) {
      std::string out(s);
      for (char& c : out) {
        if (c >= 'A' && c <= 'Z') {
          c = static_cast<char>(c - 'A' + 'a');
        }
      }
      return out;
    }

    bool smallNumber(std::string_view v) {
      if (v.empty() || v.size() > 3) {
        return false;
      }
      int n = 0;
      for (const char c : v) {
        if (c < '0' || c > '9') {
          return false;
        }
        n = n * 10 + (c - '0');
      }
      return n >= 1 && n <= kMaxSize;
    }

    bool validValue(Key key, const std::string& v) {
      if (v == "unset") {
        return true;
      }
      switch (key) {
      case IndentStyleKey:
        return v == "tab" || v == "space";
      case IndentSizeKey:
        return v == "tab" || smallNumber(v);
      case TabWidthKey:
        return smallNumber(v);
      case EndOfLineKey:
        return v == "lf" || v == "crlf" || v == "cr";
      default:
        return v == "true" || v == "false";
      }
    }

    std::optional<Key> keyOf(const std::string& name) {
      static const std::array<std::pair<std::string_view, Key>, KeyCount> keys{{{"indent_style", IndentStyleKey},
                                                                                {"indent_size", IndentSizeKey},
                                                                                {"tab_width", TabWidthKey},
                                                                                {"end_of_line", EndOfLineKey},
                                                                                {"insert_final_newline", FinalNewlineKey},
                                                                                {"trim_trailing_whitespace", TrimKey}}};
        for (const auto& [text, key] : keys) {
          if (text == name) {
            return key;
          }
        }
        return std::nullopt;
    }

    ParsedFile parseFile(std::string_view text) {
      if (text.starts_with("\xEF\xBB\xBF")) {
        text.remove_prefix(3);
      }
      ParsedFile file;
      bool inSection = false;
      std::optional<std::size_t> current;
      while (!text.empty()) {
        const std::size_t newline = text.find('\n');
        const std::string_view line = trim(text.substr(0, newline));
        text = newline == std::string_view::npos ? std::string_view{} : text.substr(newline + 1);
        if (line.empty() || line.front() == '#' || line.front() == ';') {
          continue;
        }
        if (line.front() == '[') {
          inSection = true;
          current.reset();
          if (line.back() == ']' && line.size() > 2 && line.size() - 2 <= kMaxValueLength) {
            Section section;
            section.glob = std::make_unique<Glob>(line.substr(1, line.size() - 2));
            file.sections.push_back(std::move(section));
            current = file.sections.size() - 1;
          }
          continue;
        }
        const std::size_t eq = line.find('=');
        if (eq == std::string_view::npos) {
          continue;
        }
        const std::string_view rawKey = trim(line.substr(0, eq));
        const std::string_view rawValue = trim(line.substr(eq + 1));
        if (rawKey.empty() || rawKey.size() > kMaxKeyLength || rawValue.size() > kMaxValueLength) {
          continue;
        }
        const std::string name = lower(rawKey);
        const std::string value = lower(rawValue);
        if (!inSection) {
          if (name == "root" && value == "true") {
            file.root = true;
          }
          continue;
        }
        const auto key = keyOf(name);
        if (current && key && validValue(*key, value)) {
          file.sections[*current].props.emplace_back(*key, value);
        }
      }
      return file;
    }

    void apply(const ParsedFile& file, std::string_view relativePath, Values& values) {
      for (const Section& section : file.sections) {
        if (section.props.empty() || !section.glob->matches(relativePath)) {
          continue;
        }
        for (const auto& [key, value] : section.props) {
          values[key] = value;
        }
      }
    }

    std::optional<int> numeric(const std::optional<std::string>& v) {
      if (!v || !smallNumber(*v)) {
        return std::nullopt;
      }
      return std::stoi(*v);
    }

    EditorConfig finish(const Values& values) {
      auto set = [&](Key key) -> const std::optional<std::string>& {
        static const std::optional<std::string> none;
        return values[key] && *values[key] != "unset" ? values[key] : none;
      };
      EditorConfig out;
      if (const auto& v = set(IndentStyleKey)) {
        out.style = *v == "tab" ? IndentStyle::Tabs : IndentStyle::Spaces;
      }
      const std::optional<int> tabWidth = numeric(set(TabWidthKey));
      const std::optional<int> size = numeric(set(IndentSizeKey));
      const auto& sizeText = set(IndentSizeKey);
      if (size) {
        out.indentSize = size;
      } else if ((sizeText && *sizeText == "tab") || (!sizeText && out.style == IndentStyle::Tabs)) {
        out.indentSize = tabWidth;
      }
      out.tabWidth = tabWidth ? tabWidth : size;
      if (const auto& v = set(EndOfLineKey); v && *v != "cr") {
        out.ending = *v == "lf" ? LineEnding::Lf : LineEnding::Crlf;
      }
      if (const auto& v = set(FinalNewlineKey)) {
        out.finalNewline = *v == "true";
      }
      if (const auto& v = set(TrimKey)) {
        out.trimTrailing = *v == "true";
      }
      return out;
    }

    struct CacheEntry {
      fs::file_time_type mtime;
      std::uintmax_t size = 0;
      std::shared_ptr<const ParsedFile> file;
    };

    std::mutex cacheMutex;
    std::unordered_map<std::string, CacheEntry> cache;

    std::shared_ptr<const ParsedFile> load(const fs::path& path) {
      std::error_code ec;
      if (!fs::is_regular_file(path, ec) || ec) {
        return nullptr;
      }
      const auto mtime = fs::last_write_time(path, ec);
      if (ec) {
        return nullptr;
      }
      const auto size = fs::file_size(path, ec);
      if (ec) {
        return nullptr;
      }
      const std::string key = path.string();
      {
        const std::lock_guard lock(cacheMutex);
        const auto it = cache.find(key);
        if (it != cache.end() && it->second.mtime == mtime && it->second.size == size) {
          return it->second.file;
        }
      }
      std::ifstream in(path, std::ios::binary);
      if (!in) {
        return nullptr;
      }
      std::string text(kMaxFileBytes, '\0');
      in.read(text.data(), static_cast<std::streamsize>(text.size()));
      text.resize(static_cast<std::size_t>(in.gcount()));
      auto parsed = std::make_shared<const ParsedFile>(parseFile(text));
      const std::lock_guard lock(cacheMutex);
      if (cache.size() >= kMaxCacheEntries && !cache.contains(key)) {
        cache.clear();
      }
      cache[key] = CacheEntry{mtime, size, parsed};
      return parsed;
    }
  } // namespace

  EditorConfig parseEditorConfigFor(std::string_view fileText, std::string_view relativePath) {
    Values values;
    apply(parseFile(fileText), relativePath, values);
    return finish(values);
  }

  EditorConfig editorConfigFor(const fs::path& file) {
    std::error_code ec;
    fs::path dir = fs::canonical(file.parent_path().empty() ? fs::path(".") : file.parent_path(), ec);
    if (ec) {
      return {};
    }
    struct Found {
      std::shared_ptr<const ParsedFile> parsed;
      std::string relative;
    };
    std::vector<Found> found; // nearest first
    std::string relative = file.filename().generic_string();
    for (int level = 0; level < kMaxLevels; ++level) {
      if (auto parsed = load(dir / ".editorconfig")) {
        const bool root = parsed->root;
        found.push_back({std::move(parsed), relative});
        if (root) {
          break;
        }
      }
      const fs::path parent = dir.parent_path();
      if (parent == dir) {
        break;
      }
      relative = dir.filename().generic_string() + "/" + relative;
      dir = parent;
    }
    Values values;
    for (auto it = found.rbegin(); it != found.rend(); ++it) {
      apply(*it->parsed, it->relative, values);
    }
    return finish(values);
  }

} // namespace editor
