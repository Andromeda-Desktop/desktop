// Records drawn pictures and tones with the real pipeline and a software encoder, then reads the files back with
// ffprobe and ffmpeg: pauses, sound switches, a still screen, a crash and a full disk. Every case runs in a process of
// its own, all at once. Without the encoder or ffprobe the test is skipped.
#include "capture/gstreamer_api.h"
#include "capture/recording_pipeline.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <numbers>
#include <poll.h>
#include <print>
#include <sstream>
#include <string>
#include <sys/resource.h>
#include <sys/wait.h>
#include <thread>
#include <tuple>
#include <unistd.h>
#include <vector>

using namespace recording;
using namespace std::chrono_literals;

namespace {

  constexpr int kSkipped = 77;

  int g_failures = 0;
  std::string g_case;

  void check(bool ok, const std::string& what) {
    if (!ok) {
      ++g_failures;
      std::println(stderr, "FAIL {}: {}", g_case, what);
    }
  }

  Time now() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return std::chrono::seconds(ts.tv_sec) + std::chrono::nanoseconds(ts.tv_nsec);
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

  // A moving picture; `rate` pictures a second.
  RecordingPipeline::Setup setup(const std::string& file, const char* rate) {
    return {
        .id = 1,
        .file = file,
        .source =
            [rate](const RecordingPipeline::Make& make) {
              GstElement* src = make("videotestsrc");
              GstElement* filter = make("capsfilter");
              gstreamer().gst_util_set_object_arg(G_OBJECT(src), "pattern", "ball");
              g_object_set(src, "is-live", TRUE, nullptr);
              gstreamer().gst_util_set_object_arg(
                  G_OBJECT(filter), "caps", std::format("video/x-raw,width=320,height=180,framerate={}", rate).c_str()
              );
              return std::vector<GstElement*>{src, filter};
            },
        .crop = {},
        .testParts = true,
    };
  }

  // Waits up to `most` for an event of type E, and gives what came before it to nobody.
  template <class E> std::optional<E> waitFor(RecordingPipeline& pipeline, Time most) {
    const Time end = now() + most;
    while (now() < end) {
      pollfd fd{.fd = pipeline.pollFd(), .events = POLLIN, .revents = 0};
      poll(&fd, 1, 20);
      for (const Event& event : pipeline.dispatch()) {
        if (const E* e = std::get_if<E>(&event)) {
          return *e;
        }
      }
    }
    return std::nullopt;
  }
  void run(RecordingPipeline& pipeline, Time until) {
    while (now() < until) {
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - now()).count();
      pollfd fd{.fd = pipeline.pollFd(), .events = POLLIN, .revents = 0};
      poll(&fd, 1, static_cast<int>(std::clamp<long>(left, 1, 20)));
      for (const Event& event : pipeline.dispatch()) {
        const auto* lost = std::get_if<SoundLost>(&event);
        check(lost == nullptr, lost != nullptr ? "a sound was lost: " + lost->reason : "");
        const auto* broke = std::get_if<PipelineBroke>(&event);
        check(broke == nullptr, broke != nullptr ? "it broke: " + broke->reason : "");
      }
    }
  }

  Time begin(RecordingPipeline& pipeline) {
    const std::string error = pipeline.start();
    check(error.empty(), "it starts: " + error);
    const auto started = waitFor<Started>(pipeline, 5s);
    check(started.has_value(), "the first picture comes");
    return started.has_value() ? started->at : now();
  }
  void end(RecordingPipeline& pipeline, Time at) {
    pipeline.endFile(at);
    check(waitFor<FileEnded>(pipeline, 5s).has_value(), "the file ends");
  }

  std::vector<double> numbers(const std::string& text) {
    std::istringstream in(text);
    std::vector<double> out;
    std::string line;
    while (std::getline(in, line)) {
      if (!line.empty() && (std::isdigit(static_cast<unsigned char>(line[0])) != 0 || line[0] == '-')) {
        out.push_back(std::atof(line.c_str()));
      }
    }
    return out;
  }
  // When each picture is shown, in seconds.
  std::vector<double> pictures(const std::string& file) {
    auto times =
        numbers(output("ffprobe -v error -select_streams v -show_entries packet=pts_time -of csv=p=0 '" + file + "'"));
    std::ranges::sort(times);
    return times;
  }
  double lengthOf(const std::string& file, const char* stream) {
    const auto n = numbers(output(
        std::format("ffprobe -v error -select_streams {} -show_entries stream=duration -of csv=p=0 '{}'", stream, file)
    ));
    return n.empty() ? -1.0 : n.front();
  }
  std::string errors(const std::string& file) {
    return output("ffmpeg -v error -i '" + file + "' -fps_mode passthrough -enc_time_base:v 1/90000 -f null - 2>&1");
  }

  // The sound as mono samples, 48000 a second.
  std::vector<float> samples(const std::string& file) {
    const std::string raw = output("ffmpeg -v error -i '" + file + "' -map 0:a -ac 1 -ar 48000 -f f32le - 2>/dev/null");
    std::vector<float> out(raw.size() / sizeof(float));
    std::memcpy(out.data(), raw.data(), out.size() * sizeof(float));
    return out;
  }
  // How loud `frequency` is between two times.
  double tone(const std::vector<float>& sound, double from, double to, double frequency) {
    const auto first = static_cast<std::size_t>(from * 48000.0);
    const auto last = std::min(static_cast<std::size_t>(to * 48000.0), sound.size());
    double re = 0.0;
    double im = 0.0;
    for (std::size_t i = first; i < last; ++i) {
      const double angle = 2.0 * std::numbers::pi * frequency * static_cast<double>(i) / 48000.0;
      re += sound[i] * std::cos(angle);
      im += sound[i] * std::sin(angle);
    }
    return last > first ? 2.0 * std::hypot(re, im) / static_cast<double>(last - first) : 0.0;
  }

  void close(double value, double wanted, double most, const std::string& what) {
    check(std::abs(value - wanted) <= most, std::format("{}: {:.3f}, not {:.3f}", what, value, wanted));
  }

  // ---- cases -----------------------------------------------------------------------------------------------------

  void sounds(const std::string& file) {
    RecordingPipeline pipeline(setup(file, "30/1"));
    const Time start = begin(pipeline);
    pipeline.setSound({.microphone = false, .computer = true});
    run(pipeline, start + 1500ms);
    pipeline.setSound({.microphone = true, .computer = true});
    run(pipeline, start + 3s);
    pipeline.setSound({.microphone = true, .computer = false});
    run(pipeline, start + 4500ms);
    pipeline.setSound({});
    run(pipeline, start + 6s);
    end(pipeline, start + 6s);
    close(lengthOf(file, "v"), 6.0, 0.05, "the length of the pictures");
    close(lengthOf(file, "a"), 6.0, 0.1, "the length of the sound");
    check(errors(file).empty(), "it plays without an error: " + errors(file));
    const auto sound = samples(file);
    // Away from the switches: a source takes a moment to open.
    for (const auto& [from, to, computer, microphone] :
         {std::tuple{0.5, 1.4, true, false},
          {2.0, 2.9, true, true},
          {3.3, 4.4, false, true},
          {4.8, 5.8, false, false}}) {
      const double low = tone(sound, from, to, 440.0);
      const double high = tone(sound, from, to, 3000.0);
      check(
          (low > 0.1) == computer && (computer || low < 0.01),
          std::format("the computer's sound at {} s: {:.3f}", from, low)
      );
      check(
          (high > 0.1) == microphone && (microphone || high < 0.01),
          std::format("the microphone at {} s: {:.3f}", from, high)
      );
    }
  }

  void pauses(const std::string& file) {
    RecordingPipeline pipeline(setup(file, "30/1"));
    const Time start = begin(pipeline);
    pipeline.setSound({.microphone = false, .computer = true});
    run(pipeline, start + 1500ms);
    pipeline.pause(now());
    const Time paused = now();
    run(pipeline, paused + 2s);
    const Time resumed = now();
    pipeline.resume(resumed);
    run(pipeline, resumed + 1s);
    pipeline.pause(resumed + 1s);
    run(pipeline, resumed + 1500ms);
    pipeline.resume(resumed + 1500ms);
    run(pipeline, resumed + 2500ms);
    end(pipeline, resumed + 2500ms);
    const double wanted = std::chrono::duration<double>(paused - start).count() + 2.0;
    close(lengthOf(file, "v"), wanted, 0.05, "the pictures without the pauses");
    close(lengthOf(file, "a"), wanted, 0.1, "the sound without the pauses");
    const auto times = pictures(file);
    double gap = 0.0;
    for (std::size_t i = 1; i < times.size(); ++i) {
      gap = std::max(gap, times[i] - times[i - 1]);
    }
    check(gap < 0.075, std::format("no gap between pictures, the longest is {:.3f} s", gap));
    // A tone that is cut and joined stays there all the time.
    const auto sound = samples(file);
    for (double at = 0.5; at + 0.1 < wanted - 0.1; at += 0.05) {
      check(tone(sound, at, at + 0.05, 440.0) > 0.03, std::format("the tone goes on at {:.2f} s", at));
    }
  }

  // Two seconds between pictures, as on a screen where nothing moves.
  void still(const std::string& file) {
    RecordingPipeline pipeline(setup(file, "1/2"));
    const Time start = begin(pipeline);
    run(pipeline, start + 1s);
    pipeline.pause(start + 1s);
    run(pipeline, start + 3s); // the picture at 2 s falls in the pause
    pipeline.resume(start + 3s);
    run(pipeline, start + 5s);
    end(pipeline, start + 5s);
    close(lengthOf(file, "v"), 3.0, 0.05, "the full length, though nothing moved");
    const auto times = pictures(file);
    check(
        std::ranges::any_of(times, [](double t) { return std::abs(t - 1.0) < 0.03; }),
        "what changed in the pause shows from the resume on"
    );
    check(times.size() >= 4 && times.front() < 0.001, std::format("{} pictures", times.size()));
  }

  // The file is read as it was at the moment of a crash.
  void crashAt(const std::string& file, const char* rate) {
    const pid_t child = fork();
    if (child == 0) {
      RecordingPipeline pipeline(setup(file, rate));
      const Time start = begin(pipeline);
      pipeline.setSound({.microphone = false, .computer = true});
      run(pipeline, start + 6s);
      _exit(1);
    }
    std::this_thread::sleep_for(5500ms);
    kill(child, SIGKILL);
    waitpid(child, nullptr, 0);
    const auto times = pictures(file);
    check(
        !times.empty() && times.back() > 2.5, std::format("it plays up to {:.1f} s", times.empty() ? 0.0 : times.back())
    );
    check(tone(samples(file), 0.5, 2.0, 440.0) > 0.1, "with its sound");
  }

  void crash(const std::string& file) { crashAt(file, "30/1"); }
  // Many packets of sound follow each other, which the muxer writes down in another way.
  void crashStill(const std::string& file) { crashAt(file, "5/1"); }

  void fullDisk(const std::string& file) {
    signal(SIGXFSZ, SIG_IGN);
    RecordingPipeline pipeline(setup(file, "30/1"));
    const Time start = begin(pipeline);
    run(pipeline, start + 4s);
    // No byte more from now on.
    const rlimit limit{.rlim_cur = std::filesystem::file_size(file), .rlim_max = RLIM_INFINITY};
    setrlimit(RLIMIT_FSIZE, &limit);
    const auto broke = waitFor<PipelineBroke>(pipeline, 5s);
    check(broke.has_value(), "it says that it cannot write");
    check(broke.has_value() && broke->plays && !broke->reason.empty(), "and that there is a file");
    const auto times = pictures(file);
    check(
        !times.empty() && times.back() > 2.0, std::format("it plays up to {:.1f} s", times.empty() ? 0.0 : times.back())
    );
  }

  // Ended before anything came, and torn down at any moment.
  void early(const std::string& file) {
    for (const Time after : {0ms, 5ms, 50ms, 300ms}) {
      RecordingPipeline pipeline(setup(file, "30/1"));
      check(pipeline.start().empty(), "it starts");
      pipeline.setSound({.microphone = true, .computer = true});
      std::this_thread::sleep_for(after);
      pipeline.setSound({});
      pipeline.setSound({.microphone = true, .computer = false});
    }
    RecordingPipeline pipeline(setup(file, "30/1"));
    const Time start = begin(pipeline);
    for (int i = 0; i < 40; ++i) {
      pipeline.setSound({.microphone = i % 2 == 0, .computer = i % 3 == 0});
      i % 5 == 0 ? pipeline.pause(now()) : pipeline.resume(now());
      run(pipeline, now() + 15ms);
    }
    pipeline.setSound({});
    run(pipeline, start + 1s);
    end(pipeline, now());
    check(errors(file).empty(), "it plays after many switches: " + errors(file));
  }

  // The screen is unplugged: with the end of its pictures, or with an error.
  void gone(const std::string& file) {
    for (const bool withError : {false, true}) {
      RecordingPipeline::Setup s = setup(file, "30/1");
      s.source = [withError, usual = s.source](const RecordingPipeline::Make& make) {
        auto elements = usual(make);
        if (withError) {
          elements.push_back(make("identity"));
          g_object_set(elements.back(), "error-after", 45, nullptr);
        } else {
          g_object_set(elements.front(), "num-buffers", 45, nullptr);
        }
        return elements;
      };
      RecordingPipeline pipeline(std::move(s));
      const Time start = begin(pipeline);
      const auto ended = waitFor<SourceGone>(pipeline, 5s);
      check(ended.has_value(), "it says that the pictures ended");
      close(std::chrono::duration<double>(now() - start).count(), 1.5, 0.2, "at once");
      end(pipeline, ended.has_value() ? ended->at : now());
      close(lengthOf(file, "v"), 1.5, 0.15, "the length");
      check(errors(file).empty(), "it plays: " + errors(file));
    }
  }

  // The screen changes its size, and its shape.
  void resized(const std::string& file) {
    GstElement* filter = nullptr;
    RecordingPipeline::Setup s = setup(file, "30/1");
    s.source = [&filter, usual = s.source](const RecordingPipeline::Make& make) {
      auto elements = usual(make);
      filter = elements.back();
      return elements;
    };
    RecordingPipeline pipeline(std::move(s));
    const Time start = begin(pipeline);
    run(pipeline, start + 1s);
    gstreamer().gst_util_set_object_arg(G_OBJECT(filter), "caps", "video/x-raw,width=180,height=320,framerate=30/1");
    run(pipeline, start + 2s);
    end(pipeline, start + 2s);
    const std::string size =
        output("ffprobe -v error -select_streams v -show_entries stream=width,height -of csv=p=0 '" + file + "'");
    check(size == "320,180\n", "the size stays: " + size);
    close(lengthOf(file, "v"), 2.0, 0.05, "the length");
    check(errors(file).empty(), "it plays: " + errors(file));
    const std::string sizes =
        output("ffmpeg -v error -ss 1.7 -i '" + file + "' -frames:v 1 -vf 'crop=60:180:0:0,format=gray' -f rawvideo -");
    check(
        !sizes.empty() && std::ranges::all_of(sizes, [](char c) { return static_cast<unsigned char>(c) < 24; }),
        "borders beside a tall picture"
    );
  }

  void crop(const std::string& file) {
    RecordingPipeline::Setup s = setup(file, "30/1");
    s.crop = CropGeometry{
        .stream = {.x = 0, .y = 0, .width = 160, .height = 90}, .region = {.x = 10, .y = 20, .width = 101, .height = 50}
    };
    RecordingPipeline pipeline(std::move(s));
    const Time start = begin(pipeline);
    run(pipeline, start + 500ms);
    end(pipeline, start + 500ms);
    const std::string size =
        output("ffprobe -v error -select_streams v -show_entries stream=width,height -of csv=p=0 '" + file + "'");
    check(size == "202,100\n", "an area at twice the pixels: " + size);
  }

} // namespace

int main() {
  gstreamer().gst_init(nullptr, nullptr);
  for (const char* factory : {"x264enc", "h264parse", "mp4mux", "audiomixer", "opusenc", "videocrop"}) {
    GstElement* element = gstreamer().gst_element_factory_make(factory, nullptr);
    if (element == nullptr) {
      std::println("skipped: no {}", factory);
      return kSkipped;
    }
    gstreamer().gst_object_unref(element);
  }
  if (std::system("ffprobe -version > /dev/null 2>&1 && ffmpeg -version > /dev/null 2>&1") != 0) {
    std::println("skipped: no ffprobe");
    return kSkipped;
  }
  const char* kept = std::getenv("RECORDINGS_OUT");
  const std::filesystem::path folder =
      kept != nullptr ? kept : std::filesystem::temp_directory_path() / std::format("recording-test-{}", getpid());
  std::filesystem::create_directories(folder);

  const std::array cases{
      std::pair{"sounds", &sounds},
      std::pair{"pauses", &pauses},
      std::pair{"still", &still},
      std::pair{"crash", &crash},
      std::pair{"crash, few pictures", &crashStill},
      std::pair{"full disk", &fullDisk},
      std::pair{"early", &early},
      std::pair{"crop", &crop},
      std::pair{"gone", &gone},
      std::pair{"resized", &resized},
  };
  std::vector<pid_t> children;
  for (const auto& [name, body] : cases) {
    const pid_t child = fork();
    if (child == 0) {
      g_case = name;
      body((folder / (std::string(name) + ".mp4")).string());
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
      std::println(
          stderr, "FAIL {} ({})", cases[i].first, WIFSIGNALED(status) ? strsignal(WTERMSIG(status)) : "see above"
      );
    }
  }
  if (kept == nullptr) {
    std::filesystem::remove_all(folder);
  }
  if (ok) {
    std::println("recording pipeline: all passed");
  }
  return ok ? 0 : 1;
}
