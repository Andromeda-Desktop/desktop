#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// The rows of the island's privacy card: who uses the screen, the camera or the microphone, and what a Stop ends.
namespace island_privacy {

  enum Kind : std::uint8_t { Microphone = 1U << 0U, Camera = 1U << 1U, Screen = 1U << 2U };

  struct Capture {
    Kind kind = Microphone;
    std::string appName;
    std::uint32_t processId = 0;
  };

  // A phone that shows and drives this desktop's screen through Link.
  struct Viewer {
    std::string deviceId;
    std::string name;
  };

  enum class Owner : std::uint8_t { App, LinkPhone, Recorder, More };

  struct Row {
    Owner owner = Owner::App;
    // The app's name, the phone's name, or the count of apps folded into the last row.
    std::string title;
    std::uint8_t kinds = 0;
    std::string deviceId;
    std::size_t more = 0;

    [[nodiscard]] bool stoppable() const { return owner == Owner::LinkPhone || owner == Owner::Recorder; }
    bool operator==(const Row&) const = default;
  };

  inline constexpr std::string_view kLinkSession = "andromeda-link-session";
  inline constexpr std::size_t kMaxRows = 3;

  [[nodiscard]] inline Kind leading(std::uint8_t kinds) {
    return (kinds & Screen) != 0 ? Screen : (kinds & Camera) != 0 ? Camera : Microphone;
  }

  // One row per app; Link's session splits into one row per phone in remote control, and the shell's own capture is
  // the recorder while it records. Screen before camera before microphone; past kMaxRows the rest fold into one row.
  [[nodiscard]] inline std::vector<Row> rows(
      const std::vector<Capture>& captures, const std::vector<Viewer>& viewers, std::uint32_t selfPid, bool recording
  ) {
    std::vector<Row> out;
    const auto add = [&out](Owner owner, const std::string& title, std::uint8_t kinds, const std::string& deviceId) {
      const auto same = std::ranges::find_if(out, [&](const Row& r) {
        return r.owner == owner && r.title == title && r.deviceId == deviceId;
      });
      if (same != out.end()) {
        same->kinds |= kinds;
        return;
      }
      out.push_back(Row{.owner = owner, .title = title, .kinds = kinds, .deviceId = deviceId});
    };
    for (const Capture& c : captures) {
      if (c.appName == kLinkSession && !viewers.empty()) {
        for (const Viewer& v : viewers) {
          add(Owner::LinkPhone, v.name, c.kind, v.deviceId);
        }
      } else if (recording && selfPid != 0 && c.processId == selfPid) {
        add(Owner::Recorder, {}, c.kind, {});
      } else {
        add(Owner::App, c.appName == kLinkSession ? std::string("Link") : c.appName, c.kind, {});
      }
    }
    std::ranges::stable_sort(out, [](const Row& a, const Row& b) { return leading(a.kinds) > leading(b.kinds); });
    if (out.size() > kMaxRows) {
      Row folded{.owner = Owner::More, .more = out.size() - (kMaxRows - 1)};
      for (std::size_t i = kMaxRows - 1; i < out.size(); ++i) {
        folded.kinds |= out[i].kinds;
      }
      out.resize(kMaxRows - 1);
      out.push_back(std::move(folded));
    }
    return out;
  }

} // namespace island_privacy
