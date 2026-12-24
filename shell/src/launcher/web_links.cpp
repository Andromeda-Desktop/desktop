#include "launcher/web_links.h"

#include "util/string_utils.h"

#include <gio/gio.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <vector>

namespace {

  namespace fs = std::filesystem;

  constexpr std::string_view kTerms = "{searchTerms}";

  std::optional<nlohmann::json> parseJson(std::string_view text) {
    auto json = nlohmann::json::parse(text, nullptr, false);
    return json.is_discarded() ? std::nullopt : std::optional<nlohmann::json>(std::in_place, std::move(json));
  }

  std::string readFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
  }

  std::string text(const nlohmann::json& object, const char* key) {
    const auto it = object.is_object() ? object.find(key) : object.end();
    return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
  }

  // Profile directory (under the XDG config dir) of a Chromium-family browser, by desktop id prefix.
  std::optional<std::string> chromiumConfigDir(std::string_view desktopId) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 9> kDirs{{
        {"vivaldi-snapshot", "vivaldi-snapshot"},
        {"vivaldi", "vivaldi"},
        {"google-chrome-beta", "google-chrome-beta"},
        {"google-chrome-unstable", "google-chrome-unstable"},
        {"google-chrome", "google-chrome"},
        {"chromium", "chromium"},
        {"brave-browser", "BraveSoftware/Brave-Browser"},
        {"microsoft-edge", "microsoft-edge"},
        {"opera", "opera"},
    }};
    for (const auto& [prefix, dir] : kDirs) {
      if (desktopId.starts_with(prefix)) {
        return std::string(dir);
      }
    }
    return std::nullopt;
  }

  std::optional<std::string> chromiumTemplate(std::string_view desktopId) {
    const auto dir = chromiumConfigDir(desktopId);
    if (!dir) {
      return std::nullopt;
    }
    const fs::path root = fs::path(g_get_user_config_dir()) / *dir;
    std::string profile = "Default";
    if (const auto state = parseJson(readFile(root / "Local State"))) {
      const auto lastUsed = state->value(nlohmann::json::json_pointer("/profile/last_used"), std::string{});
      if (!lastUsed.empty()) {
        profile = lastUsed;
      }
    }
    const auto prefs = parseJson(readFile(root / profile / "Preferences"));
    if (!prefs) {
      return std::nullopt;
    }
    auto url = prefs->value(
        nlohmann::json::json_pointer("/default_search_provider_data/mirrored_template_url_data/url"), std::string{}
    );
    return url.contains(kTerms) ? std::optional(std::move(url)) : std::nullopt;
  }

  // The folder with profiles.ini of a Firefox-family browser, below the home folder, by desktop id prefix.
  std::vector<fs::path> firefoxDirs(std::string_view desktopId) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 10> kDirs{{
        {"org.mozilla.firefox", ".var/app/org.mozilla.firefox/.mozilla/firefox"},
        {"firefox_firefox", "snap/firefox/common/.mozilla/firefox"},
        {"firefox", ".mozilla/firefox"},
        {"firefox", ".config/mozilla/firefox"},
        {"librewolf", ".librewolf"},
        {"io.gitlab.librewolf-community", ".var/app/io.gitlab.librewolf-community/.librewolf"},
        {"zen", ".zen"},
        {"app.zen_browser.zen", ".var/app/app.zen_browser.zen/.zen"},
        {"floorp", ".floorp"},
        {"waterfox", ".waterfox"},
    }};
    std::vector<fs::path> out;
    for (const auto& [prefix, dir] : kDirs) {
      if (desktopId.starts_with(prefix)) {
        out.push_back(fs::path(g_get_home_dir()) / dir);
      }
    }
    return out;
  }

  // The profile an install opens ([Install…] Default=), else the one marked Default=1, else the first.
  fs::path firefoxProfile(const fs::path& root) {
    std::istringstream ini(readFile(root / "profiles.ini"));
    std::string section;
    std::string path;
    std::string installed;
    std::string marked;
    std::string first;
    for (std::string line; std::getline(ini, line);) {
      if (line.starts_with('[')) {
        section = line;
        path.clear();
      } else if (section.starts_with("[Install") && line.starts_with("Default=") && installed.empty()) {
        installed = line.substr(8);
      } else if (section.starts_with("[Profile") && line.starts_with("Path=")) {
        path = line.substr(5);
        first = first.empty() ? path : first;
      } else if (section.starts_with("[Profile") && line == "Default=1") {
        marked = path;
      }
    }
    const std::string& chosen = !installed.empty() ? installed : !marked.empty() ? marked : first;
    return chosen.empty() ? fs::path() : root / chosen; // an absolute path stands for itself
  }

  std::optional<std::string> browserSearchTemplate() {
    GAppInfo* app = g_app_info_get_default_for_uri_scheme("https");
    if (app == nullptr) {
      return std::nullopt;
    }
    const char* raw = g_app_info_get_id(app);
    const std::string id = raw != nullptr ? raw : "";
    g_object_unref(app);
    if (auto chromium = chromiumTemplate(id)) {
      return chromium;
    }
    for (const fs::path& root : firefoxDirs(id)) {
      if (const fs::path profile = firefoxProfile(root); !profile.empty()) {
        if (auto found = launcher::firefoxSearchTemplate(readFile(profile / "search.json.mozlz4"))) {
          return found;
        }
      }
    }
    return std::nullopt;
  }

  // One LZ4 block of a known size; nullopt when it is damaged.
  std::optional<std::string> unpackLz4(std::string_view in, std::size_t size) {
    std::string out;
    out.reserve(size);
    std::size_t at = 0;
    const auto byte = [&]() -> std::optional<std::uint8_t> {
      return at < in.size() ? std::optional(static_cast<std::uint8_t>(in[at++])) : std::nullopt;
    };
    // A length of 15 goes on in the bytes that follow, to the first that is not 255.
    const auto length = [&](std::size_t start) -> std::optional<std::size_t> {
      for (std::size_t total = start;;) {
        const auto more = byte();
        if (!more.has_value()) {
          return std::nullopt;
        }
        total += *more;
        if (*more != 255) {
          return total;
        }
      }
    };
    while (at < in.size()) {
      const std::uint8_t token = *byte();
      std::optional<std::size_t> literals = token >> 4;
      if (*literals == 15) {
        literals = length(15);
      }
      if (!literals.has_value() || *literals > in.size() - at || *literals > size - out.size()) {
        return std::nullopt;
      }
      out.append(in.substr(at, *literals));
      at += *literals;
      if (at == in.size()) {
        break; // the last sequence has only literals
      }
      const auto low = byte();
      const auto high = byte();
      std::optional<std::size_t> match = token & 15U;
      if (*match == 15) {
        match = length(15);
      }
      if (!low.has_value() || !high.has_value() || !match.has_value()) {
        return std::nullopt;
      }
      const std::size_t offset = *low | (std::size_t{*high} << 8U);
      if (offset == 0 || offset > out.size() || *match + 4 > size - out.size()) {
        return std::nullopt;
      }
      // Byte by byte: the match may run into what it writes.
      for (std::size_t i = 0; i < *match + 4; ++i) {
        out.push_back(out[out.size() - offset]);
      }
    }
    return out.size() == size ? std::optional(std::move(out)) : std::nullopt;
  }

  // The engines Firefox ships are only named in the profile.
  std::optional<std::string> shippedEngine(std::string_view name) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 11> kEngines{{
        {"google", "https://www.google.com/search?q="},
        {"bing", "https://www.bing.com/search?q="},
        {"ddg", "https://duckduckgo.com/?q="},
        {"duckduckgo", "https://duckduckgo.com/?q="},
        {"ecosia", "https://www.ecosia.org/search?q="},
        {"qwant", "https://www.qwant.com/?q="},
        {"startpage", "https://www.startpage.com/do/search?q="},
        {"perplexity", "https://www.perplexity.ai/search?q="},
        {"wikipedia", "https://en.wikipedia.org/w/index.php?search="},
        {"baidu", "https://www.baidu.com/s?wd="},
        {"yandex", "https://yandex.com/search/?text="},
    }};
    const std::string folded = StringUtils::toLower(std::string(name));
    for (const auto& [engine, url] : kEngines) {
      if (folded.starts_with(engine)) {
        return std::string(url) + std::string(kTerms);
      }
    }
    return std::nullopt;
  }

  bool isDigits(std::string_view s) {
    return !s.empty() && std::ranges::all_of(s, [](char c) { return c >= '0' && c <= '9'; });
  }

  std::vector<std::string_view> split(std::string_view s, char at) {
    std::vector<std::string_view> out;
    while (true) {
      const std::size_t end = s.find(at);
      out.push_back(s.substr(0, end));
      if (end == std::string_view::npos) {
        return out;
      }
      s.remove_prefix(end + 1);
    }
  }

  bool isIpv4(const std::vector<std::string_view>& labels) {
    return labels.size() == 4 && std::ranges::all_of(labels, [](std::string_view l) {
             return isDigits(l) && l.size() <= 3 && std::stoi(std::string(l)) <= 255;
           });
  }

  bool isDomain(const std::vector<std::string_view>& labels) {
    return labels.size() >= 2 && std::ranges::all_of(labels, [](std::string_view l) {
             return !l.empty() && !l.starts_with('-') && !l.ends_with('-') && std::ranges::all_of(l, [](unsigned char c) {
                      return std::isalnum(c) != 0 || c == '-' || c >= 0x80;
                    });
           });
  }

  bool contains(std::string_view words, std::string_view word) {
    return std::ranges::contains(split(words, ' '), word);
  }

  // The endings that make "name.ending" an address by itself. The ones that are also common file endings (md, sh, rs,
  // py, pl, ai, ps, zip) are not here: such an address takes "https://" or a "/" after it.
  constexpr std::string_view kEndings =
      "com org net edu gov mil int info biz io dev app co me tv cc gg xyz online site store shop tech cloud blog wiki "
      "news page link live club design studio space world today media agency email chat social art fun pro name mobi "
      "ae ar at au be bg bd br by ca ch cl cn cz de dk ee es eu fi fr gr hk hr hu id ie il in ir is it jp ke kr kz lk "
      "lt lu lv ma mx my ng nl no np nz pe ph pk pt qa ro ru sa se sg si sk th tr tw ua ug uk us uy vn za";
  constexpr std::string_view kFileEndings =
      "md sh rs py pl ps ai zip js ts jsx tsx go rb cs db gz xz bz txt pdf doc docx xls xlsx ppt pptx odt ods csv json "
      "toml yaml yml xml html htm css cpp hpp png jpg jpeg gif svg webp mkv webm mov avi wav flac ogg iso img deb rpm "
      "conf log bak tar exe lua java class desktop";

} // namespace

namespace launcher {

  std::string percentEncode(std::string_view text) {
    std::string out;
    for (const unsigned char c : text) {
      if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_'
          || c == '.' || c == '~') {
        out.push_back(static_cast<char>(c));
      } else {
        char buf[4];
        std::snprintf(buf, sizeof(buf), "%%%02X", c);
        out += buf;
      }
    }
    return out;
  }

  std::optional<std::string> webAddress(std::string_view text) {
    constexpr std::size_t kMaxLength = 2048;
    const std::string typed = StringUtils::trim(text);
    if (typed.empty() || typed.size() > kMaxLength
        || std::ranges::any_of(typed, [](unsigned char c) { return c <= 0x20 || c == 0x7F || c == '\\' || c == '"'; })) {
      return std::nullopt;
    }
    std::string_view rest = typed;
    const std::string folded = StringUtils::toLower(typed);
    const std::string_view scheme = folded.starts_with("https://") ? "https://" : folded.starts_with("http://") ? "http://" : "";
    rest.remove_prefix(scheme.size());
    const std::size_t end = std::min(rest.find_first_of("/?#"), rest.size());
    std::string_view host = rest.substr(0, end);
    if (!scheme.empty()) {
      return host.empty() || host.starts_with('.') || host.starts_with(':') ? std::nullopt
                                                                            : std::optional(std::string(scheme) + std::string(rest));
    }
    bool port = false;
    if (const std::size_t colon = host.find(':'); colon != std::string_view::npos) {
      if (!isDigits(host.substr(colon + 1)) || host.size() - colon > 6) {
        return std::nullopt;
      }
      port = true;
      host = host.substr(0, colon);
    }
    const std::string name = StringUtils::toLower(std::string(host));
    const auto labels = split(name, '.');
    // What a developer or a router answers has no certificate.
    if (name == "localhost" || isIpv4(labels)) {
      return "http://" + typed;
    }
    if (!isDomain(labels)) {
      return std::nullopt;
    }
    const std::string_view ending = labels.back();
    const bool letters = ending.size() >= 2 && std::ranges::none_of(ending, [](char c) { return c >= '0' && c <= '9'; });
    const bool known = contains(kEndings, ending) || labels.front() == "www";
    const bool written = letters && (port || end < rest.size()) && !contains(kFileEndings, ending);
    // "example.sh/" is written as an address, "notes.md/" as nothing else either.
    const bool slash = letters && end < rest.size() && rest[end] == '/';
    return known || written || slash ? std::optional("https://" + typed) : std::nullopt;
  }

  std::string urlHost(std::string_view url) {
    if (const std::size_t scheme = url.find("://"); scheme != std::string_view::npos) {
      url.remove_prefix(scheme + 3);
    }
    url = url.substr(0, url.find_first_of("/?#"));
    if (const std::size_t user = url.rfind('@'); user != std::string_view::npos) {
      url.remove_prefix(user + 1);
    }
    if (url.starts_with("www.")) {
      url.remove_prefix(4);
    }
    return std::string(url);
  }

  std::string shownUrl(std::string_view url) {
    if (url.starts_with("https://")) {
      url.remove_prefix(8);
    }
    if (url.ends_with('/') && url.find('/') == url.size() - 1) {
      url.remove_suffix(1);
    }
    return std::string(url);
  }

  std::string expandSearchTemplate(std::string_view tmpl, std::string_view encodedQuery) {
    std::string out;
    for (std::size_t i = 0; i < tmpl.size();) {
      const std::size_t close = tmpl[i] == '{' ? tmpl.find('}', i) : std::string_view::npos;
      if (close == std::string_view::npos) {
        out.push_back(tmpl[i++]);
        continue;
      }
      const std::string_view name = tmpl.substr(i + 1, close - i - 1);
      if (name == "searchTerms") {
        out += encodedQuery;
      } else if (name == "google:baseURL") {
        out += "https://www.google.com/";
      } else if (name == "inputEncoding") {
        out += "UTF-8";
      }
      i = close + 1;
    }
    return out;
  }

  std::optional<std::string> firefoxSearchTemplate(std::string_view mozlz4) {
    constexpr std::string_view kMagic("mozLz40\0", 8);
    constexpr std::size_t kMaxSize = 16UL * 1024 * 1024;
    if (!mozlz4.starts_with(kMagic) || mozlz4.size() < kMagic.size() + 4) {
      return std::nullopt;
    }
    std::size_t size = 0;
    for (std::size_t i = 0; i < 4; ++i) {
      size |= std::size_t{static_cast<std::uint8_t>(mozlz4[kMagic.size() + i])} << (8 * i);
    }
    const auto unpacked = size > kMaxSize ? std::nullopt : unpackLz4(mozlz4.substr(kMagic.size() + 4), size);
    const auto json = unpacked.has_value() ? parseJson(*unpacked) : std::nullopt;
    if (!json.has_value() || !json->is_object() || !json->contains("metaData")) {
      return std::nullopt;
    }
    const auto& meta = json->at("metaData");
    // What the user chose, by id or (before Firefox 108) by name, else what this Firefox starts with.
    std::string id = text(meta, "defaultEngineId");
    const std::string name = id.empty() ? text(meta, "current") : std::string();
    if (id.empty() && name.empty()) {
      id = text(meta, "appDefaultEngineId");
    }
    if (const auto engines = json->find("engines"); engines != json->end() && engines->is_array()) {
      for (const auto& engine : *engines) {
        const bool chosen = !id.empty() ? text(engine, "id") == id : !name.empty() && text(engine, "_name") == name;
        const auto urls = chosen ? engine.find("_urls") : engine.end();
        if (!chosen || urls == engine.end() || !urls->is_array()) {
          continue;
        }
        for (const auto& url : *urls) {
          std::string out = text(url, "template");
          const std::string type = text(url, "type");
          if (!out.starts_with("http") || (!type.empty() && type != "text/html")) {
            continue; // suggestions
          }
          if (const auto params = url.find("params"); params != url.end() && params->is_array()) {
            for (const auto& param : *params) {
              out += out.contains('?') ? "&" : "?";
              out += text(param, "name") + "=" + text(param, "value");
            }
          }
          if (out.contains(kTerms)) {
            return out;
          }
        }
      }
    }
    return shippedEngine(!id.empty() ? id : name);
  }

  std::string searchUrl(std::string_view text) {
    const std::string query = percentEncode(text);
    const auto tmpl = browserSearchTemplate();
    return tmpl ? expandSearchTemplate(*tmpl, query) : "https://duckduckgo.com/?q=" + query;
  }

} // namespace launcher
