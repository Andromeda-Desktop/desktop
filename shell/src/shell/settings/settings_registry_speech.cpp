// Reading aloud, live captions and voice typing, on the Accessibility page.
#include "config/accessibility_settings.h"
#include "models/model_text.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_model_rows.h"
#include "shell/settings/settings_registry_internal.h"
#include "speech/language_name.h"
#include "speech/speech_models.h"

namespace settings::registry_detail {

  namespace {

    std::string modelDetail(const SpeechModels& speech, const SpeechClient::Model& model) {
      using i18n::tr;
      const std::string size = modelSizeText(model.size);
      switch (model.state) {
      case ModelState::Loading:
        return tr("settings.accessibility.downloading", "value", std::to_string(modelPercent(model)));
      case ModelState::Ready:
        return tr("settings.accessibility.installed", "size", size);
      case ModelState::Broken:
        return tr("settings.accessibility.damaged");
      case ModelState::Included:
        return tr("settings.picture-text.included");
      case ModelState::Absent:
        break;
      }
      const auto failure = speech.failures().find(model.name);
      return failure == speech.failures().end() ? size : modelFailureText(failure->second, size);
    }

    // One row per model of the kind, with the one thing that can be done with it now.
    void addModels(RegistryContext& ctx, SettingsSection section, const std::string& group, std::string_view kind) {
      SpeechModels* speech = ctx.env.speech;
      for (const SpeechClient::Model& model : speech->models()) {
        if (model.kind != kind) {
          continue;
        }
        ButtonSetting button = modelButton(*speech, model);
        // CC BY asks for the credit where the model is offered; the caption wraps to its own lines.
        ctx.entries.push_back(makeEntry(
            section, group, model.title, modelDetail(*speech, model) + "\n" + model.licence + " · " + model.author, {},
            std::move(button), "speech download " + StringUtils::join(model.languages, " ")
        ));
      }
    }

    // What a feature does with its shortcut as it is bound now, or `unbound` without one.
    std::string withKey(const RegistryContext& ctx, const char* action, const char* bound, const char* unbound) {
      const SettingsControl* compositor = ctx.env.compositorSettings;
      const std::string key = compositor != nullptr ? shortcutFor(*compositor, action) : std::string();
      if (!key.empty()) {
        return i18n::tr(bound, "key", key);
      }
      return unbound != nullptr ? i18n::tr(unbound) : std::string();
    }

  } // namespace

  void add_speech_settings(RegistryContext& ctx) {
    using i18n::tr;
    using enum SettingsSection;
    if (ctx.env.speech == nullptr) {
      return;
    }
    const SpeechModels& speech = *ctx.env.speech;
    const AccessibilityConfig& cfg = accessibilitySettings(ctx.cfg);
    const auto path = [](const char* key) { return std::vector<std::string>{"accessibility", key}; };

    // Read Aloud
    {
      std::vector<SelectOption> voices{{"", tr("settings.accessibility.voice-default")}};
      for (const SpeechClient::Model& model : speech.models()) {
        if (model.kind == "voice" && model.state == ModelState::Ready) {
          voices.push_back({model.name, model.title});
        }
      }
      if (!std::ranges::contains(voices, cfg.readVoice, &SelectOption::value)) {
        voices.push_back({cfg.readVoice, cfg.readVoice});
      }
      ctx.entries.push_back(makeEntry(
          ReadAloud, "read-aloud", tr("settings.accessibility.voice"),
          withKey(ctx, "shell:read-aloud", "settings.accessibility.read-footnote", nullptr), path("read_voice"),
          SelectSetting{std::move(voices), cfg.readVoice}, "read aloud voice"
      ));
      SliderSetting speed(cfg.readRate, 0.5, 3.0, 0.25, false);
      speed.valueSuffix = kTimesSuffix;
      ctx.entries.push_back(makeEntry(
          ReadAloud, "read-aloud", tr("settings.accessibility.speed"), {}, path("read_rate"), std::move(speed),
          "read aloud speed rate"
      ));
      if (ctx.env.speech->state() == SpeechModels::State::Unavailable) {
        ctx.entries.push_back(makeEntry(
            ReadAloud, "speech-voices", tr("speech.unavailable"), {}, {}, modelRetryButton(*ctx.env.speech),
            "speech download"
        ));
      } else {
        addModels(ctx, ReadAloud, "speech-voices", "voice");
      }
    }

    // Live Captions
    {
      ctx.entries.push_back(makeEntry(
          LiveCaptions, "captions", tr("settings.accessibility.use-captions"),
          withKey(
              ctx, "shell:captions-toggle", "settings.accessibility.captions-footnote",
              "settings.accessibility.captions-private-footnote"
          ),
          path("live_captions"),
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
        if (model.kind == "listen" && model.state == ModelState::Ready) {
          std::ranges::for_each(model.languages, offer);
        }
      }
      offer(cfg.dictationLanguage);
      ctx.entries.push_back(makeEntry(
          VoiceTyping, "voice-typing", tr("settings.accessibility.language"),
          withKey(
              ctx, "shell:dictate-toggle", "settings.accessibility.typing-footnote",
              "settings.accessibility.typing-private-footnote"
          ),
          path("dictation_language"),
          SelectSetting{std::move(languages), cfg.dictationLanguage}, "voice typing dictation language"
      ));
    }
  }

} // namespace settings::registry_detail
