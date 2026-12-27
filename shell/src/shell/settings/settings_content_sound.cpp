#include "shell/settings/settings_content_sound.h"

#include "i18n/i18n.h"
#include "pipewire/audio_glyphs.h"
#include "pipewire/audio_route_selection.h"
#include "pipewire/pipewire_service.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_row_pieces.h"
#include "app_catalog/app_identity.h"
#include "app_catalog/desktop_entry.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/style.h"

#include <algorithm>
#include <format>
#include <functional>
#include <memory>
#include <utility>

namespace settings {
  namespace {

    std::string text(std::string_view key) { return i18n::tr("settings.sound." + std::string(key)); }

    std::string_view outputGlyph(const SinkChoice& choice) {
      const auto& type = choice.port != nullptr ? choice.port->type : choice.node->portType;
      if ((choice.node != nullptr && choice.node->name.starts_with("bluez_output."))
          || type == "headphones"
          || type == "headset") {
        return "headphones";
      }
      return type == "hdmi" || type == "displayport" ? "device-desktop"
          : type == "speaker"                        ? "device-laptop"
                                                     : "volume";
    }

    std::string_view inputGlyph(const SinkChoice& choice) {
      const auto& type = choice.port != nullptr ? choice.port->type : choice.node->portType;
      return (choice.node != nullptr && choice.node->name.starts_with("bluez_input.")) || type == "headset"
          ? "headphones"
          : "microphone";
    }

    // The devices, one press each, over the volume of the one in use; the symbol at the slider mutes it.
    std::unique_ptr<Flex> devices(bool output, const SettingsSoundContext& ctx) {
      const float scale = ctx.scale;
      PipeWireService* audio = ctx.audio;
      const AudioState& state = audio->state();
      std::vector<SinkChoice> choices;
      if (output) {
        choices = sinkChoices(state);
      } else {
        for (const AudioNode& node : state.sources) {
          if (node.available || node.id == state.defaultSourceId) {
            choices.push_back({.node = &node, .pickId = node.id, .current = node.id == state.defaultSourceId});
          }
        }
        for (const AudioPort& port : state.otherProfileInputs) {
          choices.push_back({.port = &port});
        }
      }
      std::vector<pieces::ListRow> rows;
      for (const SinkChoice& choice : choices) {
        rows.push_back({
            .glyph = output ? outputGlyph(choice) : inputGlyph(choice),
            .label = choice.label(),
            .detail = {},
            .chosen = choice.current,
            .press = [audio, output, current = choice.current, id = choice.pickId, port = choice.portId()] {
              if (current) {
                return;
              }
              if (output || id == 0) {
                (void)audio->requestDefaultDevice(id, port);
              } else {
                audio->setDefaultSource(id);
              }
            },
        });
      }
      if (rows.empty()) {
        rows.push_back({.glyph = {}, .label = text("no-devices"), .detail = {}, .press = {}});
      }
      std::unique_ptr<Node> volume;
      if (const AudioNode* node = output ? audio->defaultSink() : audio->defaultSource(); node != nullptr) {
        volume = pieces::amount(
            {.value = node->volume,
             .min = 0.0,
             .max = 1.0,
             .step = 0.01,
             .name = text(output ? "output-volume" : "input-volume"),
             .low = page_rows::iconButton(
                 audioVolumeGlyph(node->volume, node->muted, !output), text(node->muted ? "unmute" : "mute"), scale,
                 [audio, output, id = node->id, muted = node->muted] {
                   if (output) {
                     audio->setSinkMuted(id, !muted);
                   } else {
                     audio->setSourceMuted(id, !muted);
                   }
                 }
             ),
             .high = nullptr,
             .moved =
                 [audio, output, id = node->id](double value) {
                   if (output) {
                     audio->setSinkVolume(id, static_cast<float>(value));
                   } else {
                     audio->setSourceVolume(id, static_cast<float>(value));
                   }
                 },
             .out = output ? ctx.outputSlider : ctx.inputSlider},
            scale
        );
      }
      return pieces::listed(text(output ? "output" : "input"), std::move(rows), std::move(volume), scale);
    }

    // Each app that plays: its picture and name, its own volume, and a mute button.
    void addPrograms(Flex& content, const SettingsSoundContext& ctx) {
      const float scale = ctx.scale;
      PipeWireService* audio = ctx.audio;
      const auto& programs = audio->state().programOutputs;
      if (programs.empty()) {
        return;
      }
      content.addChild(pieces::heading(text("apps"), scale));
      const auto entries = desktopEntriesSnapshot();
      auto grid = pieces::thirds(scale);
      for (const auto& program : programs) {
        std::unique_ptr<Node> icon;
        for (const std::string& key :
             {program.applicationId, program.applicationBinary, program.iconName, program.applicationName}) {
          if (const auto entry = key.empty() ? std::nullopt : app_identity::findDesktopEntry(key, *entries);
              icon == nullptr && entry.has_value() && ctx.appIcon) {
            icon = ctx.appIcon(*entry, Tokens::sizeSymbolL * scale);
          }
        }
        if (icon == nullptr) {
          icon = page_rows::symbol("music", Tokens::sizeSymbol * scale, ColorRole::Label2);
        }
        std::string name = !program.applicationName.empty() ? program.applicationName
            : !program.streamTitle.empty()                  ? program.streamTitle
                                                             : program.description;
        auto mute = page_rows::iconButton(
            program.muted ? "volume-off" : "volume", text(program.muted ? "unmute" : "mute"), scale,
            [audio, id = program.id, muted = program.muted] { audio->setProgramOutputMuted(id, !muted); }
        );
        Slider* slider = nullptr;
        auto volume = pieces::amount(
            {.value = program.volume,
             .min = 0.0,
             .max = 1.0,
             .step = 0.01,
             .name = name,
             .low = nullptr,
             .high = nullptr,
             .moved = [audio,
                       id = program.id](double value) { audio->setProgramOutputVolume(id, static_cast<float>(value)); },
             .out = &slider},
            scale
        );
        if (ctx.programSliders != nullptr) {
          ctx.programSliders->emplace_back(program.id, slider);
        }
        grid->addChild(pieces::app(std::move(icon), std::move(name), std::move(mute), std::move(volume), scale));
      }
      content.addChild(std::move(grid));
    }

    void addDesktopSounds(Flex& content, const SettingsSoundContext& ctx, const RowPieces& page) {
      const auto* all = page.row("audio.enable_sounds");
      if (all == nullptr) {
        return;
      }
      const float scale = ctx.scale;
      page.add(content, pieces::heading(text("effects"), scale, page.factory().makeEntryControl(*all)), {all});
      auto grid = pieces::quarters(scale);
      page.line(*grid, page.row("audio.enable_notification_sounds"), text("effects-alerts"), "bell");
      page.line(*grid, page.row("audio.enable_volume_sounds"), text("effects-volume-keys"), "keyboard");
      page.line(*grid, page.row("audio.enable_screenshot_sounds"), text("effects-screenshots"), "screenshot");
      if (const auto* loud = page.row("audio.sound_volume"); loud != nullptr) {
        page.add(
            *grid, pieces::line("volume", {}, pieces::amount(page.slider(*loud, text("effects-volume")), scale), scale),
            {loud}
        );
      }
      if (!grid->children().empty()) {
        content.addChild(std::move(grid));
      }
    }

    std::vector<std::string> applyArgs(const SpeakerStatus& s) {
      return {"apply", "--profile", s.basic() ? "generic" : s.profile, "--loudness", std::format("{}", s.loudnessDb),
              "--bass", std::format("{}", s.bass), "--ieq", s.ieq, "--width", std::format("{}", s.width)};
    }

    // The values side by side; picking one applies `s` with `field` set to it.
    std::unique_ptr<Node> pick(
        const std::vector<std::string>& values, std::string SpeakerStatus::* field, std::string_view prefix,
        bool enabled, const SettingsSoundContext& ctx, const SpeakerStatus& s
    ) {
      std::vector<ui::SegmentedOption> options;
      std::size_t index = 0;
      for (std::size_t i = 0; i < values.size(); ++i) {
        options.push_back({.label = text(std::string(prefix) + values[i])});
        index = values[i] == s.*field ? i : index;
      }
      return ui::segmented({
          .options = std::move(options),
          .selectedIndex = index,
          .scale = ctx.scale,
          .enabled = enabled,
          .equalSegmentWidths = true,
          .onChange = [run = ctx.runSpeaker, s, values, field](std::size_t i) {
            if (i < values.size() && values[i] != s.*field) {
              SpeakerStatus next = s;
              next.*field = values[i];
              run(applyArgs(next));
            }
          },
      });
    }

    // The laptop's own speakers: the switch at the heading, what they are made for, their tone, and the fine amounts.
    void addSpeakers(Flex& content, const SettingsSoundContext& ctx) {
      const SpeakerStatus* status = ctx.speakerStatus;
      if (status == nullptr || !status->speakers || ctx.speakerPhase == SpeakerPhase::Unavailable) {
        return;
      }
      const float scale = ctx.scale;
      const auto run = ctx.runSpeaker;
      const SpeakerStatus s = *status;
      const bool idle = !speakerBusy(ctx.speakerPhase);
      const bool on = idle && s.enabled;

      auto fuller = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
      fuller->addChild(pieces::amountWord(text("enhance-speakers"), scale));
      fuller->addChild(
          ui::toggle({
              .checked = s.enabled,
              .enabled = idle,
              .scale = scale,
              .onChange = [run, s](bool checked) { run(checked ? applyArgs(s) : std::vector<std::string>{"off"}); },
          })
      );
      content.addChild(pieces::heading(text("speakers"), scale, std::move(fuller)));

      auto choices = pieces::pairs(scale);
      if (!s.basic() && s.profiles.size() > 1) {
        choices->addChild(
            pieces::titled(text("style"), pick(s.profiles, &SpeakerStatus::profile, "style-", on, ctx, s), scale)
        );
      }
      if (!s.basic() && s.ieqs.size() > 1) {
        choices->addChild(pieces::titled(text("tone"), pick(s.ieqs, &SpeakerStatus::ieq, "tone-", on, ctx, s), scale));
      }
      if (!choices->children().empty()) {
        content.addChild(std::move(choices));
      }

      auto amounts = pieces::thirds(scale);
      // Apply once it rests: each apply restarts the filter chain.
      const auto add = [&](std::string_view label, double max, double step, double SpeakerStatus::* field) {
        amounts->addChild(
            pieces::titled(
                text(label),
                pieces::amount(
                    {.value = s.*field,
                     .min = 0.0,
                     .max = max,
                     .step = step,
                     .name = text(label),
                     .low = nullptr,
                     .high = nullptr,
                     .moved = {},
                     .commit =
                         [run, s, field](double value) {
                           if (value != s.*field) {
                             SpeakerStatus next = s;
                             next.*field = value;
                             run(applyArgs(next));
                           }
                         },
                     .enabled = on},
                    scale
                ),
                scale, pieces::Room::Tight
            )
        );
      };
      add("bass", 10.0, 1.0, &SpeakerStatus::bass);
      add("loudness", 12.0, 1.0, &SpeakerStatus::loudnessDb);
      if (!s.basic()) {
        add("width", 1.0, 0.1, &SpeakerStatus::width);
      }
      content.addChild(std::move(amounts));

      if (s.basic() && s.windows) {
        const bool importing = ctx.speakerPhase == SpeakerPhase::Importing;
        const bool failed = ctx.speakerPhase == SpeakerPhase::ImportFailed;
        content.addChild(
            pieces::line(
                "brand-windows",
                importing    ? text("windows-reading")
                    : failed ? ctx.speakerError
                             : text("windows-found"),
                importing ? std::unique_ptr<Node>(
                                ui::spinner({.spinnerSize = Tokens::sizeSymbolInline * scale, .spinning = true})
                            )
                          : page_rows::plainButton(
                                text(failed ? "try-again" : "use-tuning"), ButtonVariant::Default, scale,
                                [run] { run({"import-windows"}); }
                            ),
                scale
            )
        );
      }
      if (ctx.speakerPhase == SpeakerPhase::ApplyFailed) {
        content.addChild(pieces::note(ctx.speakerError, scale, ColorRole::DangerText));
      } else {
        content.addChild(
            pieces::note(
                (s.basic() ? text("basic-tuning") : i18n::tr("settings.sound.tuned-from-windows", "vendor", s.source))
                    + " · "
                    + text("speaker-note"),
                scale
            )
        );
      }
    }

  } // namespace

  void addSettingsSound(Flex& content, const SettingsSoundContext& ctx) {
    const float scale = ctx.scale;
    const RowPieces page(*ctx.factory, ctx.rows);
    if (ctx.audio == nullptr) {
      page_rows::addEmptyState(content, "volume-off", text("unavailable"), scale);
    } else {
      auto both = pieces::pairs(scale);
      both->addChild(devices(true, ctx));
      both->addChild(devices(false, ctx));
      content.addChild(std::move(both));
      addPrograms(content, ctx);
    }
    addDesktopSounds(content, ctx, page);
    if (ctx.audio != nullptr) {
      addSpeakers(content, ctx);
    }
    auto more = pieces::pairs(scale);
    page.line(*more, page.row("audio.auto_switch_hdmi"), text("switch-new"));
    page.line(*more, page.row("audio.enable_overdrive"), text("louder"));
    if (!more->children().empty()) {
      content.addChild(pieces::heading(text("more"), scale));
      content.addChild(std::move(more));
    }
  }

  std::string soundDeviceSignature(const PipeWireService* audio) {
    if (audio == nullptr) {
      return {};
    }
    const AudioState& state = audio->state();
    std::string out = std::format("{}/{}:", state.defaultSinkId, state.defaultSourceId);
    for (const auto& node : state.sinks) {
      out += std::format("{}{}:{}:{}:{}:{},", node.id, node.muted ? "m" : "", node.name, node.description,
                         node.available, node.enhances);
      out += audioPortSignature(node);
    }
    out += '|';
    for (const auto& node : state.sources) {
      out += std::format("{}{},", node.id, node.muted ? "m" : "");
    }
    out += otherProfileSignature(state);
    out += '|';
    for (const auto& node : state.programOutputs) {
      out += std::format("{}{},", node.id, node.muted ? "m" : "");
    }
    return out;
  }

} // namespace settings
