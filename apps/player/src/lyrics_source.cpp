#include "lyrics_source.h"

#include "core/log.h"
#include "protocols/async_file_writer.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <curl/curl.h>
#include <format>
#include <fstream>
#include <glib.h>
#include <iterator>
#include <memory>
#include <nlohmann/json.hpp>
#include <string_view>
#include <vector>

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
}

namespace fs = std::filesystem;

namespace lyrics_source {
namespace {
  constexpr Logger kLog("lyrics");
  constexpr const char* kSite = "https://lrclib.net/api/";
  constexpr const char* kTestSite = "ANDROMEDA_PLAYER_LYRICS_SITE"; // the tests' own site in place of it
  constexpr std::size_t kLongest = 512 * 1024;       // bytes of one song's words, or of one answer
  constexpr double kLengthApart = 3.0;               // seconds two recordings of the same song may differ
  constexpr std::int64_t kAskAgain = 14 * 24 * 3600; // seconds until a song without words is asked for again
  constexpr int kVersion = 1;

  // Set after a "too many requests": nothing is asked before this moment.
  std::atomic<std::int64_t> g_quietUntil{0};

  std::int64_t now() { return static_cast<std::int64_t>(std::time(nullptr)); }

  std::string lower(std::string_view text) {
    std::string out(text);
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
  }

  // Letters and digits only, without case and accents: "Björk — Jóga (Live)" and "bjork joga live" are the same.
  std::string plainName(const std::string& text) {
    gchar* folded = g_str_to_ascii(text.c_str(), "C");
    std::string ascii;
    for (const char* c = folded; *c != '\0'; ++c) {
      if (std::isalnum(static_cast<unsigned char>(*c)) != 0) {
        ascii += static_cast<char>(std::tolower(static_cast<unsigned char>(*c)));
      }
    }
    const bool lost = std::ranges::contains(std::string_view(folded), '?');
    g_free(folded);
    if (!lost && !ascii.empty()) {
      return ascii;
    }
    gchar* same = g_utf8_casefold(text.c_str(), -1); // a script without ASCII letters
    std::string out(same);
    g_free(same);
    std::erase(out, ' ');
    return out;
  }

  std::string readFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::string text(kLongest, '\0');
    in.read(text.data(), static_cast<std::streamsize>(text.size()));
    text.resize(static_cast<std::size_t>(std::max<std::streamsize>(0, in.gcount())));
    return text;
  }

  // Old .lrc files are often not UTF-8.
  std::string utf8(std::string text) {
    if (g_utf8_validate(text.data(), static_cast<gssize>(text.size()), nullptr)) {
      return text;
    }
    const bool wide = text.starts_with("\xFF\xFE") || text.starts_with("\xFE\xFF");
    for (const char* from : wide ? std::vector{"UTF-16"} : std::vector{"GB18030", "WINDOWS-1252"}) {
      gsize written = 0;
      if (gchar* out = g_convert(text.data(), static_cast<gssize>(text.size()), "UTF-8", from, nullptr, &written, nullptr)) {
        std::string result(out, written);
        g_free(out);
        return result;
      }
    }
    gchar* out = g_utf8_make_valid(text.data(), static_cast<gssize>(text.size()));
    text = out;
    g_free(out);
    return text;
  }

  std::optional<Lyrics> inTags(const fs::path& path) {
    AVFormatContext* ctx = nullptr;
    AVDictionary* options = nullptr;
    av_dict_set(&options, "analyzeduration", "0", 0);
    const int opened = avformat_open_input(&ctx, path.c_str(), nullptr, &options);
    av_dict_free(&options);
    if (opened != 0) {
      return std::nullopt;
    }
    std::optional<Lyrics> best;
    const auto look = [&](const AVDictionary* tags) {
      const AVDictionaryEntry* tag = nullptr;
      while ((tag = av_dict_iterate(tags, tag)) != nullptr) {
        // ID3 has "lyrics-eng"; Vorbis comments and MP4 use the others.
        const std::string key = lower(tag->key);
        if (!key.starts_with("lyrics") && key != "unsyncedlyrics" && key != "syncedlyrics" && key != "unsynced lyrics") {
          continue;
        }
        Lyrics found = Lyrics::parse(utf8(std::string(tag->value).substr(0, kLongest)));
        if (!found.empty() && (!best.has_value() || (found.timed && !best->timed))) {
          best = std::move(found);
        }
      }
    };
    look(ctx->metadata);
    for (unsigned i = 0; i < ctx->nb_streams; ++i) {
      look(ctx->streams[i]->metadata);
    }
    avformat_close_input(&ctx);
    return best;
  }

  std::optional<Lyrics> beside(const fs::path& path) {
    for (const char* ending : {".lrc", ".LRC", ".Lrc"}) {
      fs::path file = path;
      file.replace_extension(ending);
      std::error_code ec;
      if (fs::is_regular_file(file, ec)) {
        if (Lyrics found = Lyrics::parse(utf8(readFile(file))); !found.empty()) {
          return found;
        }
      }
    }
    return std::nullopt;
  }

  fs::path songFile(const Song& song, const fs::path& folder, const char* ending) {
    const std::string key = std::format("{}\n{}\n{}\n{:.0f}", song.title, song.artist, song.album, song.seconds);
    gchar* sum = g_compute_checksum_for_string(G_CHECKSUM_SHA1, key.c_str(), -1);
    fs::path file = folder / (std::string(sum) + ending);
    g_free(sum);
    return file;
  }

  struct Response {
    long status = 0; // 0: no answer
    std::string body;
    std::int64_t wait = 0; // seconds the site asks to wait
  };

  std::size_t receive(char* data, std::size_t size, std::size_t count, void* out) {
    auto& body = static_cast<Response*>(out)->body;
    if (body.size() + size * count > kLongest) {
      return 0;
    }
    body.append(data, size * count);
    return size * count;
  }

  Response get(const std::string& url, const std::string& agent) {
    static const bool ready = curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
    Response out;
    const std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(ready ? curl_easy_init() : nullptr, &curl_easy_cleanup);
    if (curl == nullptr) {
      return out;
    }
    curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_USERAGENT, agent.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_PROTOCOLS_STR, std::getenv(kTestSite) != nullptr ? "http" : "https");
    curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT, 20L);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, &receive);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &out);
    if (const CURLcode code = curl_easy_perform(curl.get()); code != CURLE_OK) {
      kLog.info("lrclib.net: {}", curl_easy_strerror(code));
      return {};
    }
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &out.status);
    curl_off_t wait = 0;
    if (curl_easy_getinfo(curl.get(), CURLINFO_RETRY_AFTER, &wait) == CURLE_OK) {
      out.wait = wait;
    }
    return out;
  }

  std::string encoded(const std::string& text) {
    gchar* out = g_uri_escape_string(text.c_str(), nullptr, FALSE);
    std::string result = out;
    g_free(out);
    return result;
  }

  std::string text(const nlohmann::json& entry, const char* key) {
    const auto it = entry.find(key);
    return it != entry.end() && it->is_string() ? it->get<std::string>() : std::string();
  }

  Lookup readEntry(const nlohmann::json& entry) {
    for (const char* key : {"syncedLyrics", "plainLyrics"}) {
      if (Lyrics lyrics = Lyrics::parse(text(entry, key)); !lyrics.empty()) {
        return {.answer = Answer::Found, .lyrics = std::move(lyrics)};
      }
    }
    const auto it = entry.find("instrumental");
    const bool instrumental = it != entry.end() && it->is_boolean() && it->get<bool>();
    return {.answer = instrumental ? Answer::Instrumental : Answer::Nothing, .lyrics = {}};
  }

  void remember(const Song& song, const fs::path& cache, const Lookup& lookup) {
    nlohmann::json out{{"version", kVersion}, {"at", now()}, {"instrumental", lookup.answer == Answer::Instrumental},
                       {"lines", nlohmann::json::array()}, {"timed", lookup.lyrics.timed}};
    for (const Lyrics::Line& line : lookup.lyrics.lines) {
      out["lines"].push_back({line.at, line.text});
    }
    std::error_code ec;
    fs::create_directories(cache, ec);
    if (!andromeda::writeFileReplacing(songFile(song, cache, ".json"), out.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace))) {
      kLog.warn("cannot keep the words in {}", cache.string());
    }
  }
} // namespace

std::optional<Words> local(const fs::path& path) {
  std::optional<Lyrics> tags = inTags(path);
  if (tags.has_value() && tags->timed) {
    return Words{.lyrics = std::move(*tags), .where = Where::File};
  }
  std::optional<Lyrics> file = beside(path);
  if (file.has_value() && (file->timed || !tags.has_value())) {
    return Words{.lyrics = std::move(*file), .where = Where::Beside};
  }
  return tags.has_value() ? std::optional(Words{.lyrics = std::move(*tags), .where = Where::File}) : std::nullopt;
}

std::optional<Words> chosen(const Song& song, const fs::path& kept) {
  const fs::path file = songFile(song, kept, ".lrc");
  std::error_code ec;
  if (!fs::is_regular_file(file, ec)) {
    return std::nullopt;
  }
  Lyrics lyrics = Lyrics::parse(utf8(readFile(file)));
  return lyrics.empty() ? std::nullopt : std::optional(Words{.lyrics = std::move(lyrics), .where = Where::Chosen});
}

Chose choose(const Song& song, const fs::path& kept, const fs::path& file) {
  const std::string text = utf8(readFile(file));
  if (Lyrics::parse(text).empty()) {
    return Chose::NoWords;
  }
  std::error_code ec;
  fs::create_directories(kept, ec);
  return andromeda::writeSynced(songFile(song, kept, ".lrc"), text) ? Chose::Kept : Chose::NotKept;
}

void forgetChosen(const Song& song, const fs::path& kept) {
  std::error_code ec;
  fs::remove(songFile(song, kept, ".lrc"), ec);
}

std::optional<Lookup> remembered(const Song& song, const fs::path& cache) {
  std::ifstream in(songFile(song, cache, ".json"));
  if (!in) {
    return std::nullopt;
  }
  const nlohmann::json stored = nlohmann::json::parse(in, nullptr, false);
  try {
    if (!stored.is_object() || stored.value("version", 0) != kVersion) {
      return std::nullopt;
    }
    Lookup out{.answer = Answer::Found, .lyrics = {.lines = {}, .timed = stored.at("timed").get<bool>()}};
    for (const auto& line : stored.at("lines")) {
      out.lyrics.lines.push_back({.at = line.at(0).get<double>(), .text = line.at(1).get<std::string>()});
    }
    if (out.lyrics.empty()) {
      out.answer = stored.at("instrumental").get<bool>() ? Answer::Instrumental : Answer::Nothing;
      if (now() - stored.at("at").get<std::int64_t>() > kAskAgain) {
        return std::nullopt;
      }
    }
    return out;
  } catch (const nlohmann::json::exception&) {
    return std::nullopt;
  }
}

std::optional<Lookup> readAnswer(const std::string& json, const Song& song) {
  const nlohmann::json in = nlohmann::json::parse(json, nullptr, false);
  if (in.is_object()) {
    return readEntry(in);
  }
  if (!in.is_array()) {
    return std::nullopt;
  }
  // A list for these names: the same song by the same artist, of about this length; with times before without.
  Lookup best{.answer = Answer::Nothing, .lyrics = {}};
  for (const auto& entry : in) {
    if (!entry.is_object() || plainName(text(entry, "trackName")) != plainName(song.title)
        || plainName(text(entry, "artistName")) != plainName(song.artist)) {
      continue;
    }
    const auto length = entry.find("duration");
    if (length == entry.end() || !length->is_number() || std::abs(length->get<double>() - song.seconds) > kLengthApart) {
      continue;
    }
    Lookup found = readEntry(entry);
    const bool better = best.answer != Answer::Found || (found.lyrics.timed && !best.lyrics.timed);
    if ((found.answer == Answer::Found && better) || (found.answer == Answer::Instrumental && best.answer == Answer::Nothing)) {
      best = std::move(found);
    }
  }
  return best;
}

Lookup lookUp(const Song& song, const fs::path& cache, const std::string& agent) {
  if (song.title.empty() || song.artist.empty()) {
    return {.answer = Answer::Nothing, .lyrics = {}}; // nothing to ask with
  }
  if (now() < g_quietUntil.load()) {
    return {.answer = Answer::Busy, .lyrics = {}};
  }
  const char* test = std::getenv(kTestSite);
  const std::string site = test != nullptr ? test : kSite;
  const std::string names = "track_name=" + encoded(song.title) + "&artist_name=" + encoded(song.artist);
  std::string exact = site + "get?" + names + std::format("&duration={:.0f}", song.seconds);
  if (!song.album.empty()) {
    exact += "&album_name=" + encoded(song.album);
  }
  for (const std::string& url : {exact, site + "search?" + names}) {
    const Response response = get(url, agent);
    if (response.status == 429 || response.status == 503) {
      g_quietUntil = now() + std::clamp<std::int64_t>(response.wait, 60, 24 * 3600);
      kLog.info("lrclib.net asks to wait");
      return {.answer = Answer::Busy, .lyrics = {}};
    }
    if (response.status == 404) {
      continue;
    }
    if (response.status != 200) {
      return {.answer = Answer::Failed, .lyrics = {}};
    }
    if (auto lookup = readAnswer(response.body, song); !lookup.has_value()) {
      return {.answer = Answer::Failed, .lyrics = {}};
    } else if (lookup->answer != Answer::Nothing) {
      remember(song, cache, *lookup);
      return std::move(*lookup);
    }
  }
  const Lookup nothing{.answer = Answer::Nothing, .lyrics = {}};
  remember(song, cache, nothing);
  return nothing;
}
} // namespace lyrics_source
