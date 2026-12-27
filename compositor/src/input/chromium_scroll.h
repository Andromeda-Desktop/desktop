#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <sys/types.h>

namespace andromeda {

  // Chromium moves a page 12 pixels per unit of a finger's scrolling, Andromeda's own apps and GTK 2.5. Chromium has a
  // feature with a number of its own, kWaylandUnscaledTouchpadScrolling, which a version, a flag or a field trial can
  // turn on. So the running program is asked: scaling it twice would make a page crawl.
  // Chrome, Brave, Edge and Vivaldi are Chromium, and so are apps on Electron or CEF.

  inline constexpr std::string_view kChromiumScrollFeature = "WaylandUnscaledTouchpadScrolling";

  // What the program file says.
  struct ChromiumBuild {
    enum class Feature : std::uint8_t {
      Absent,  // too old to have it, or so new that it is no longer a feature
      Off,     // there, off unless the process turns it on
      On,      // there, on unless the process turns it off
      Unknown, // there, but its default could not be read
    };
    int major = 0; // Chromium's version, 0 when the file names none
    Feature feature = Feature::Absent;

    bool operator==(const ChromiumBuild&) const = default;
  };

  // What the process says over the default of its program file.
  struct ChromiumFeatureChoice {
    bool on = false;
    std::optional<double> pixelsPerUnit{}; // a field trial's or flag's own number

    bool operator==(const ChromiumFeatureChoice&) const = default;
  };

  // Reads `count` bytes at `offset` of a file into `into`; the number read, short at the end.
  using ReadAt = std::function<std::size_t(std::uint64_t offset, std::span<char> into)>;

  // Reads a 64-bit ELF file; no value when it is none or names neither a Chromium version nor the feature. It reads the
  // constant data once (60 MB in Chrome), so it belongs on a worker thread.
  [[nodiscard]] std::optional<ChromiumBuild>
  readChromiumBuild(const ReadAt& read, std::string_view feature = kChromiumScrollFeature);

  // `--enable-features` and `--disable-features` of a command line (/proc/<pid>/cmdline, NUL separated).
  [[nodiscard]] std::optional<ChromiumFeatureChoice>
  chromiumFeatureInCommandLine(std::string_view commandLine, std::string_view feature = kChromiumScrollFeature);

  // The same from the memory in which a browser process tells its children the features that differ from their default:
  // by flag, by chrome://flags or by a field trial (base::FieldTrialList). No value for other memory.
  [[nodiscard]] std::optional<ChromiumFeatureChoice>
  chromiumFeatureInFieldTrials(std::string_view memory, std::string_view feature = kChromiumScrollFeature);

  // What a finger's scrolling is multiplied by for an app, so that it moves as far as in Andromeda's own apps.
  struct FingerScrollScale {
    double wayland = 1.0;
    double x11 = 1.0;

    bool operator==(const FingerScrollScale&) const = default;
  };
  [[nodiscard]] FingerScrollScale
  chromiumFingerScrollScale(const ChromiumBuild& build, const std::optional<ChromiumFeatureChoice>& choice);

  // The program file of a running Chromium, Electron or CEF app, as a path that opens from here also when the app is
  // in a sandbox: its executable, or the libcef.so beside it. Empty for other programs.
  struct ChromiumProgram {
    std::string path;
    bool cef = false;
  };
  [[nodiscard]] ChromiumProgram chromiumProgram(pid_t pid);

  // The choice the running process made, from its command line, else from its field trial memory.
  [[nodiscard]] std::optional<ChromiumFeatureChoice> chromiumFeatureChoice(pid_t pid);

  // Turns scaled scrolling into steps the receiver can hold, and keeps the rest for the next event: wl_fixed_t has 256
  // steps in a unit, and Chromium on X11 cuts each event to whole pixels, so slow scrolling would lose distance.
  class FingerScrollRemainder {
  public:
    // The delta to send; 0 = send nothing, as an axis event of 0 ends a scroll.
    [[nodiscard]] double take(double delta, bool wholeChromiumPixels);
    void reset() { m_rest = 0.0; }

  private:
    double m_rest = 0.0;
  };

} // namespace andromeda
