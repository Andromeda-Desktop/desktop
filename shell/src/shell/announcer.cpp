#include "shell/announcer.h"

#include "a11y/atspi_bridge.h"
#include "i18n/i18n.h"
#include "shell/osd/osd_overlay.h"

#include <algorithm>
#include <chrono>
#include <format>
#include <utility>

namespace {

  // Longer than a key's repeat.
  constexpr std::chrono::milliseconds kOsdSettle{300};
  // More than the banners the island holds at once.
  constexpr std::size_t kRememberedBanners = 8;

  // The OSD shows its kind as an icon; the reader has to hear it.
  std::string osdText(const OsdContent& content) {
    const auto named = [&content](const char* key) { return i18n::tr(key, "value", content.value); };
    std::string text;
    switch (content.kind) {
    case OsdKind::Volume:
    case OsdKind::MediaVolume:
      text = named("announce.osd.volume");
      break;
    case OsdKind::Microphone:
      text = named("announce.osd.microphone");
      break;
    case OsdKind::Brightness:
      text = named("announce.osd.brightness");
      break;
    case OsdKind::KeyboardBacklight:
      text = named("announce.osd.keyboard-backlight");
      break;
    case OsdKind::Wifi:
    case OsdKind::Bluetooth:
    case OsdKind::PowerProfile:
    case OsdKind::Caffeine:
    case OsdKind::NightLight:
    case OsdKind::Dnd:
    case OsdKind::LockKeys:
    case OsdKind::KeyboardLayout:
    case OsdKind::Media:
    case OsdKind::Privacy:
    case OsdKind::Accessibility:
    case OsdKind::Custom:
      text = content.value;
      break;
    }
    const bool mutable_ = content.kind == OsdKind::Volume || content.kind == OsdKind::Microphone;
    return mutable_ && content.inactive ? i18n::tr("announce.osd.muted", "text", text) : text;
  }

} // namespace

Announcer& Announcer::instance() {
  TimerManager::instance(); // made first, so it outlives the announcer's timer
  static Announcer announcer;
  return announcer;
}

bool Announcer::listening() const { return AtspiBridge::instance().active() && !(m_hidden && m_hidden()); }

void Announcer::say(std::string_view text, bool assertive) {
  if (listening()) {
    AtspiBridge::instance().announce(text, assertive);
  }
}

void Announcer::banner(std::uint32_t id, std::string_view title, std::string_view body, bool critical) {
  const std::string text = body.empty() ? std::string(title) : std::format("{}. {}", title, body);
  std::string key = std::format("{}:{}", id, text);
  if (!listening() || std::ranges::contains(m_banners, key)) {
    return;
  }
  m_banners.push_back(std::move(key));
  if (m_banners.size() > kRememberedBanners) {
    m_banners.pop_front();
  }
  say(text, critical);
}

void Announcer::status(std::string_view text) {
  if (text == m_status) {
    return;
  }
  m_status = text;
  if (!text.empty()) {
    say(text, false);
  }
}

void Announcer::osd(const OsdContent& content) {
  if (!listening()) {
    return;
  }
  m_osd = osdText(content);
  m_osdTimer.start(kOsdSettle, [this] { say(m_osd, false); });
}
