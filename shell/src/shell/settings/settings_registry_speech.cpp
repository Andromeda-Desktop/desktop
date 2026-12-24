// The Read Aloud, Live Captions and Voice Typing pages, and their rows on the Accessibility page.
#include "shell/settings/settings_registry_internal.h"
#include "speech/language_name.h"
#include "speech/speech_models.h"

namespace settings::registry_detail {

  namespace {

    std::string modelDetail(const SpeechModels& speech, const SpeechClient::Model& model) {
      using i18n::tr;
      const std::string size = tr(
          "settings.accessibility.megabytes", "value",
          std::to_string(std::max<std::uint64_t>(1, (model.size + 500'000) / 1'000'000))
      );
      if (model.state == "loading") {
        return tr("settings.accessibility.downloading", "value", std::to_string(SpeechModels::percent(model)));
      }
      if (model.state == "ready") {
        return tr("settings.accessibility.installed", "size", size);
      }
      if (model.state == "broken") {
        return tr("settings.accessibility.damaged");
      }
      const auto failure = speech.failures().find(model.name);
      if (failure == speech.failures().end()) {
        return size;
      }
      const std::string_view reason = failure->second;
      return tr(
          reason == "offline"        ? "settings.accessibility.failed-offline"
              : reason == "no-space" ? "settings.accessibility.failed-space"
              : reason == "checksum" ? "settings.accessibility.damaged"
                                     : "settings.accessibility.failed",
          "size", size
      );
    }

    // One row per model of the kind, with the one thing that can be done with it now.
    void addModels(RegistryContext& ctx, SettingsSection section, const std::string& group, std::string_view kind) {
      using i18n::tr;
      SpeechModels* speech = ctx.env.speech;
      if (speech->state() == SpeechModels::State::Unavailable) {
        ctx.entries.push_back(makeEntry(
            section, group, tr("speech.unavailable"), {}, {},
            ButtonSetting{.label = tr("settings.accessibility.try-again"), .action = [speech] { speech->refresh(); }},
            "speech download"
        ));
        return;
      }
      for (const SpeechClient::Model& model : speech->models()) {
        if (model.kind != kind) {
          continue;
        }
        const bool loading = model.state == "loading";
        const bool ready = model.state == "ready";
        ButtonSetting button{
            .label = tr(
                loading                  ? "settings.accessibility.cancel-download"
                    : ready              ? "settings.accessibility.remove"
                    : model.state == "broken" ? "settings.accessibility.download-again"
                                              : "settings.accessibility.download"
            ),
            .action = [speech, name = model.name, take = loading || ready] {
              if (take) {
                speech->remove(name);
              } else {
                speech->download(name);
              }
            },
        };
        // CC BY asks for the credit where the model is offered; the caption wraps to its own lines.
        ctx.entries.push_back(makeEntry(
            section, group, model.title, modelDetail(*speech, model) + "\n" + model.licence + " · " + model.author, {},
            std::move(button), "speech download " + StringUtils::join(model.languages, " ")
        ));
      }
    }

  } // namespace

  void add_speech_settings(RegistryContext& ctx) {
    using i18n::tr;
    using enum SettingsSection;
    if (ctx.env.speech == nullptr) {
      return;
    }
    const SpeechModels& speech = *ctx.env.speech;
    const AccessibilityConfig& cfg = ctx.cfg.accessibility;
    const auto path = [](const char* key) { return std::vector<std::string>{"accessibility", key}; };

    if (ctx.env.openPage) {
      const auto link = [&](const char* id, const std::string& title, std::string value, const char* page,
                            const char* tags) {
        ctx.entries.push_back(makeEntry(
            Accessibility, {}, title, {}, {},
            PageLinkSetting{
                .id = id,
                .value = std::move(value),
                .open = [openPage = ctx.env.openPage, page = std::string(page)] { openPage(page, {}); },
            },
            tags
        ));
      };
      // The chosen voice or the only ready one; with several and none chosen, the service picks by language.
      std::string voice;
      int ready = 0;
      for (const SpeechClient::Model& model : speech.models()) {
        if (model.kind != "voice") {
          continue;
        }
        if (model.name == cfg.readVoice) {
          voice = model.title;
        } else if (cfg.readVoice.empty() && model.state == "ready") {
          voice = ++ready == 1 ? model.title : tr("settings.accessibility.voice-default");
        }
      }
      link("accessibility.read_aloud_page", tr("settings.accessibility.read-aloud"), std::move(voice), "read-aloud",
           "accessibility assistive speak text to speech voice");
      link("accessibility.live_captions_page", tr("settings.accessibility.live-captions"),
           tr(cfg.liveCaptions ? "settings.accessibility.on" : "settings.accessibility.off"), "live-captions",
           "accessibility assistive subtitles deaf hearing transcribe");
      link("accessibility.voice_typing_page", tr("settings.accessibility.voice-typing"),
           speechLanguageName(cfg.dictationLanguage), "voice-typing",
           "accessibility assistive dictation speech to text microphone");
    }

    // Read Aloud
    {
      std::vector<SelectOption> voices{{"", tr("settings.accessibility.voice-default")}};
      for (const SpeechClient::Model& model : speech.models()) {
        if (model.kind == "voice" && model.state == "ready") {
          voices.push_back({model.name, model.title});
        }
      }
      if (!std::ranges::contains(voices, cfg.readVoice, &SelectOption::value)) {
        voices.push_back({cfg.readVoice, cfg.readVoice});
      }
      ctx.entries.push_back(makeEntry(
          ReadAloud, "read-aloud", tr("settings.accessibility.voice"), {}, path("read_voice"),
          SelectSetting{std::move(voices), cfg.readVoice}, "read aloud voice"
      ));
      SliderSetting speed(cfg.readRate, 0.5, 3.0, 0.25, false);
      speed.valueSuffix = kTimesSuffix;
      ctx.entries.push_back(makeEntry(
          ReadAloud, "read-aloud", tr("settings.accessibility.speed"), {}, path("read_rate"), std::move(speed),
          "read aloud speed rate"
      ));
      addModels(ctx, ReadAloud, "speech-voices", "voice");
    }

    // Live Captions
    {
      ctx.entries.push_back(makeEntry(
          LiveCaptions, "captions", tr("settings.accessibility.use-captions"), {}, path("live_captions"),
          ToggleSetting{cfg.liveCaptions}, "live captions subtitles"
      ));
      std::vector<SelectOption> sources;
      for (const auto& option : kCaptionsSources) {
        sources.push_back({std::string(option.key), tr(option.labelKey)});
      }
      ctx.entries.push_back(makeEntry(
          LiveCaptions, "captions", tr("settings.accessibility.listen-to"), {}, path("captions_source"),
          SelectSetting{std::move(sources), std::string(enumToKey(kCaptionsSources, cfg.captionsSource))},
          "live captions computer microphone"
      ));
      std::vector<SelectOption> sizes;
      for (const auto& option : kCaptionsSizes) {
        sizes.push_back({std::string(option.key), tr(option.labelKey)});
      }
      SelectSetting size{std::move(sizes), std::string(enumToKey(kCaptionsSizes, cfg.captionsSize))};
      size.segmented = true;
      ctx.entries.push_back(makeEntry(
          LiveCaptions, "captions", tr("settings.accessibility.captions-text-size"), {}, path("captions_size"),
          std::move(size), "live captions text size"
      ));
      ctx.entries.push_back(makeEntry(
          LiveCaptions, "captions", tr("settings.accessibility.captions-in-screenshots"), {},
          path("captions_in_screenshots"), ToggleSetting{cfg.captionsInScreenshots},
          "live captions screenshots screen sharing"
      ));
      addModels(ctx, LiveCaptions, "speech-languages", "listen");
    }

    // Voice Typing
    {
      std::vector<SelectOption> languages{{"", tr("settings.accessibility.language-automatic")}};
      const auto offer = [&](const std::string& code) {
        if (!code.empty() && !std::ranges::contains(languages, code, &SelectOption::value)) {
          languages.push_back({code, speechLanguageName(code)});
        }
      };
      for (const SpeechClient::Model& model : speech.models()) {
        if (model.kind == "listen" && model.state == "ready") {
          std::ranges::for_each(model.languages, offer);
        }
      }
      offer(cfg.dictationLanguage);
      ctx.entries.push_back(makeEntry(
          VoiceTyping, "voice-typing", tr("settings.accessibility.language"), {}, path("dictation_language"),
          SelectSetting{std::move(languages), cfg.dictationLanguage}, "voice typing dictation language"
      ));
      addModels(ctx, VoiceTyping, "typing-languages", "listen");
    }
  }

} // namespace settings::registry_detail
