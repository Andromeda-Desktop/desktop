#include "launcher/script_provider.h"

#include "core/log.h"
#include "i18n/i18n.h"
#include "launcher/command_provider.h"
#include "util/string_utils.h"

#include <algorithm>
#include <fstream>
#include <set>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace {

  namespace fs = std::filesystem;

  constexpr Logger kLog("scripts");
  constexpr std::size_t kMaxScripts = 200;
  constexpr std::size_t kHeadBytes = 4096;
  // The user typed the whole title and what comes after it. Under a nickname (search_ranker.h).
  constexpr double kValueScore = 17'000.0;
  constexpr std::string_view kFolder = "/"; // no file name

  // A script the user (or the system) owns, may run, and that not everybody can write.
  bool runnable(const fs::path& path) {
    struct stat info {};
    return ::stat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode) && (info.st_uid == ::getuid() || info.st_uid == 0)
        && (info.st_mode & S_IWOTH) == 0 && ::access(path.c_str(), X_OK) == 0;
  }

  // "script.sh\nbuy milk": the file and the text for it.
  std::pair<std::string_view, std::string_view> parts(std::string_view id) {
    const std::size_t at = id.find('\n');
    return at == std::string_view::npos ? std::pair(id, std::string_view()) : std::pair(id.substr(0, at), id.substr(at + 1));
  }

  std::string cut(std::string text) {
    constexpr std::size_t kMaxBody = 400;
    text = StringUtils::trim(text);
    if (text.size() > kMaxBody) {
      std::size_t end = kMaxBody;
      while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0U) == 0x80U) {
        --end; // never inside a character
      }
      text = text.substr(0, end) + "…";
    }
    return text;
  }

} // namespace

launcher::ScriptHeader launcher::scriptHeader(std::string_view fileName, std::string_view head) {
  ScriptHeader out;
  std::istringstream lines{std::string(head)};
  for (std::string line; std::getline(lines, line);) {
    std::string_view rest = StringUtils::trimLeftView(line);
    // "#", "//", "--", ";" and "%" start a comment in what people write scripts in.
    const std::size_t mark = rest.find_first_not_of("#/-;%* \t");
    if (mark == 0 || mark == std::string_view::npos || rest[mark] != '@') {
      continue;
    }
    rest.remove_prefix(mark + 1);
    const std::size_t space = std::min(rest.find_first_of(" \t"), rest.size());
    const std::string_view key = rest.substr(0, space);
    const std::string value = StringUtils::trim(rest.substr(space));
    if (key == "title") {
      out.title = value;
    } else if (key == "description") {
      out.description = value;
    } else if (key == "icon") {
      out.glyph = value;
    } else if (key == "value") {
      out.value = value.empty() ? "…" : value;
    } else if (key == "output") {
      out.output = value == "notify" ? ScriptHeader::Output::Notify
          : value == "copy"          ? ScriptHeader::Output::Copy
                                     : ScriptHeader::Output::None;
    } else if (key == "confirm") {
      out.confirm = true;
    }
  }
  if (out.title.empty()) {
    out.title = std::string(fileName.substr(0, fileName.rfind('.')));
    std::ranges::replace_if(out.title, [](char c) { return c == '-' || c == '_'; }, ' ');
    if (!out.title.empty() && out.title.front() >= 'a' && out.title.front() <= 'z') {
      out.title.front() = static_cast<char>(out.title.front() - 'a' + 'A');
    }
  }
  return out;
}

std::string ScriptProvider::displayName() const { return i18n::tr("launcher.scripts.title"); }

void ScriptProvider::refresh() const {
  m_read = true;
  std::set<std::string, std::less<>> seen;
  std::error_code ec;
  for (fs::directory_iterator it(m_folder, ec), end; !ec && it != end && seen.size() < kMaxScripts; it.increment(ec)) {
    const std::string file = it->path().filename().string();
    if (file.starts_with('.') || file.contains('\n') || !runnable(it->path())) {
      continue;
    }
    seen.insert(file);
    std::error_code changedError;
    const auto changed = fs::last_write_time(it->path(), changedError);
    if (const auto known = m_scripts.find(file); known != m_scripts.end() && known->second.changed == changed) {
      continue;
    }
    std::string head(kHeadBytes, '\0');
    std::ifstream in(it->path(), std::ios::binary);
    in.read(head.data(), static_cast<std::streamsize>(head.size()));
    head.resize(static_cast<std::size_t>(std::max<std::streamsize>(in.gcount(), 0)));
    m_scripts.insert_or_assign(file, Script{.header = launcher::scriptHeader(file, head), .changed = changed});
  }
  std::erase_if(m_scripts, [&](const auto& script) { return !seen.contains(script.first); });
}

const ScriptProvider::Script* ScriptProvider::script(std::string_view file) const {
  if (!m_read) {
    refresh(); // a key or a nickname before the launcher opened once
  }
  const auto it = m_scripts.find(file);
  return it == m_scripts.end() ? nullptr : &it->second;
}

LauncherResult ScriptProvider::row(const std::string& file, const Script& script, double score) const {
  return {.id = file,
          .title = script.header.title,
          .subtitle = script.header.value.empty() ? i18n::tr("launcher.scripts.kind") : script.header.value,
          .glyphName = script.header.glyph.empty() ? std::string(defaultGlyphName()) : script.header.glyph,
          .score = score};
}

std::vector<LauncherResult> ScriptProvider::query(std::string_view text) const {
  if (!m_read) {
    refresh();
  }
  const std::string_view typed = StringUtils::trimLeftView(text);
  const std::string query = StringUtils::foldForSearch(StringUtils::trim(text));
  std::vector<LauncherResult> out;
  for (const auto& [file, script] : m_scripts) {
    const std::string title = StringUtils::foldForSearch(script.header.title);
    if (!script.header.value.empty()) {
      // "Add Note buy milk": the title in full, a space, and the text for the script.
      for (std::size_t at = typed.find(' '); at != std::string_view::npos; at = typed.find(' ', at + 1)) {
        const std::string value = StringUtils::trim(typed.substr(at));
        if (value.empty() || StringUtils::foldForSearch(typed.substr(0, at)) != title) {
          continue;
        }
        LauncherResult result = row(file, script, kValueScore);
        result.id = file + "\n" + value;
        result.title = i18n::tr("launcher.scripts.with-value", "name", script.header.title, "value", value);
        out.push_back(std::move(result));
        break;
      }
      if (!out.empty() && out.back().id.starts_with(file + "\n")) {
        continue;
      }
    }
    if (launcher::matchesWords(query, title + " " + StringUtils::foldForSearch(script.header.description))) {
      // As the commands of Settings > Shortcuts; a word of the description alone comes after them.
      const double score = query.empty() ? 0.0
          : title == query               ? 1650.0
          : title.starts_with(query)     ? 1580.0
          : launcher::matchesWords(query, title) ? 1100.0
                                                 : 3.0;
      out.push_back(row(file, script, score));
    }
  }
  const std::string folder = i18n::tr("launcher.scripts.folder");
  if (query.size() > 2 && launcher::matchesWords(query, StringUtils::foldForSearch(folder))) {
    out.push_back({.id = std::string(kFolder), .title = folder, .subtitle = i18n::tr("launcher.commands.kind"),
                   .glyphName = "folder", .score = 1000.0});
  }
  return out;
}

std::optional<LauncherResult> ScriptProvider::resultById(const std::string& id) const {
  const auto [file, value] = parts(id);
  const Script* found = script(file);
  if (found == nullptr || found->header.value.empty() != value.empty()) {
    return std::nullopt; // one that takes text has to be asked for it in the field
  }
  LauncherResult result = row(std::string(file), *found, 0.0);
  result.id = id;
  if (!value.empty()) {
    result.title = i18n::tr("launcher.scripts.with-value", "name", found->header.title, "value", std::string(value));
  }
  return result;
}

bool ScriptProvider::asksAgain(const LauncherResult& result) const {
  const auto [file, value] = parts(result.id);
  const Script* found = script(file);
  return found != nullptr && found->header.confirm && found->header.value.empty() == value.empty();
}

bool ScriptProvider::activate(const LauncherResult& result) {
  if (result.id == kFolder) {
    std::error_code ec;
    fs::create_directories(m_folder, ec);
    if (m_hooks.open) {
      m_hooks.open(m_folder);
    }
    return true;
  }
  const std::string id = result.id;
  const auto [file, value] = parts(id);
  const Script* found = script(file);
  if (found == nullptr || !m_hooks.run) {
    return false;
  }
  if (!found->header.value.empty() && value.empty()) {
    if (m_setQuery) {
      m_setQuery(found->header.title + " ");
    }
    return false; // the launcher stays for the text
  }
  const fs::path path = m_folder / file;
  // Looked at again: it may have changed since the launcher opened.
  if (!runnable(path)) {
    kLog.warn("{} cannot be run", path.string());
    return false;
  }
  std::vector<std::string> argv{path.string()};
  if (!value.empty()) {
    argv.emplace_back(value);
  }
  const auto header = found->header;
  const bool started = m_hooks.run(std::move(argv), [this, header, alive = std::weak_ptr<bool>(m_alive)](const Finished& end) {
    if (!alive.expired()) {
      finished(header, end);
    }
  });
  if (!started) {
    finished(header, {.exitCode = 127, .out = {}, .err = {}});
  }
  return true;
}

void ScriptProvider::finished(const launcher::ScriptHeader& header, const Finished& result) const {
  using Output = launcher::ScriptHeader::Output;
  if (result.exitCode != 0) {
    const std::string why = cut(result.err.empty() ? result.out : result.err);
    if (m_hooks.notify) {
      m_hooks.notify(i18n::tr("launcher.scripts.failed", "name", header.title),
                     why.empty() ? i18n::tr("launcher.scripts.exit-code", "code", std::to_string(result.exitCode)) : why, true);
    }
    return;
  }
  const std::string text = StringUtils::trim(result.out);
  if (header.output == Output::Copy && m_hooks.copy && !text.empty()) {
    m_hooks.copy(text);
  }
  if (header.output != Output::None && m_hooks.notify) {
    m_hooks.notify(header.output == Output::Copy ? i18n::tr("launcher.scripts.copied", "name", header.title) : header.title,
                   cut(text), false);
  }
}

std::vector<LauncherAction> ScriptProvider::actions(const LauncherResult& result) const {
  if (result.id == kFolder) {
    return {};
  }
  return {{.id = "open", .title = i18n::tr("launcher.scripts.run"), .glyph = "player-play"},
          {.id = "edit", .title = i18n::tr("launcher.scripts.edit"), .glyph = "edit"},
          {.id = "folder", .title = i18n::tr("launcher.scripts.folder"), .glyph = "folder-open"}};
}

LauncherActionOutcome ScriptProvider::runAction(const LauncherResult& result, std::string_view actionId) {
  if (!m_hooks.open || (actionId != "edit" && actionId != "folder")) {
    return LauncherActionOutcome::Ignored;
  }
  m_hooks.open(actionId == "folder" ? m_folder : m_folder / parts(result.id).first);
  return LauncherActionOutcome::Close;
}
