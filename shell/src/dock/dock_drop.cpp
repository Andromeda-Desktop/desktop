#include "dock/dock_drop.h"

#include "net/uri.h"
#include "app_catalog/desktop_entry.h"
#include "system/desktop_entry_launch.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cctype>
#include <optional>
#include <string_view>
#include <vector>


namespace shell::dock {

  namespace {
    std::string pathOf(const std::string& item) { return uri::pathFromFileUri(item).value_or(std::string{}); }

    // One value for an Exec line: single quotes for the tokenizer, "\\" for the desktop-string decode and "%%" for
    // the field-code pass that run on it after us (desktop_entry_launch).
    std::string quoted(const std::string& value) {
      std::string out = "'";
      for (const char c : value) {
        if (c == '\'') {
          out += "'\"'\"'";
        } else if (c == '\\') {
          out += "\\\\";
        } else if (c == '%') {
          out += "%%";
        } else {
          out += c;
        }
      }
      return out + "'";
    }

    // The same value inside a double-quoted Exec argument (Exec=sh -c "app %f"): the spec escapes ", `, $ and \
    // with a backslash there; each backslash is doubled again for the desktop-string decode.
    std::string doubleQuoted(const std::string& value) {
      std::string out;
      for (const char c : value) {
        if (c == '"' || c == '`' || c == '$' || c == '\\') {
          out += "\\\\";
          out += c == '\\' ? std::string("\\\\") : std::string(1, c);
        } else if (c == '%') {
          out += "%%";
        } else {
          out += c;
        }
      }
      return out;
    }

    enum class Quote { None, Double, Single };

    // Past the backslashes at `at`, and past the quote behind them when they make it a part of the argument: each pair is
    // one after the desktop-string decode, and one of those escapes the quote.
    std::size_t pastEscapes(const std::string& exec, std::size_t at) {
      const std::size_t end = std::min(exec.find_first_not_of('\\', at), exec.size());
      return end < exec.size() && exec[end] == '"' && (end - at) / 2 % 2 == 1 ? end + 1 : end;
    }

    // The end of the argument whose quote opened at `open`.
    std::size_t closingQuote(const std::string& exec, std::size_t open) {
      std::size_t at = open + 1;
      while (at < exec.size() && exec[at] != exec[open]) {
        at = exec[at] == '\\' && exec[open] == '"' ? pastEscapes(exec, at) : at + 1;
      }
      return at;
    }

    // The quote that a shell is in at the end of `text`, the script of an Exec=sh -c "…" up to the file. Nothing: it is
    // in a command substitution, or behind more escapes than are read here.
    std::optional<Quote> shellQuoteAfter(std::string_view text) {
      Quote quote = Quote::None;
      for (std::size_t i = 0; i < text.size(); ++i) {
        std::size_t escapes = 0;
        while (i < text.size() && text[i] == '\\') {
          ++escapes;
          ++i;
        }
        const char c = i < text.size() ? text[i] : '\0';
        if (escapes > 2 || c == '`' || (c == '$' && text.substr(i).starts_with("$("))) {
          return std::nullopt;
        }
        if (c == '"' && quote != Quote::Single) {
          quote = quote == Quote::None ? Quote::Double : Quote::None;
        } else if (c == '\'' && quote != Quote::Double) {
          quote = quote == Quote::None ? Quote::Single : Quote::None;
        }
      }
      return quote;
    }

    bool plainName(const std::string& value) {
      return std::ranges::all_of(value, [](const char c) {
        return static_cast<unsigned char>(c) >= 0x80 || std::isalnum(static_cast<unsigned char>(c)) != 0
            || std::string_view("/._-:%+,=@").contains(c);
      });
    }

    // `value` as the script of a shell takes it where the entry has the file, so that it stays the name of a file; none
    // where it cannot.
    std::optional<std::string> inScript(const std::string& value, std::optional<Quote> quote) {
      if (plainName(value)) {
        return value;
      }
      if (!quote.has_value()) {
        return std::nullopt;
      }
      switch (*quote) {
        case Quote::None: return StringUtils::shellQuote(value);
        case Quote::Double:
          return value.find_first_of("$`\"\\\n") == std::string::npos ? std::optional(value) : std::nullopt;
        case Quote::Single: return value.contains('\'') ? std::nullopt : std::optional(value);
      }
      return std::nullopt;
    }
  } // namespace

  bool takesFiles(const DesktopEntry& entry) {
    for (const char* code : {"%f", "%F", "%u", "%U"}) {
      if (entry.exec.find(code) != std::string::npos) {
        return true;
      }
    }
    return false;
  }

  std::vector<std::string> execLines(const std::string& exec, const std::string& uriList) {
    const std::vector<std::string> all = uri::parseUriList(uriList);
    // %f/%F take local files only; %u/%U also take other URIs.
    std::vector<std::string> files;
    for (const std::string& uri : all) {
      if (const std::string path = pathOf(uri); !path.empty()) {
        files.push_back(path);
      }
    }
    bool single = false;
    bool wantsUris = false;
    for (std::size_t i = 0; i + 1 < exec.size(); ++i) {
      if (exec[i] == '%') {
        const char code = exec[i + 1];
        single = single || code == 'f' || code == 'u';
        wantsUris = wantsUris || code == 'u' || code == 'U';
        ++i;
      }
    }
    const std::vector<std::string>& items = wantsUris ? all : files;
    if (items.empty()) {
      return {};
    }
    // Codes are replaced where they stand, also inside a word (Exec=app --open=%f); "%%" stays for the later pass.
    // Empty: an entry whose shell would read the name of a file as a command.
    const auto expand = [&](const std::vector<std::string>& batch) {
      bool refused = false;
      Quote quote = Quote::None;
      std::size_t open = 0;    // where `quote` opened
      bool spaced = false;     // the argument so far has a space in it, so it may be a shell's script
      const auto joined = [&](std::size_t at) {
        const std::string_view line = exec;
        const bool script = quote == Quote::None
            ? spaced
            : line.substr(open, closingQuote(exec, open) - open).find_first_of(" \t;&|") != std::string_view::npos;
        const auto inner = quote == Quote::None ? std::nullopt : shellQuoteAfter(line.substr(open + 1, at - open - 1));
        std::string text;
        for (const std::string& item : batch) {
          const auto value = script ? inScript(item, inner) : std::optional(item);
          refused = refused || !value.has_value();
          const std::string shown = value.value_or(std::string{});
          const std::string word = quoted(shown);
          text += (text.empty() ? "" : " ")
              + (quote == Quote::None         ? word
                     : quote == Quote::Double ? doubleQuoted(shown)
                                              : word.substr(1, word.size() - 2));
        }
        return text;
      };
      std::string out;
      for (std::size_t i = 0; i < exec.size(); ++i) {
        const char c = exec[i];
        if (c == '\\' && quote == Quote::Double) {
          const std::size_t past = pastEscapes(exec, i);
          out.append(exec, i, past - i);
          i = past - 1;
          continue;
        }
        if (quote == Quote::None && (c == '"' || c == '\'')) {
          quote = c == '"' ? Quote::Double : Quote::Single;
          open = i;
        } else if (quote != Quote::None && c == exec[open]) {
          quote = Quote::None;
        } else if (c == ' ' || c == '\t') {
          spaced = quote != Quote::None;
        }
        if (c == '%' && i + 1 < exec.size()) {
          const char code = exec[++i];
          if (code == 'f' || code == 'F' || code == 'u' || code == 'U') {
            out += joined(i - 1);
          } else {
            out += c;
            out += code;
          }
          continue;
        }
        out += c;
      }
      return refused ? std::string{} : out;
    };
    std::vector<std::string> out;
    if (single) {
      for (const std::string& item : items) {
        out.push_back(expand({item}));
      }
    } else {
      out.push_back(expand(items));
    }
    std::erase(out, std::string{});
    return out;
  }

  std::size_t launchDropExecs(
      const DesktopEntry& entry, std::span<const std::string> lines, desktop_entry_launch::LaunchOptions options
  ) {
    // Activate carries no files. Keep the established Exec path, including the configured launch wrapper.
    DesktopEntry withFiles = entry;
    withFiles.dbusActivatable = false;
    options.dbusActivatable = false;
    std::size_t accepted = 0;
    for (const std::string& line : lines) {
      withFiles.exec = line;
      if (desktop_entry_launch::launchEntry(withFiles, options)) {
        ++accepted;
        // The launcher queued this child. It may already have used the token when an async failure arrives.
        options.activationToken.clear();
      }
    }
    return accepted;
  }

} // namespace shell::dock
