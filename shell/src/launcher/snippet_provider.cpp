#include "launcher/snippet_provider.h"

#include "core/log.h"
#include "i18n/i18n.h"
#include "launcher/command_provider.h"
#include "protocols/async_file_writer.h"
#include "util/file_utils.h"
#include "util/secure_wipe.h"
#include "util/string_utils.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <set>

namespace {

  namespace fs = std::filesystem;

  constexpr Logger kLog("snippets");
  constexpr std::size_t kMaxSnippets = 1000;
  constexpr std::size_t kMaxName = 80;
  constexpr std::size_t kMaxBytes = 256UL * 1024;
  constexpr std::string_view kSuffix = ".txt";
  constexpr std::string_view kClipboard = "{clipboard}";

  // Results that are no snippet. A name never has a slash, so none is taken from a snippet.
  constexpr std::string_view kFolder = "/";
  constexpr std::string_view kNew = "/new";      // asks for the name
  constexpr std::string_view kMake = "/new/";    // and the name
  constexpr std::string_view kKeep = "/copied/"; // the text copied last, under this name

  // The whole name typed: the user wants that text. Under a nickname and a quicklink (search_ranker.h).
  constexpr double kNamedScore = 17'500.0;

  std::string firstLine(std::string_view text) {
    text = StringUtils::trimLeftView(text);
    return StringUtils::trim(text.substr(0, text.find('\n')));
  }

  bool writePrivate(const fs::path& path, std::string_view text) {
    return andromeda::writeFileReplacing(path, text, 0600, 0700);
  }

  // What the user copied may be a password.
  void wipe(std::optional<std::string>& text) {
    if (text.has_value()) {
      util::secureWipe(*text);
    }
  }

  bool readFile(const fs::path& path, std::string& text) {
    if (auto pending = andromeda::pendingFileText(path)) {
      text = std::move(*pending); // saved a moment ago, and not on the disk yet
    } else {
      std::ifstream in(path, std::ios::binary);
      if (!in) {
        return false;
      }
      text.assign(std::istreambuf_iterator<char>(in), {});
    }
    // Text editors end the last line; the snippet ends where its text does.
    if (text.ends_with('\n')) {
      text.pop_back();
    }
    if (text.ends_with('\r')) {
      text.pop_back();
    }
    return true;
  }

} // namespace

std::string launcher::fillSnippet(std::string_view text, const SnippetValues& values) {
  std::string out;
  out.reserve(text.size());
  while (!text.empty()) {
    const std::size_t brace = text.find('{');
    out += text.substr(0, brace);
    if (brace == std::string_view::npos) {
      break;
    }
    text.remove_prefix(brace);
    const auto put = [&](std::string_view placeholder, const std::string& value) {
      if (!text.starts_with(placeholder)) {
        return false;
      }
      out += value;
      text.remove_prefix(placeholder.size());
      return true;
    };
    if (!put("{date}", values.date) && !put("{time}", values.time)
        && !(values.clipboard.has_value() && put(kClipboard, *values.clipboard))) {
      out += '{';
      text.remove_prefix(1);
    }
  }
  return out;
}

std::string launcher::snippetName(std::string_view typed) {
  std::string name = StringUtils::trim(typed);
  const bool usable = !name.empty() && name.size() <= kMaxName && !name.starts_with('.')
      && std::ranges::none_of(name, [](unsigned char c) { return c < 0x20 || c == 0x7F || c == '/'; });
  return usable ? name : std::string();
}

std::string SnippetProvider::displayName() const { return i18n::tr("launcher.snippets.title"); }

fs::path SnippetProvider::file(std::string_view name) const {
  return m_folder / (std::string(name) + std::string(kSuffix));
}

void SnippetProvider::refresh() const {
  m_read = true;
  std::set<std::string, std::less<>> seen;
  std::error_code ec;
  for (fs::directory_iterator it(m_folder, ec), end; !ec && it != end && seen.size() < kMaxSnippets; it.increment(ec)) {
    const std::string fileName = it->path().filename().string();
    if (!fileName.ends_with(kSuffix)) {
      continue;
    }
    const std::string name = fileName.substr(0, fileName.size() - kSuffix.size());
    std::error_code error;
    if (launcher::snippetName(name) != name || !it->is_regular_file(error) || it->file_size(error) > kMaxBytes
        || error) {
      continue;
    }
    const auto changed = it->last_write_time(error);
    if (const auto known = m_snippets.find(name);
        known != m_snippets.end() && (known->second.changed == changed || andromeda::pendingFileText(it->path()))) {
      seen.insert(name);
      continue;
    }
    Snippet snippet{.text = {}, .changed = changed};
    // One the editor has opened and nobody has written yet is no snippet.
    if (readFile(it->path(), snippet.text) && !StringUtils::trim(snippet.text).empty()) {
      m_snippets.insert_or_assign(name, std::move(snippet));
      seen.insert(name);
    }
  }
  std::erase_if(m_snippets, [&](const auto& snippet) {
    return !seen.contains(snippet.first) && !andromeda::pendingFileText(file(snippet.first));
  });
}

const SnippetProvider::Snippet* SnippetProvider::snippet(const std::string& name) const {
  if (!m_read) {
    refresh(); // a key or a nickname before the launcher opened once
  }
  const auto it = m_snippets.find(name);
  return it == m_snippets.end() ? nullptr : &it->second;
}

std::optional<std::string> SnippetProvider::copied() const {
  std::optional<std::string> now = m_hooks.clipboard ? m_hooks.clipboard() : std::nullopt;
  return m_pasted.has_value() && now == m_pasted->text ? m_pasted->replaced : now;
}

void SnippetProvider::forgetReplaced() {
  if (m_pasted.has_value() && (!m_hooks.clipboard || m_hooks.clipboard() != m_pasted->text)) {
    util::secureWipe(m_pasted->text);
    wipe(m_pasted->replaced);
    m_pasted.reset();
  }
}

SnippetProvider::~SnippetProvider() {
  if (m_pasted.has_value()) {
    util::secureWipe(m_pasted->text);
    wipe(m_pasted->replaced);
  }
}

bool SnippetProvider::put(const std::string& name) {
  // Read again: it may have been edited since the launcher opened, and a key runs without opening it.
  std::string text;
  if (!m_hooks.copy || launcher::snippetName(name).empty() || !readFile(file(name), text) || text.empty()) {
    return false;
  }
  launcher::SnippetValues values = m_hooks.clock ? m_hooks.clock() : launcher::SnippetValues{};
  std::optional<std::string> last = copied();
  const bool secret = m_hooks.clipboard && text.contains(kClipboard);
  if (secret) {
    values.clipboard = last.value_or(std::string());
  }
  text = launcher::fillSnippet(text, values);
  wipe(values.clipboard);
  if (!m_hooks.copy(text, secret)) {
    return false;
  }
  if (m_pasted.has_value()) {
    util::secureWipe(m_pasted->text);
    wipe(m_pasted->replaced);
  }
  m_pasted = Pasted{.text = std::move(text), .replaced = std::move(last)};
  return true;
}

std::string SnippetProvider::shown(const std::string& text) const {
  launcher::SnippetValues values = m_hooks.clock ? m_hooks.clock() : launcher::SnippetValues{};
  // What was copied last may be a password: the screen only says that it goes there.
  values.clipboard = i18n::tr("launcher.snippets.copied");
  return launcher::fillSnippet(text, values);
}

LauncherResult SnippetProvider::row(const std::string& name, const Snippet& snippet, double score) const {
  return {
      .id = name,
      .title = name,
      .subtitle = firstLine(shown(snippet.text)),
      .glyphName = std::string(defaultGlyphName()),
      .presentation = "snippet",
      .score = score,
      .preview = true
  };
}

std::vector<LauncherResult> SnippetProvider::query(std::string_view text) const {
  if (!m_read) {
    refresh();
  }
  const std::string query = StringUtils::foldForSearch(StringUtils::trim(text));
  std::vector<LauncherResult> out;
  if (query.empty()) {
    return out;
  }
  for (const auto& [name, snippet] : m_snippets) {
    const std::string title = StringUtils::foldForSearch(name);
    if (!launcher::matchesWords(query, title)) {
      continue;
    }
    // As the commands of Settings > Shortcuts, but a name typed in full leads.
    out.push_back(row(name, snippet, title == query ? kNamedScore : title.starts_with(query) ? 1580.0 : 1100.0));
  }
  if (query.size() > 2) {
    const auto offer = [&](std::string_view id, std::string title, std::string_view glyph) {
      if (launcher::matchesWords(query, StringUtils::foldForSearch(title))) {
        out.push_back(
            {.id = std::string(id),
             .title = std::move(title),
             .subtitle = i18n::tr("launcher.commands.kind"),
             .glyphName = std::string(glyph),
             .score = 1000.0}
        );
      }
    };
    offer(kNew, i18n::tr("launcher.snippets.new"), "plus");
    offer(kFolder, i18n::tr("launcher.snippets.folder"), "folder");
  }
  return out;
}

std::vector<LauncherResult> SnippetProvider::queryPrefixed(std::string_view text) const {
  if (!m_read) {
    refresh();
  }
  const std::string query = StringUtils::foldForSearch(StringUtils::trim(text));
  std::vector<LauncherResult> out;
  for (const auto& [name, snippet] : m_snippets) {
    const std::string title = StringUtils::foldForSearch(name);
    if (launcher::matchesWords(query, title)) {
      out.push_back(
          row(name, snippet,
              query.empty()                  ? 0.0
                  : title == query           ? 3.0
                  : title.starts_with(query) ? 2.0
                                             : 1.0)
      );
    } else if (StringUtils::foldForSearch(snippet.text).contains(query)) {
      out.push_back(row(name, snippet, 0.5));
    }
  }
  const std::string name = launcher::snippetName(text);
  if (query.empty()) {
    out.push_back(
        {.id = std::string(kNew),
         .title = i18n::tr("launcher.snippets.new"),
         .subtitle = i18n::tr("launcher.snippets.new-hint"),
         .glyphName = "plus",
         .presentation = "snippet",
         .score = -1.0,
         .preview = true}
    );
  } else if (!name.empty() && taken(name).empty()) {
    if (!StringUtils::trim(copied().value_or(std::string())).empty()) {
      out.push_back(
          {.id = std::string(kKeep) + name,
           .title = i18n::tr("launcher.snippets.keep", "name", name),
           .subtitle = i18n::tr("launcher.snippets.keep-hint"),
           .glyphName = "clipboard",
           .presentation = "snippet",
           .score = -0.5,
           .preview = true}
      );
    }
    out.push_back(
        {.id = std::string(kMake) + name,
         .title = i18n::tr("launcher.snippets.make", "name", name),
         .subtitle = i18n::tr("launcher.snippets.make-hint"),
         .glyphName = "plus",
         .presentation = "snippet",
         .score = -1.0,
         .preview = true}
    );
  }
  return out;
}

std::optional<LauncherResult> SnippetProvider::resultById(const std::string& id) const {
  const Snippet* found = snippet(id);
  return found == nullptr ? std::nullopt : std::optional(row(id, *found, 0.0));
}

std::string SnippetProvider::previewText(const LauncherResult& result) const {
  if (!pastes(result.id)) {
    return result.id == kFolder ? std::string() : i18n::tr("launcher.snippets.placeholders");
  }
  const Snippet* found = snippet(result.id);
  return found == nullptr ? std::string() : shown(found->text);
}

bool SnippetProvider::activate(const LauncherResult& result) {
  if (result.id == kNew) {
    if (m_setQuery) {
      m_setQuery(std::string(prefix()) + " ");
    }
    return false; // the launcher stays for the name
  }
  if (result.id.starts_with(kKeep)) {
    return save(result.id.substr(kKeep.size()), copied().value_or(std::string()));
  }
  if (!pastes(result.id)) {
    const bool folder = result.id == kFolder;
    const fs::path to = folder ? m_folder : file(result.id.substr(kMake.size()));
    andromeda::runFileOpAsync(
        [folder, to] {
          std::error_code ec;
          return folder ? FileUtils::createPrivateDirectories(to, ec) : fs::exists(to, ec) || writePrivate(to, {});
        },
        [open = m_hooks.open, to](bool ok) {
          if (ok && open) {
            open(to);
          }
        }
    );
    return true;
  }
  return put(result.id);
}

std::vector<LauncherAction> SnippetProvider::actions(const LauncherResult& result) const {
  if (result.id.starts_with('/')) {
    return {};
  }
  return {
      {.id = "open", .title = i18n::tr("launcher.pill.paste"), .glyph = "clipboard"},
      {.id = "edit", .title = i18n::tr("launcher.snippets.edit"), .glyph = "pencil"},
      {.id = "copy", .title = i18n::tr("launcher.snippets.copy"), .glyph = "copy", .key = LauncherActionKey::Copy},
      {.id = "folder", .title = i18n::tr("launcher.snippets.folder"), .glyph = "folder-open"},
      {.id = "trash",
       .title = i18n::tr("desktop-icons.move-to-trash"),
       .glyph = "trash",
       .key = LauncherActionKey::Delete,
       .danger = true}
  };
}

LauncherActionOutcome SnippetProvider::runAction(const LauncherResult& result, std::string_view actionId) {
  if (launcher::snippetName(result.id).empty()) {
    return LauncherActionOutcome::Ignored;
  }
  if (actionId == "copy") {
    return activate(result) ? LauncherActionOutcome::Close : LauncherActionOutcome::Ignored;
  }
  if ((actionId == "edit" || actionId == "folder") && m_hooks.open) {
    m_hooks.open(actionId == "folder" ? m_folder : file(result.id));
    return LauncherActionOutcome::Close;
  }
  if (actionId == "trash" && m_hooks.trash) {
    m_hooks.trash(file(result.id));
    m_snippets.erase(result.id); // the file goes a moment later; the next open looks again
    return LauncherActionOutcome::Refresh;
  }
  return LauncherActionOutcome::Ignored;
}

std::string SnippetProvider::taken(std::string_view name) const {
  if (!m_read) {
    refresh();
  }
  const std::string folded = StringUtils::foldForSearch(StringUtils::trim(name));
  const auto it = std::ranges::find(m_snippets, folded, [](const auto& snippet) {
    return StringUtils::foldForSearch(snippet.first);
  });
  return it == m_snippets.end() ? std::string() : it->first;
}

bool SnippetProvider::save(std::string_view name, std::string_view text) {
  std::string own = taken(name);
  if (own.empty()) {
    own = launcher::snippetName(name);
  }
  if (own.empty() || StringUtils::trim(text).empty() || text.size() > kMaxBytes) {
    return false;
  }
  std::string kept(text);
  if (kept.ends_with('\n')) {
    kept.pop_back(); // a line break at the end belongs to the file, as in one from the editor
  }
  // In the results at once; the file follows on the writer thread.
  m_snippets.insert_or_assign(own, Snippet{.text = kept, .changed = {}});
  andromeda::writeFileAsync(file(own), kept + '\n', writePrivate, [saved = m_hooks.saved, own](bool ok) {
    if (!ok) {
      kLog.warn("a snippet was not saved");
    }
    if (saved) {
      saved(own, ok);
    }
  });
  return true;
}
