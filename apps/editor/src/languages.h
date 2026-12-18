#pragma once

#include <filesystem>
#include <span>
#include <string_view>

namespace editor {
  struct Language {
    std::string_view name;
    std::span<const std::string_view> extensions;
    std::span<const std::string_view> filenames;
    std::span<const std::string_view> interpreters;
    // What Toggle Comment puts around a line; an empty opener: the language has no comments.
    std::string_view commentOpen, commentClose;
  };

  // Every language the editor names, in picker order; Plain text first.
  [[nodiscard]] std::span<const Language> languages();
  // By file name, then extension, then the shebang in `head` (the text's first bytes); Plain text otherwise.
  [[nodiscard]] std::string_view detectLanguage(const std::filesystem::path& path, std::string_view head);
  // A fence or injection tag ("cpp", "sh", "Python") by name, extension or interpreter; empty when none matches.
  [[nodiscard]] std::string_view languageForTag(std::string_view tag);
  // The language named `name`, or Plain text.
  [[nodiscard]] const Language& languageNamed(std::string_view name);
}
