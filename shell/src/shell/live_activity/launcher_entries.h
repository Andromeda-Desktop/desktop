#pragma once

#include "util/string_utils.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <optional>
#include <string>
#include <string_view>

// The progress apps report for their own icon (com.canonical.Unity.LauncherEntry: a download in Chrome, for example), as
// the last signals left it. Free of D-Bus, for the test; LauncherEntryWatch feeds it.
class LauncherEntries {
public:
  // One Update signal: only the properties it carries.
  struct Update {
    std::optional<double> progress;
    std::optional<bool> visible;
  };

  // "application://google-chrome.desktop" names the app "google-chrome"; anything else is not one.
  [[nodiscard]] static std::string appId(std::string_view uri) {
    constexpr std::string_view kScheme = "application://";
    constexpr std::string_view kSuffix = ".desktop";
    if (!uri.starts_with(kScheme) || !uri.ends_with(kSuffix) || uri.size() <= kScheme.size() + kSuffix.size()) {
      return {};
    }
    uri.remove_prefix(kScheme.size());
    uri.remove_suffix(kSuffix.size());
    return StringUtils::toLower(std::string(uri));
  }

  // Returns whether what an icon shows changed.
  bool apply(const std::string& sender, std::string_view uri, const Update& update) {
    const std::string app = appId(uri);
    // A sender names few apps, its own; the cap keeps a broken one from filling the memory.
    if (app.empty() || (!m_senders.contains(sender) && m_senders.size() >= kMaxSenders)) {
      return false;
    }
    auto& apps = m_senders[sender];
    if (!apps.contains(app) && apps.size() >= kMaxAppsPerSender) {
      return false;
    }
    const auto before = progress();
    Entry& entry = apps[app];
    if (update.progress.has_value() && std::isfinite(*update.progress)) {
      // Whole percents: a finer step is not seen, and some apps report every packet.
      entry.progress = std::round(static_cast<float>(std::clamp(*update.progress, 0.0, 1.0)) * 100.0F) / 100.0F;
    }
    entry.visible = update.visible.value_or(entry.visible);
    return progress() != before;
  }

  // The app left the bus: what it said is over.
  bool drop(const std::string& sender) {
    const auto before = progress();
    m_senders.erase(sender);
    return progress() != before;
  }

  // Lowercase app id -> 0..1, only of what shows now.
  [[nodiscard]] std::map<std::string, float> progress() const {
    std::map<std::string, float> out;
    for (const auto& [_, apps] : m_senders) {
      for (const auto& [app, entry] : apps) {
        if (entry.visible) {
          out[app] = entry.progress;
        }
      }
    }
    return out;
  }

private:
  static constexpr std::size_t kMaxSenders = 64;
  static constexpr std::size_t kMaxAppsPerSender = 8;
  struct Entry {
    float progress = 0.0F;
    bool visible = false;
  };
  std::map<std::string, std::map<std::string, Entry>> m_senders;
};
