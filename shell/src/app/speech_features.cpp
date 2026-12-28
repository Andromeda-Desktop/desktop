#include "app/speech_features.h"

#include "cli/schema_msg.h"
#include "clipboard/clipboard_service.h"
#include "compositors/shell_wayland_connection.h"
#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "i18n/i18n.h"
#include "ipc/ipc_service.h"
#include "pipewire/pipewire_service.h"
#include "shell/osd/osd_overlay.h"
#include "speech/language_name.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <utility>

namespace {

  constexpr std::array<float, 8> kSpeeds{0.5F, 0.75F, 1.0F, 1.2F, 1.5F, 2.0F, 2.5F, 3.0F};

  std::string speedText(float speed) { return i18n::tr("live-activity.speed", "value", std::format("{}", speed)); }

} // namespace

SpeechFeatures::SpeechFeatures(Services services)
    : m_services(std::move(services)), m_client(m_services.bus),
      m_models(m_client, [this] { m_services.modelsChanged(); }), m_reader(m_client, readHooks()),
      m_typing(m_client, typingHooks()), m_captions(m_client, captionHooks()),
      m_panel(
          m_services.platform, m_services.wayland, m_services.config, m_services.renderContext, m_captions, panelHooks()
      ) {
  m_services.wayland.setDictationCallback([this](std::uint32_t state) {
    if (state <= static_cast<std::uint32_t>(VoiceTyping::Field::KeysOnly)) {
      m_typing.onField(static_cast<VoiceTyping::Field>(state));
    }
  });
}

SpeechFeatures::~SpeechFeatures() { m_services.wayland.setDictationCallback({}); }

std::function<void(std::optional<std::chrono::milliseconds>)>
SpeechFeatures::waker(Timer& timer, std::function<void()> tick) {
  return [&timer, tick = std::move(tick)](std::optional<std::chrono::milliseconds> delay) {
    if (delay.has_value()) {
      timer.start(*delay, tick);
    } else {
      timer.stop();
    }
  };
}

ReadAloud::Hooks SpeechFeatures::readHooks() {
  return {
      .selection = [this](std::function<void(std::optional<std::string>)> done) {
        m_services.clipboard.readPrimarySelection(std::move(done));
      },
      .voice = [this] { return accessibilitySettings(m_services.config.config()).readVoice; },
      .rate = [this] { return static_cast<double>(accessibilitySettings(m_services.config.config()).readRate); },
      .saveRate = [this](double rate) { set("read_rate", std::round(rate * 100.0) / 100.0); },
      .duck = [this](bool on) {
        if (PipeWireService* pipewire = m_services.pipewire()) {
          pipewire->setProgramDuck(on);
        }
      },
      .begins = [this] { m_typing.cancel(); },
      .notice = [this](ReadAloud::Notice notice) {
        switch (notice) {
        case ReadAloud::Notice::NothingSelected:
          notify("volume", "speech.select-text");
          return;
        case ReadAloud::Notice::Unavailable:
          notify("volume", "speech.unavailable");
          return;
        case ReadAloud::Notice::Failed:
          notify("volume", "speech.read-failed");
          return;
        }
      },
      .changed = [this] { refresh(); },
      .now = [] { return ReadAloud::Clock::now(); },
      .wake = waker(m_readTimer, [this] { m_reader.tick(); }),
  };
}

VoiceTyping::Hooks SpeechFeatures::typingHooks() {
  return {
      .start = [this] {
        if (!m_services.wayland.dictateStart()) {
          return false;
        }
        // The microphone would hear the reading voice.
        m_reader.pause();
        m_captions.setDictating(true);
        return true;
      },
      .preedit = [this](const std::string& text) { m_services.wayland.dictatePreedit(text); },
      .commit = [this](const std::string& text) { m_services.wayland.dictateCommit(text); },
      .end = [this] { m_services.wayland.dictateEnd(); },
      .language = [this] { return accessibilitySettings(m_services.config.config()).dictationLanguage; },
      .notice = [this](VoiceTyping::Notice notice) {
        switch (notice) {
        case VoiceTyping::Notice::Unavailable:
          notify("microphone", "speech.unavailable");
          return;
        case VoiceTyping::Notice::NoMicrophone:
          notify("microphone-mute", "speech.no-microphone");
          return;
        case VoiceTyping::Notice::Failed:
          notify("microphone", "speech.typing-failed");
          return;
        }
      },
      .changed = [this] {
        const VoiceTyping::State state = m_typing.state();
        m_captions.setDictating(state == VoiceTyping::State::Starting || state == VoiceTyping::State::Listening);
        refresh();
      },
      .levelChanged = [this] { m_services.levels(m_typing.levels()); },
      .now = [] { return VoiceTyping::Clock::now(); },
      .wake = waker(m_typingTimer, [this] { m_typing.tick(); }),
  };
}

LiveCaptions::Hooks SpeechFeatures::captionHooks() {
  return {
      .disable = [this] { later([this] { set("live_captions", false); }); },
      .notice = [this](LiveCaptions::Notice notice) {
        switch (notice) {
        case LiveCaptions::Notice::Unavailable:
          notify("badge-cc", "speech.unavailable");
          return;
        case LiveCaptions::Notice::NoSound:
          notify("badge-cc", "speech.no-sound");
          return;
        case LiveCaptions::Notice::Failed:
          notify("badge-cc", "speech.captions-failed");
          return;
        }
      },
      .changed = [this] {
        // The island only tells the state; the text is the panel's.
        if (std::exchange(m_captionsState, m_captions.state()) != m_captions.state()) {
          refresh();
        }
        m_panel.sync();
      },
      .now = [] { return LiveCaptions::Clock::now(); },
      .wake = waker(m_captionsTimer, [this] { m_captions.tick(); }),
  };
}

CaptionsPanel::Hooks SpeechFeatures::panelHooks() {
  return {
      .dockReserves = [this](wl_output* output) { return m_services.dockReserves(output); },
      .language =
          [this] { return speechLanguageName(accessibilitySettings(m_services.config.config()).captionsLanguage); },
      .setSource = [this](CaptionsSource source) {
        set("captions_source", std::string(enumToKey(kCaptionsSources, source)));
      },
      .setSize = [this](CaptionsSize size) { set("captions_size", std::string(enumToKey(kCaptionsSizes, size))); },
      .close = [this] { set("live_captions", false); },
  };
}

void SpeechFeatures::set(const char* key, ConfigOverrideValue value) {
  (void)m_services.config.setOverride({"accessibility", key}, std::move(value));
}

void SpeechFeatures::notify(const char* glyph, const char* textKey) {
  m_services.osd.show(OsdContent{
      .kind = OsdKind::Accessibility,
      .icon = glyph,
      .value = i18n::tr(textKey),
      .showProgress = false,
  });
}

void SpeechFeatures::later(std::function<void()> call) { DeferredCall::callLaterIfAlive(m_alive, std::move(call)); }

void SpeechFeatures::refresh() {
  if (std::exchange(m_refreshing, true)) {
    return;
  }
  later([this] {
    m_refreshing = false;
    m_services.activityChanged();
  });
}

void SpeechFeatures::onConfigReload() {
  const AccessibilityConfig& config = accessibilitySettings(m_services.config.config());
  m_captions.sync({
      .on = config.liveCaptions,
      .source = std::string(enumToKey(kCaptionsSources, config.captionsSource)),
      .language = config.captionsLanguage,
  });
  m_panel.sync();
}

void SpeechFeatures::setLocked(bool locked) {
  m_locked = locked;
  // Captions first: the end of a dictation must not start them again on a locked session.
  m_captions.setLocked(locked);
  m_reader.setLocked(locked);
  m_typing.setLocked(locked);
  m_panel.sync();
}

void SpeechFeatures::registerIpc(IpcService& ipc) {
  // Read aloud and voice typing never act on a locked session; the captions setting does not change there either.
  const auto bind = [this, &ipc](const auto& command, std::function<void()> act) {
    ipc.bind(command, [this, name = command.name, act = std::move(act)](const std::string& args) -> std::string {
      if (args.find_first_not_of(" \t\r\n") != std::string::npos) {
        return std::format("error: {} takes no arguments\n", name);
      }
      if (m_locked) {
        return "error: the session is locked\n";
      }
      act();
      return "ok\n";
    });
  };
  bind(noctalia::cli::msg::readAloud, [this] { m_reader.toggle(); });
  bind(noctalia::cli::msg::dictateToggle, [this] { m_typing.toggle(); });
  bind(noctalia::cli::msg::captionsToggle, [this] {
    set("live_captions", !accessibilitySettings(m_services.config.config()).liveCaptions);
  });
}

std::optional<LiveActivity> SpeechFeatures::offerActivity(
    const char* glyph, const char* titleKey, const std::string& page, std::function<void()> dismiss
) {
  const auto open = [this, page, dismiss] {
    later([this, page, dismiss] {
      dismiss();
      m_services.openSettings(page);
    });
  };
  return LiveActivity{
      .glyph = glyph,
      .title = i18n::tr(titleKey),
      .subtitle = i18n::tr("live-activity.download-in-settings"),
      .actionGlyph = "close",
      .action = dismiss,
      .secondaryGlyph = "download",
      .secondaryAction = open,
      .open = [open](wl_output* /*output*/) { open(); },
  };
}

std::optional<LiveActivity> SpeechFeatures::typingActivity() {
  switch (m_typing.state()) {
  case VoiceTyping::State::Idle:
    return std::nullopt;
  case VoiceTyping::State::NeedsLanguage:
    return offerActivity("microphone", "live-activity.typing-needs-language", "voice-typing", [this] { m_typing.stop(); });
  case VoiceTyping::State::Starting:
  case VoiceTyping::State::Listening:
    break;
  }
  std::string status;
  switch (m_typing.field()) {
  case VoiceTyping::Field::Off:
  case VoiceTyping::Field::Ready:
  case VoiceTyping::Field::KeysOnly:
    status = m_typing.state() == VoiceTyping::State::Starting
        ? i18n::tr("live-activity.listening-starting")
        : i18n::tr(
              "live-activity.listening-hint", "language",
              speechLanguageName(accessibilitySettings(m_services.config.config()).dictationLanguage)
          );
    break;
  case VoiceTyping::Field::NoField:
    status = i18n::tr("live-activity.dictation-no-field");
    break;
  case VoiceTyping::Field::Protected:
    status = i18n::tr("live-activity.dictation-protected");
    break;
  case VoiceTyping::Field::Composing:
    status = i18n::tr("live-activity.dictation-composing");
    break;
  }
  return LiveActivity{
      .glyph = "microphone",
      .title = i18n::tr("live-activity.listening"),
      .subtitle = std::move(status),
      .levels = m_typing.levels(),
  };
}

std::optional<LiveActivity> SpeechFeatures::readingActivity() {
  switch (m_reader.state()) {
  case ReadAloud::State::Idle:
  case ReadAloud::State::Selecting:
    return std::nullopt;
  case ReadAloud::State::NeedsVoice:
    return offerActivity("volume", "live-activity.read-needs-voice", "read-aloud", [this] { m_reader.stop(); });
  case ReadAloud::State::Starting:
  case ReadAloud::State::Reading:
  case ReadAloud::State::Paused:
    break;
  }
  const float rate = accessibilitySettings(m_services.config.config()).readRate;
  LiveActivity::Transport transport{
      .speed = speedText(rate),
      .chosen = kSpeeds.size(),
      .pick = [this](std::size_t index) {
        if (index < kSpeeds.size()) {
          m_reader.setRate(kSpeeds[index]);
        }
      },
      .paused = m_reader.state() == ReadAloud::State::Paused,
      .back = [this] { m_reader.skip(-1); },
      .toggle = [this] { m_reader.togglePause(); },
      .forward = [this] { m_reader.skip(1); },
  };
  for (std::size_t i = 0; i < kSpeeds.size(); ++i) {
    transport.speeds.push_back(speedText(kSpeeds[i]));
    if (std::abs(kSpeeds[i] - rate) < 0.001F) {
      transport.chosen = i;
    }
  }
  std::string sentence = m_reader.sentence();
  if (sentence.empty() && m_reader.state() == ReadAloud::State::Starting) {
    sentence = i18n::tr("live-activity.reading-starting");
  }
  return LiveActivity{
      .glyph = "volume",
      .title = i18n::tr(transport.paused ? "live-activity.reading-paused" : "live-activity.reading"),
      .subtitle = std::move(sentence),
      .actionGlyph = "close",
      .action = [this] { m_reader.stop(); },
      .ownText = true,
      .transport = std::move(transport),
  };
}

std::optional<LiveActivity> SpeechFeatures::activity() {
  if (auto typing = typingActivity()) {
    return typing;
  }
  if (auto reading = readingActivity()) {
    return reading;
  }
  if (m_captions.state() == LiveCaptions::State::NeedsLanguage) {
    return offerActivity(
        "badge-cc", "live-activity.captions-need-language", "live-captions", [this] { m_captions.dismiss(); }
    );
  }
  return std::nullopt;
}
