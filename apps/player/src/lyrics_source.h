#pragma once

#include "lyrics.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

// Where the words of a song come from. Every function here reads files or the network: call them on a worker.
namespace lyrics_source {
  struct Song {
    std::filesystem::path path;
    std::string title;
    std::string artist;
    std::string album;
    double seconds = 0.0;
    bool operator==(const Song&) const = default;
  };
  enum class Where : std::uint8_t { Chosen, File, Beside, Online };
  struct Words {
    Lyrics lyrics;
    Where where = Where::File;
  };
  // Failed: no network, or the site did not answer. Busy: it asked to be left alone for a while.
  enum class Answer : std::uint8_t { Found, Nothing, Instrumental, Failed, Busy };
  struct Lookup {
    Answer answer = Answer::Failed;
    Lyrics lyrics;
  };

  // The tags of the file, then <name>.lrc beside it. With times before without.
  [[nodiscard]] std::optional<Words> local(const std::filesystem::path& path);

  // A file the person gave for the song: a copy in `kept`, found by the song's names also after its file moved.
  [[nodiscard]] std::optional<Words> chosen(const Song& song, const std::filesystem::path& kept);
  // False when there are no words in `file`, or it cannot be kept.
  [[nodiscard]] bool choose(const Song& song, const std::filesystem::path& kept, const std::filesystem::path& file);
  void forgetChosen(const Song& song, const std::filesystem::path& kept);

  // What an earlier lookup of the song brought; nullopt when it was never asked for, or found nothing long ago.
  [[nodiscard]] std::optional<Lookup> remembered(const Song& song, const std::filesystem::path& cache);
  // Asks lrclib.net for this one song: title, artist, album and length go there. The answer is remembered.
  [[nodiscard]] Lookup lookUp(const Song& song, const std::filesystem::path& cache, const std::string& agent);

  // For the tests: the site's answer for one song, or its list of songs with these names.
  [[nodiscard]] std::optional<Lookup> readAnswer(const std::string& json, const Song& song);
} // namespace lyrics_source
