#pragma once

#include "launcher/launcher_provider.h"

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace launcher {

  // What the top of a script says about it, in comments: "# @title Empty Downloads", "# @icon trash",
  // "# @description …", "# @value What to note" (it takes typed text as $1), "# @output notify|copy", "# @confirm".
  struct ScriptHeader {
    std::string title;
    std::string description;
    std::string glyph;
    std::string value; // what the text after the title is; empty: it takes none
    enum class Output : std::uint8_t { None, Notify, Copy } output = Output::None;
    bool confirm = false;
  };
  // `head` is the start of the file; without a title the file name makes one ("empty-trash.sh": "Empty trash").
  [[nodiscard]] ScriptHeader scriptHeader(std::string_view fileName, std::string_view head);

} // namespace launcher

// Every executable file in one folder is a command (docs: launcher, "Your own scripts").
class ScriptProvider : public LauncherProvider {
public:
  struct Finished {
    int exitCode = 0;
    std::string out;
    std::string err;
  };
  struct Hooks {
    // Runs argv without a shell and calls `done` on the main loop. False when it did not start.
    std::function<bool(std::vector<std::string> argv, std::function<void(Finished)> done)> run;
    std::function<void(const std::string& title, const std::string& body, bool failed)> notify;
    std::function<void(const std::string& text)> copy;
    std::function<void(const std::filesystem::path&)> open; // a script in its editor, or the folder
  };
  ScriptProvider(std::filesystem::path folder, Hooks hooks) : m_folder(std::move(folder)), m_hooks(std::move(hooks)) {}

  [[nodiscard]] std::string_view defaultPrefix() const override { return "run"; }
  [[nodiscard]] bool defaultIncludeInGlobalSearch() const override { return true; }
  [[nodiscard]] std::string_view id() const override { return "Scripts"; }
  [[nodiscard]] std::string displayName() const override;
  [[nodiscard]] std::string_view defaultGlyphName() const override { return "terminal-2"; }
  [[nodiscard]] bool trackUsage() const override { return true; }

  void onLauncherOpened() override { refresh(); }
  [[nodiscard]] std::vector<LauncherResult> query(std::string_view text) const override;
  [[nodiscard]] std::optional<LauncherResult> resultById(const std::string& id) const override;
  void setQueryRequestedCallback(std::function<void(std::string)> callback) override { m_setQuery = std::move(callback); }
  bool activate(const LauncherResult& result) override;
  [[nodiscard]] bool asksAgain(const LauncherResult& result) const override;
  [[nodiscard]] std::vector<LauncherAction> actions(const LauncherResult& result) const override;
  LauncherActionOutcome runAction(const LauncherResult& result, std::string_view actionId) override;

private:
  struct Script {
    launcher::ScriptHeader header;
    std::filesystem::file_time_type changed;
  };
  // Reads the scripts that are new or changed since the last look.
  void refresh() const;
  [[nodiscard]] const Script* script(std::string_view file) const;
  [[nodiscard]] LauncherResult row(const std::string& file, const Script& script, double score) const;
  void finished(const launcher::ScriptHeader& header, const Finished& result) const;

  std::filesystem::path m_folder;
  Hooks m_hooks;
  std::function<void(std::string)> m_setQuery;
  mutable std::map<std::string, Script, std::less<>> m_scripts; // by file name
  mutable bool m_read = false;
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
