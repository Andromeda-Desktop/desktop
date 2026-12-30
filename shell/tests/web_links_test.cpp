// Addresses and searches typed in the launcher: what counts as an address, encoding, the search templates and the
// engine out of a Firefox profile.
#include "launcher/web_links.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cstdint>
#include <string>

using namespace launcher;

namespace {

  std::string sized(std::size_t size) {
    std::string out("mozLz40\0", 8);
    for (int i = 0; i < 4; ++i) {
      out.push_back(static_cast<char>(size >> (8 * i)));
    }
    return out;
  }

  void lengthBytes(std::string& out, std::size_t length) {
    for (length -= 15; length >= 255; length -= 255) {
      out.push_back('\xFF');
    }
    out.push_back(static_cast<char>(length));
  }

  // One LZ4 sequence of literals at the end of a block.
  void literals(std::string& out, const std::string& text) {
    out.push_back(static_cast<char>((text.size() < 15 ? text.size() : 15) << 4));
    if (text.size() >= 15) {
      lengthBytes(out, text.size());
    }
    out += text;
  }

  std::string packed(const std::string& text) {
    std::string out = sized(text.size());
    literals(out, text);
    return out;
  }

} // namespace

TEST_MAIN(web_links) {
  // Addresses, with the scheme they need.
  TEST_CHECK(webAddress("github.com") == "https://github.com");
  TEST_CHECK(webAddress(" GitHub.com/Andromeda-Desktop ") == "https://GitHub.com/Andromeda-Desktop");
  TEST_CHECK(webAddress("http://example.com") == "http://example.com");
  TEST_CHECK(webAddress("HTTPS://example.com/a?b=c#d") == "https://example.com/a?b=c#d");
  TEST_CHECK(webAddress("localhost:3000/x") == "http://localhost:3000/x" && webAddress("localhost").has_value());
  TEST_CHECK(webAddress("192.168.1.1") == "http://192.168.1.1");
  TEST_CHECK(webAddress("news.ycombinator.com?p=2").has_value() && webAddress("www.anything.example").has_value());
  TEST_CHECK(webAddress("bun.sh/docs").has_value() && webAddress("example.museum:8080").has_value());
  TEST_CHECK(webAddress("https://github.com/search?q={query}").has_value());
  // Words, numbers, files and other schemes.
  for (const char* text : {"", "github", "3.14", "1.2.3", "300.1.1.1", "notes.md", "main.cpp", "report.pdf", "node.js", "e.g.",
                           "src/main.cpp", "a b.com", "-a.com", "a..com", "https://", "file:///etc/passwd",
                           "javascript:alert(1)", "me@example.com", "example.com:port", "C:\\x.com", "~/x.com", "/etc/x.com"}) {
    if (webAddress(text).has_value()) {
      std::fprintf(stderr, "taken for an address: %s\n", text);
    }
    TEST_CHECK(!webAddress(text).has_value());
  }
  TEST_CHECK(urlHost("https://www.github.com/search?q=x") == "github.com" && urlHost("http://a@b.com:80") == "b.com:80");
  TEST_CHECK(shownUrl("https://github.com/") == "github.com" && shownUrl("http://a.com/b/") == "http://a.com/b/");

  // A value never leaves its place in the address.
  TEST_CHECK(percentEncode("a b&c=d/é#") == "a%20b%26c%3Dd%2F%C3%A9%23");
  TEST_CHECK(expandSearchTemplate("{google:baseURL}search?q={searchTerms}&{google:RLZ}ie={inputEncoding}", "a%20b")
             == "https://www.google.com/search?q=a%20b&ie=UTF-8");
  TEST_CHECK(expandSearchTemplate("https://x.org/{", "a") == "https://x.org/{");

  // Firefox names the engines it ships and spells out the ones the user added.
  TEST_CHECK(firefoxSearchTemplate(packed(R"({"metaData":{"defaultEngineId":"ddg","appDefaultEngineId":"google"},"engines":[]})"))
             == "https://duckduckgo.com/?q={searchTerms}");
  TEST_CHECK(firefoxSearchTemplate(packed(R"({"metaData":{"defaultEngineId":"","appDefaultEngineId":"google@search.mozilla.org"}})"))
             == "https://www.google.com/search?q={searchTerms}");
  const std::string own = R"({"metaData":{"defaultEngineId":"id-7"},"engines":[{"id":"id-6","_name":"A","_urls":[]},
      {"id":"id-7","_name":"Kagi","_urls":[{"type":"application/x-suggestions+json","template":"https://kagi.com/s?q={searchTerms}"},
      {"params":[{"name":"q","value":"{searchTerms}"},{"name":"r","value":"de"}],"template":"https://kagi.com/search"}]}]})";
  TEST_CHECK(firefoxSearchTemplate(packed(own)) == "https://kagi.com/search?q={searchTerms}&r=de");
  // Before the ids, by name.
  TEST_CHECK(firefoxSearchTemplate(packed(R"({"metaData":{"current":"DuckDuckGo"}})")) == "https://duckduckgo.com/?q={searchTerms}");
  TEST_CHECK(!firefoxSearchTemplate(packed(R"({"metaData":{"defaultEngineId":"unheard-of"}})")).has_value());

  // A match that runs into what it writes, longer than its token holds: {"pad":"aaaa…
  const std::string head = "{\"pad\":\"a";
  const std::string tail = R"(","metaData":{"defaultEngineId":"bing"}})";
  std::string block = sized(head.size() + 40 + tail.size());
  block.push_back(static_cast<char>((head.size() << 4) | 15));
  block += head;
  block += std::string("\1\0", 2);
  lengthBytes(block, 36);
  literals(block, tail);
  TEST_CHECK(firefoxSearchTemplate(block) == "https://www.bing.com/search?q={searchTerms}");
  // Damaged files answer nothing.
  for (std::size_t cut = 0; cut < block.size(); ++cut) {
    TEST_CHECK(!firefoxSearchTemplate(block.substr(0, cut)).has_value());
  }
  std::string far = block;
  far[12 + 1 + head.size()] = '\x7F'; // a match from before the start
  TEST_CHECK(!firefoxSearchTemplate(far).has_value());
  std::string huge = block;
  huge[11] = '\x7F';
  TEST_CHECK(!firefoxSearchTemplate(huge).has_value());
  return 0;
}
