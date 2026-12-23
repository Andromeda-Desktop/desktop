#pragma once

#include <optional>
#include <string>
#include <string_view>

// Web addresses and searches as typed in the launcher: text in, URL out.
namespace launcher {

  [[nodiscard]] std::string percentEncode(std::string_view text);

  // The URL of a typed address: "https://…" and "http://…" as they are, "github.com/x", "localhost:3000" and
  // "192.168.1.1" with their scheme. nullopt for words, file names ("notes.md") and other schemes.
  [[nodiscard]] std::optional<std::string> webAddress(std::string_view text);
  // "github.com" of "https://www.github.com/search?q=x".
  [[nodiscard]] std::string urlHost(std::string_view url);
  // The URL as people write it: without "https://" and a lone "/" at the end.
  [[nodiscard]] std::string shownUrl(std::string_view url);

  // The default browser's own search for the text; DuckDuckGo when its engine cannot be read.
  [[nodiscard]] std::string searchUrl(std::string_view text);

  // A search URL out of a template: {searchTerms} takes the encoded text, {google:baseURL} and {inputEncoding} their
  // values; every other {param} is optional and left out.
  [[nodiscard]] std::string expandSearchTemplate(std::string_view tmpl, std::string_view encodedQuery);
  // The search template a Firefox profile uses, out of its search.json.mozlz4.
  [[nodiscard]] std::optional<std::string> firefoxSearchTemplate(std::string_view mozlz4);

} // namespace launcher
