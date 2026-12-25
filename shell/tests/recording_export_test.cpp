// Saves parts of a video as video and GIF with the real pipeline, and compares the pictures with the video itself.
// Every case runs in a process of its own, all at once. Without a software encoder and decoder or ffmpeg it is skipped.
#include "capture/gstreamer_api.h"
#include "capture/recording_export.h"
#include "capture/recording_strip.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <memory>
#include <poll.h>
#include <print>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace recording;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

  int g_failures = 0;
  std::string g_case;
  fs::path g_folder;

  void check(bool ok, const std::string& what) {
    if (!ok) {
      ++g_failures;
      std::println(stderr, "FAIL {}: {}", g_case, what);
    }
  }
  void close(double value, double wanted, double most, const std::string& what) {
    check(std::abs(value - wanted) <= most, std::format("{}: {:.3f}, not {:.3f}", what, value, wanted));
  }

  std::string output(const std::string& command) {
    std::string out;
    FILE* pipe = popen(command.c_str(), "r");
    std::array<char, 65536> buffer{};
    while (const std::size_t n = fread(buffer.data(), 1, buffer.size(), pipe)) {
      out.append(buffer.data(), n);
    }
    pclose(pipe);
    return out;
  }
  double lengthOf(const std::string& file, const char* stream) {
    return std::atof(output(
                         std::format(
                             "ffprobe -v error -select_streams {} -show_entries stream=duration -of csv=p=0 '{}'",
                             stream, file
                         )
    )
                         .c_str());
  }

  // The picture shown at a time, small.
  std::string pictureAt(const std::string& file, double at) {
    return output(
        std::format(
            "ffmpeg -v error -i '{}' -vf \"fps=100,trim=start={:.3f},scale=64:36,format=rgb24\" -frames:v 1 -f "
            "rawvideo "
            "-",
            file, at
        )
    );
  }
  double difference(const std::string& a, const std::string& b) {
    if (a.size() != b.size() || a.empty()) {
      return 1e9;
    }
    double sum = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i) {
      sum += std::abs(static_cast<unsigned char>(a[i]) - static_cast<unsigned char>(b[i]));
    }
    return sum / static_cast<double>(a.size());
  }

  std::optional<Event> save(RecordingExport& saving) {
    if (const std::string error = saving.start(); !error.empty()) {
      return ExportFailed{.id = 0, .reason = error};
    }
    for (int i = 0; i < 1500; ++i) {
      pollfd fd{.fd = saving.pollFd(), .events = POLLIN, .revents = 0};
      poll(&fd, 1, 20);
      if (auto events = saving.dispatch(); !events.empty()) {
        return events.front();
      }
    }
    return std::nullopt;
  }

  RecordingExport::Setup part(Time from, Time to, ExportFormat format) {
    return {
        .id = 7,
        .from = (g_folder / "source.mp4").string(),
        .to = (g_folder / std::format("{}.{}", g_case, format == ExportFormat::Gif ? "gif" : "mp4")).string(),
        .range = {.from = from, .to = to},
        .format = format,
        .software = true,
    };
  }

  void same(const RecordingExport::Setup& setup, std::initializer_list<double> times, double most) {
    const double from = std::chrono::duration<double>(setup.range.from).count();
    for (const double at : times) {
      const double off = difference(pictureAt(setup.to, at), pictureAt(setup.from, from + at));
      if (std::getenv("RECORDINGS_OUT") != nullptr) {
        std::println("{} {:.2f} s: {:.2f} off", g_case, at, off);
      }
      check(off < most, std::format("the picture at {:.2f} s is the one from the video ({:.1f} off)", at, off));
    }
  }

  void saves(const RecordingExport::Setup& setup) {
    RecordingExport saving(setup);
    const auto event = save(saving);
    const auto* failed = event.has_value() ? std::get_if<ExportFailed>(&*event) : nullptr;
    check(failed == nullptr, failed != nullptr ? failed->reason : "");
    check(event.has_value() && std::holds_alternative<ExportDone>(*event), "it is saved");
  }

  // ---- cases -------------------------------------------------------------------------------------------------------

  void middle() {
    const auto setup = part(3210ms, 6540ms, ExportFormat::Video);
    saves(setup);
    close(lengthOf(setup.to, "v"), 3.33, 0.05, "the length of the pictures");
    close(lengthOf(setup.to, "a"), 3.33, 0.05, "the length of the sound");
    same(setup, {0.0, 0.5, 1.7, 3.2}, 3.0);
    const std::string errors = output("ffmpeg -v error -i '" + setup.to + "' -f null - 2>&1");
    check(errors.empty(), "it plays: " + errors);
  }
  void whole() {
    const auto setup = part(0ms, 10s, ExportFormat::Video);
    saves(setup);
    close(lengthOf(setup.to, "v"), 10.0, 0.05, "the length");
    same(setup, {0.0, 5.0, 9.9}, 3.0);
  }
  void animation() {
    const auto setup = part(2s, 4500ms, ExportFormat::Gif);
    saves(setup);
    const std::string probe = output(
        "ffprobe -v error -count_frames -show_entries stream=codec_name,width,height,nb_read_frames:format=duration "
        "-of csv=p=0 '"
        + setup.to
        + "'"
    );
    check(probe.starts_with("gif,960,540,"), "it fits: " + probe);
    const int frames = probe.size() > 12 ? std::atoi(probe.c_str() + 12) : 0;
    check(frames >= 30 && frames <= 38, std::format("{} pictures in 2.5 s", frames));
    close(
        std::atof(output("ffprobe -v error -show_entries format=duration -of csv=p=0 '" + setup.to + "'").c_str()), 2.5,
        0.1, "the length"
    );
    // Up to a fifteenth of a second older than in the video.
    same(setup, {0.02, 1.0, 2.4}, 12.0);
  }
  // Nothing changed on screen for longer than the part.
  void still() {
    auto setup = part(4s, 6s, ExportFormat::Video);
    setup.from = (g_folder / "source-still.mp4").string();
    saves(setup);
    close(lengthOf(setup.to, "v"), 2.0, 0.05, "the length of a still part");
    same(setup, {0.0, 1.0}, 3.0);
    setup.format = ExportFormat::Gif;
    setup.to = (g_folder / "still.gif").string();
    saves(setup);
    same(setup, {0.0, 1.0}, 9.0); // the noise in it has more than 256 colors
  }
  void broken() {
    auto setup = part(1s, 2s, ExportFormat::Video);
    setup.from = (g_folder / "nothing.mp4").string();
    RecordingExport missing(setup);
    auto event = save(missing);
    check(event.has_value() && std::holds_alternative<ExportFailed>(*event), "a missing recording is told");
    setup = part(1s, 2s, ExportFormat::Video);
    setup.to = setup.from;
    check(!RecordingExport(setup).start().empty(), "a recording is never written over by itself");
    setup.to = (g_folder / "no folder" / "a.mp4").string();
    RecordingExport nowhere(setup);
    event = save(nowhere);
    check(event.has_value() && std::holds_alternative<ExportFailed>(*event), "a folder that is gone is told");
    setup.to = "/dev/full";
    setup.format = ExportFormat::Gif;
    RecordingExport full(setup);
    event = save(full);
    check(event.has_value() && std::holds_alternative<ExportFailed>(*event), "a full disk is told");
    // Cancelled at any moment.
    for (const auto after : {0ms, 3ms, 30ms, 200ms}) {
      for (const auto format : {ExportFormat::Video, ExportFormat::Gif}) {
        RecordingExport cancelled(part(1s, 9s, format));
        check(cancelled.start().empty(), "it starts");
        for (const auto end = std::chrono::steady_clock::now() + after; std::chrono::steady_clock::now() < end;) {
          pollfd fd{.fd = cancelled.pollFd(), .events = POLLIN, .revents = 0};
          poll(&fd, 1, 1);
          (void)cancelled.dispatch();
        }
      }
    }
  }

  // The film strip it is shortened with.
  void strip() {
    {
      RecordingStrip reader((g_folder / "source.mp4").string(), 10s, 8, 96);
      std::size_t pictures = 0;
      for (int i = 0; i < 500 && pictures < 8; ++i) {
        pollfd fd{.fd = reader.pollFd(), .events = POLLIN, .revents = 0};
        poll(&fd, 1, 20);
        pictures += reader.dispatch().size();
      }
      check(pictures == 8, std::format("{} pictures of 8", pictures));
    }
    // Closed at any moment, also over a file that ends too early: whoever closes it is the main thread, and never waits
    // for the pictures that are left.
    output("cd '" + g_folder.string() + "' && ffmpeg -v error -y -i source.mp4 -c copy -movflags faststart cut.mp4");
    fs::resize_file(g_folder / "cut.mp4", fs::file_size(g_folder / "cut.mp4") / 3);
    for (const char* file : {"source.mp4", "cut.mp4", "nothing.mp4"}) {
      for (const auto after : {0ms, 20ms, 100ms, 300ms}) {
        auto reader = std::make_unique<RecordingStrip>((g_folder / file).string(), 10s, 8, 96);
        std::this_thread::sleep_for(after);
        const auto start = std::chrono::steady_clock::now();
        reader.reset();
        const std::chrono::duration<double> took = std::chrono::steady_clock::now() - start;
        check(took < 500ms, std::format("closing the strip of {} took {:.1f} s", file, took.count()));
      }
    }
  }

  // Pictures at 0, 33 ms and 66.666 ms at 15 per second must end on the last one.
  void gifGate() {
    g_case = "gif-gate";
    for (const Time last : {Time(66'666'666), Time(66'666'000)}) {
      GifFrameGate gate(15);
      std::vector<std::uint8_t> shown;
      const auto write = [&](std::span<const std::uint8_t> frame, Time) {
        shown.assign(frame.begin(), frame.end());
        return true;
      };
      const std::array<std::uint8_t, 4> first{1, 0, 0, 255};
      const std::array<std::uint8_t, 4> second{2, 0, 0, 255};
      const std::array<std::uint8_t, 4> third{3, 0, 0, 255};
      check(gate.add(first, 0ms, write), "first frame");
      check(gate.add(second, 33ms, write), "second frame");
      check(gate.add(third, last, write), "third frame");
      check(gate.finish(500ms, write), "finish");
      check(shown.size() == 4 && shown[0] == 3, "GIF ended on an older picture");
    }
  }

} // namespace

int main() {
  gifGate();
  if (g_failures != 0) {
    return 1;
  }
  constexpr int kSkipped = 77;
  gstreamer().gst_init(nullptr, nullptr);
  bool decoder = false;
  for (const char* factory : {"openh264dec", "avdec_h264", "x264enc", "qtdemux", "videoconvertscale"}) {
    GstElement* element = gstreamer().gst_element_factory_make(factory, nullptr);
    if (element != nullptr) {
      gstreamer().gst_object_unref(element);
    }
    const bool isDecoder = std::string_view(factory).contains("dec");
    decoder = decoder || (isDecoder && element != nullptr);
    if (element == nullptr && !isDecoder) {
      std::println("skipped: no {}", factory);
      return kSkipped;
    }
  }
  if (!decoder || std::system("ffprobe -version > /dev/null 2>&1 && ffmpeg -version > /dev/null 2>&1") != 0) {
    std::println("skipped: no ffmpeg or no decoder");
    return kSkipped;
  }
  const char* kept = std::getenv("RECORDINGS_OUT");
  g_folder = kept != nullptr ? fs::path(kept) : fs::temp_directory_path() / std::format("export-test-{}", getpid());
  fs::create_directories(g_folder);
  // A key frame every 2 s as in our recordings; one of the videos has a single picture for 10 s.
  const std::string encode = "-vf scale=out_color_matrix=bt709:out_range=tv,format=yuv420p -colorspace bt709 "
                             "-color_primaries bt709 -color_trc bt709 -c:v libx264 -preset ultrafast -bf 0 -g 60 ";
  output(
      std::format("cd '{}' && ffmpeg -v error -y -f lavfi -i testsrc2=s=1280x720:r=30:d=10 ", g_folder.string())
      + "-f lavfi -i sine=440:d=10 "
      + encode
      + "-c:a aac source.mp4 && ffmpeg -v error -y -f lavfi -i testsrc2=s=1280x720:r=1/5:d=10 "
      + encode
      + "source-still.mp4"
  );

  const std::array cases{
      std::pair{"middle", &middle}, std::pair{"whole", &whole},   std::pair{"animation", &animation},
      std::pair{"still", &still},   std::pair{"broken", &broken}, std::pair{"strip", &strip},
  };
  std::vector<pid_t> children;
  for (const auto& [name, body] : cases) {
    const pid_t child = fork();
    if (child == 0) {
      g_case = name;
      body();
      _exit(g_failures == 0 ? 0 : 1);
    }
    children.push_back(child);
  }
  bool ok = true;
  for (std::size_t i = 0; i < children.size(); ++i) {
    int status = 0;
    waitpid(children[i], &status, 0);
    if (status != 0) {
      ok = false;
      const char* how = WIFSIGNALED(status) ? strsignal(WTERMSIG(status)) : "see above";
      std::println(stderr, "FAIL {} ({})", cases[i].first, how);
    }
  }
  if (kept == nullptr) {
    fs::remove_all(g_folder);
  }
  if (ok) {
    std::println("recording export: all passed");
  }
  return ok ? 0 : 1;
}
