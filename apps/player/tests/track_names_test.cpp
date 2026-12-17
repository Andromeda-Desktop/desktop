#include "track_names.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {
  int failures = 0;

  void expect(const char* what, const std::string& got, const std::string& want) {
    if (got != want) {
      std::fprintf(stderr, "%s: got \"%s\", want \"%s\"\n", what, got.c_str(), want.c_str());
      ++failures;
    }
  }

  using Note = TrackName::Note;
  using Kind = MpvPlayer::TrackKind;

  std::string show(const TrackName& name) {
    switch (name.note) {
    case Note::None: return name.label;
    case Note::Text: return name.label + " | " + name.text;
    case Note::Forced: return name.label + " | forced";
    case Note::Sdh: return name.label + " | sdh";
    case Note::Channels: return name.label + " | " + std::to_string(name.channels) + "ch";
    }
    return {};
  }

  MpvPlayer::Track track(Kind kind, std::string language, std::string title = {}) {
    return {.kind = kind, .id = 1, .language = std::move(language), .title = std::move(title), .selected = false,
            .external = false};
  }
} // namespace

int main() {
  // Every tag form mpv passes on: ISO 639-2/T, 639-2/B (Matroska), 639-1, BCP 47 with region, underscores.
  expect("eng", languageName("eng").language, "English");
  expect("fre", languageName("fre").language, "Français");
  expect("ger", languageName("ger").language, "Deutsch");
  expect("chi", languageName("chi").language, "中文");
  expect("jpn", languageName("jpn").language, "日本語");
  expect("es", languageName("es").language, "Español");
  expect("es-419 region", languageName("es-419").region, "Latinoamérica");
  expect("pt_BR region", languageName("pt_BR").region, "Brasil");
  expect("FRE in en", languageName("FRE", "en").language, "French");
  expect("grc without its own locale data", languageName("grc").language, "Ancient Greek");
  expect("lat (639-2) without its own locale data", languageName("lat").language, "Latin");
  for (const char* none : {"", "und", "mul", "qaa", "qtz", "mis", "zxx", "xyz", "--"}) {
    expect(none, languageName(none).language, "");
    expect(none, languageName(none, "en").language, "");
  }

  // The note says what tells a track apart, never the language again.
  expect("plain", show(nameTrack(track(Kind::Subtitle, "fre"))), "Français");
  expect("title = language", show(nameTrack(track(Kind::Subtitle, "eng", "English"))), "English");
  expect("title = code", show(nameTrack(track(Kind::Subtitle, "eng", "ENG"))), "English");
  expect("title in English", show(nameTrack(track(Kind::Subtitle, "fre", "French"))), "Français");
  expect("title (SDH)", show(nameTrack(track(Kind::Subtitle, "eng", "English (SDH)"))), "English | SDH");
  expect("title - Commentary", show(nameTrack(track(Kind::Audio, "eng", "English - Commentary"))), "English | Commentary");
  expect("title with a word after", show(nameTrack(track(Kind::Subtitle, "eng", "Englishman"))), "English | Englishman");
  expect("own title", show(nameTrack(track(Kind::Audio, "jpn", "Director's cut"))), "日本語 | Director's cut");
  auto forced = track(Kind::Subtitle, "eng", "English [Forced]");
  forced.forced = true;
  expect("forced flag", show(nameTrack(forced)), "English | forced");
  auto sdh = track(Kind::Subtitle, "eng");
  sdh.hearingImpaired = true;
  expect("hearing impaired", show(nameTrack(sdh)), "English | sdh");
  expect("region", show(nameTrack(track(Kind::Subtitle, "es-419"))), "Español | Latinoamérica");
  auto surround = track(Kind::Audio, "eng");
  surround.channels = 6;
  expect("channels", show(nameTrack(surround)), "English | 6ch");
  auto subChannels = track(Kind::Subtitle, "eng");
  subChannels.channels = 2;
  expect("no channels on subtitles", show(nameTrack(subChannels)), "English");

  // External files: the file name says where it came from.
  auto external = track(Kind::Subtitle, "en", "film.en.srt");
  external.external = true;
  external.file = "film.en.srt";
  expect("external", show(nameTrack(external)), "English | film.en.srt");
  auto unnamed = track(Kind::Subtitle, "");
  unnamed.external = true;
  unnamed.file = "film.srt";
  expect("external without language", show(nameTrack(unnamed)), "film.srt");

  // No language: the title, else nothing (the menu shows "Track N").
  expect("und with title", show(nameTrack(track(Kind::Audio, "und", "Main"))), "Main");
  expect("nothing", show(nameTrack(track(Kind::Audio, ""))), "");

  auto first = track(Kind::Audio, "eng");
  auto second = track(Kind::Audio, "eng");
  auto other = track(Kind::Audio, "eng");
  first.channels = second.channels = 2;
  other.channels = 6;
  second.id = 2;
  other.id = 3;
  const std::vector<MpvPlayer::Track> list{first, second, other};
  const std::vector<TrackName> names = nameTracks(list);
  expect("same reading, first", std::to_string(names[0].number), "1");
  expect("same reading, second", std::to_string(names[1].number), "2");
  expect("reads apart", std::to_string(names[2].number), "0");
  const std::vector<MpvPlayer::Track> untitled{track(Kind::Audio, ""), track(Kind::Audio, "")};
  expect("Track N already apart", std::to_string(nameTracks(untitled)[0].number), "0");
  return failures == 0 ? 0 : 1;
}
