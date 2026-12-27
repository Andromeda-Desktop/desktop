#pragma once

#include "launcher/launcher_provider.h"

#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace launcher {

  // What the placeholders of a snippet stand for right now; an unset one stays as written.
  struct SnippetValues {
    std::string date;
    std::string time;
    std::optional<std::string> clipboard;
  };
  // Puts the values in for {date}, {time} and {clipboard}. Braces around anything else are the snippet's own text, and
  // a value that holds a placeholder is not read again.
  [[nodiscard]] std::string fillSnippet(std::string_view text, const SnippetValues& values);

  // The name as a file can carry it: without blanks at the ends, a slash, control characters or a leading dot, and at
  // most 80 bytes. Empty when it cannot.
  [[nodiscard]] std::string snippetName(std::string_view typed);

} // namespace launcher

// Text the user pastes often, by a short name. Every "<name>.txt" in one folder is a snippet, so a long one is edited
// in the text editor and a folder can be copied to another computer (docs: launcher, "Snippets").
class SnippetProvider : public LauncherProvider {
public:
  struct Hooks {
    // `secret`: what the user copied is in it, which may be a password, so it stays out of clipboard history.
    std::function<bool(const std::string& text, bool secret)> copy;
    std::function<std::optional<std::string>()> clipboard;  // for {clipboard}
    std::function<launcher::SnippetValues()> clock;         // {date} and {time}
    std::function<void(const std::filesystem::path&)> open; // a snippet in the text editor, or the folder
    std::function<void(const std::filesystem::path&)> trash;
    std::function<void(const std::string& name, bool ok)> saved; // once the file is there, or is not
  };
  SnippetProvider(std::filesystem::path folder, Hooks hooks) : m_folder(std::move(folder)), m_hooks(std::move(hooks)) {}
  ~SnippetProvider() override;
  SnippetProvider(const SnippetProvider&) = delete;
  SnippetProvider& operator=(const SnippetProvider&) = delete;

  static constexpr std::string_view kId = "Snippets";
  static constexpr std::string_view kSaveAction = "snippet"; // the panel asks for the name

  [[nodiscard]] std::string_view defaultPrefix() const override { return "snip"; }
  [[nodiscard]] bool defaultIncludeInGlobalSearch() const override { return true; }
  [[nodiscard]] std::string_view id() const override { return kId; }
  [[nodiscard]] std::string displayName() const override;
  [[nodiscard]] std::string_view defaultGlyphName() const override { return "cursor-text"; }
  [[nodiscard]] bool trackUsage() const override { return true; }
  [[nodiscard]] bool supportsAutoPaste() const override { return true; }
  // The rows that make a snippet or open the folder paste nothing.
  [[nodiscard]] bool pastes(std::string_view resultId) const override { return !resultId.starts_with('/'); }

  void onLauncherOpened() override {
    refresh();
    forgetReplaced();
  }
  [[nodiscard]] std::vector<LauncherResult> query(std::string_view text) const override;
  // Lists every snippet for an empty text, finds words inside them too, and offers to make the one that is missing.
  [[nodiscard]] std::vector<LauncherResult> queryPrefixed(std::string_view text) const override;
  [[nodiscard]] std::optional<LauncherResult> resultById(const std::string& id) const override;
  // The snippet as it would paste now, with a word where the copied text goes; on a row that makes one, what the
  // placeholders are.
  [[nodiscard]] std::string previewText(const LauncherResult& result) const override;
  void setQueryRequestedCallback(std::function<void(std::string)> callback) override {
    m_setQuery = std::move(callback);
  }
  bool activate(const LauncherResult& result) override;
  [[nodiscard]] std::vector<LauncherAction> actions(const LauncherResult& result) const override;
  LauncherActionOutcome runAction(const LauncherResult& result, std::string_view actionId) override;

  // The name of the snippet that `name` would replace, as it is written; empty for a new one.
  [[nodiscard]] std::string taken(std::string_view name) const;
  // Keeps a snippet, over the one with that name; false for a name or a text that cannot be one. Only the user can read
  // the file.
  bool save(std::string_view name, std::string_view text);

private:
  struct Snippet {
    std::string text;
    std::filesystem::file_time_type changed;
  };
  // Reads the snippets that are new or changed since the last look.
  void refresh() const;
  [[nodiscard]] const Snippet* snippet(const std::string& name) const;
  [[nodiscard]] std::filesystem::path file(std::string_view name) const;
  [[nodiscard]] LauncherResult row(const std::string& name, const Snippet& snippet, double score) const;
  [[nodiscard]] std::string shown(const std::string& text) const; // on the screen
  // The text the user copied last. A snippet goes through the clipboard too, and does not count as copied.
  [[nodiscard]] std::optional<std::string> copied() const;
  bool put(const std::string& name);
  // Once something else is on the clipboard.
  void forgetReplaced();

  std::filesystem::path m_folder;
  Hooks m_hooks;
  std::function<void(std::string)> m_setQuery;
  mutable std::map<std::string, Snippet, std::less<>> m_snippets; // by name
  mutable bool m_read = false;

  // The snippet that is on the clipboard, and what it took the place of there.
  struct Pasted {
    std::string text;
    std::optional<std::string> replaced;
  };
  std::optional<Pasted> m_pasted;
};
