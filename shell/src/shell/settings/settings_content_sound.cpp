#include "shell/settings/settings_content_sound.h"

#include "app_catalog/app_identity.h"
#include "app_catalog/desktop_entry.h"
#include "core/deferred_call.h"
#include "i18n/i18n.h"
#include "pipewire/audio_glyphs.h"
#include "pipewire/audio_route_selection.h"
#include "pipewire/pipewire_service.h"
#include "pipewire/pipewire_spectrum.h"
#include "render/animation/animation_manager.h"
#include "render/scene/accessible.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_places.h"
#include "shell/settings/settings_row_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "system/easyeffects_service.h"
#include "tokens/settings.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/style.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <functional>
#include <initializer_list>
#include <memory>
#include <utility>

namespace settings {

  SoundPageState::SoundPageState() = default;
  SoundPageState::~SoundPageState() = default;

  void SoundPageState::stopMicrophone() {
    microphone.reset();
    meterLit = 0;
  }

  void SoundPageState::reset() {
    stopMicrophone();
    moreOutput = false;
    moreInput = false;
    speakers = false;
    desktop = false;
    routing = 0;
  }

  namespace {

    constexpr const float& kTileHeight = Tokens::componentSettingsOutputTileHeight;
    constexpr const float& kPercentWidth = Tokens::componentSettingsPercentWidth;
    constexpr int kMeterBars = 24;
    constexpr const float& kMeterBarWidth = Tokens::componentSettingsMeterBarWidth;
    constexpr const float& kMeterBarGap = Tokens::componentSettingsMeterBarGap;
    constexpr const float& kMeterBarHeight = Tokens::spaceP12;
    constexpr float kMeterFloorDb = -50.0F;
    constexpr std::chrono::milliseconds kMeterInterval{60};
    // A forgotten check ends by itself.
    constexpr std::chrono::seconds kMeterLongest{60};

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

    std::unique_ptr<Label> words(std::string value, float size, ColorRole role, int lines = 1) {
      return ui::label({
          .text = std::move(value),
          .fontSize = size,
          .color = colorSpecFromRole(role),
          .maxLines = lines,
          .ellipsize = TextEllipsize::End,
      });
    }

    std::string percent(double value, bool muted) {
      return muted ? text("muted") : std::format("{}%", static_cast<int>(std::lround(value * 100.0)));
    }

    // Mute, the slider, the figure, and whatever stands after it.
    struct Volume {
      double value = 0.0;
      bool muted = false;
      std::string name;
      std::string glyph;
      std::function<void()> mute;
      std::function<void(double)> moved;
      Slider** out = nullptr;
      std::unique_ptr<Node> action;
      bool muteLast = false;
    };

    std::unique_ptr<Flex> volumeRow(Volume volume, float scale) {
      auto figure = words(percent(volume.value, volume.muted), Style::fontSizeBody * scale, ColorRole::Label2);
      figure->setMinWidth(kPercentWidth * scale);
      figure->setTextAlign(TextAlign::End);
      Label* shown = figure.get();
      auto mute = page_rows::iconButton(
          volume.glyph, text(volume.muted ? "unmute" : "mute"), scale, std::move(volume.mute)
      );
      // A device's mute starts its line; an app's ends it, after the figure.
      if (volume.muteLast) {
        volume.action = std::move(mute);
      }
      auto line = pieces::amount(
          {.value = volume.value,
           .min = 0.0,
           .max = 1.0,
           .step = 0.01,
           .name = std::move(volume.name),
           .low = std::move(mute),
           .high = std::move(figure),
           .moved =
               [moved = std::move(volume.moved), shown, muted = volume.muted](double value) {
                 shown->setText(percent(value, muted));
                 moved(value);
               },
           .out = volume.out},
          scale
      );
      line->setMinHeight(metrics::kGroupRowHeight * scale);
      if (volume.action != nullptr) {
        line->addChild(std::move(volume.action));
      }
      return line;
    }

    Volume deviceVolume(const SettingsSoundContext& ctx, const AudioNode& node, bool output) {
      PipeWireService* audio = ctx.audio;
      return {
          .value = node.volume,
          .muted = node.muted,
          .name = text(output ? "output-volume" : "input-volume"),
          .glyph = std::string(audioVolumeGlyph(node.volume, node.muted, !output)),
          .mute =
              [audio, output, id = node.id, muted = node.muted] {
                if (output) {
                  audio->setSinkMuted(id, !muted);
                } else {
                  audio->setSourceMuted(id, !muted);
                }
              },
          .moved =
              [audio, output, id = node.id](double value) {
                if (output) {
                  audio->setSinkVolume(id, static_cast<float>(value));
                } else {
                  audio->setSourceVolume(id, static_cast<float>(value));
                }
              },
          .out = output ? ctx.outputSlider : ctx.inputSlider,
          .action = nullptr,
      };
    }

    // One output as a picture; a press sends the sound there.
    std::unique_ptr<Node> tile(const SettingsSoundContext& ctx, const SinkChoice& choice) {
      const float scale = ctx.scale;
      PipeWireService* audio = ctx.audio;
      const std::string label = choice.label();
      const bool chosen = choice.current;
      const float radius = Style::scaledRadius(Tokens::radiusR12, scale);
      return ui::button({
          .enabled = choice.available(),
          .variant = ButtonVariant::Default,
          .tooltip = label,
          .minHeight = kTileHeight * scale,
          .paddingV = Tokens::spaceP8 * scale,
          .paddingH = Tokens::spaceP12 * scale,
          .radius = radius,
          .onClick =
              [audio, chosen, id = choice.pickId, port = choice.portId()] {
                if (!chosen) {
                  (void)audio->requestDefaultDevice(id, port);
                }
              },
          .configure =
              [&](Button& button) {
                button.setDirection(FlexDirection::Vertical);
                button.setAlign(FlexAlign::Center);
                button.setJustify(FlexJustify::Center);
                button.setGap(Tokens::spaceP8 * scale);
                button.setAccessible(
                    {.role = AccessibleRole::RadioButton, .name = label, .checked = chosen, .actionName = "press"}
                );
                button.setCheckBadge(chosen, scale, radius, /*badge=*/true, colorSpecFromRole(ColorRole::Accent));
                button.addChild(page_rows::symbol(
                    outputGlyph(choice), Tokens::spaceP24 * scale, chosen ? ColorRole::Label1 : ColorRole::Label2
                ));
                auto name = words(label, Tokens::typeFootnote.size * scale, ColorRole::Label1);
                name->setFontWeight(chosen ? FontWeight::SemiBold : FontWeight::Normal);
                name->setTextAlign(TextAlign::Center);
                button.addChild(std::move(name));
              },
      });
    }

    std::unique_ptr<Flex> nothing(std::string glyph, std::string title, std::string body, float scale) {
      auto line = ui::row({.align = FlexAlign::Center,
                           .gap = Tokens::spaceP12 * scale,
                           .minHeight = 56.0F * scale,
                           .fillWidth = true});
      line->addChild(page_rows::symbol(glyph, Tokens::sizeSymbol * scale, ColorRole::Label2));
      auto about = ui::column({.align = FlexAlign::Start, .flexGrow = 1.0F});
      about->addChild(words(std::move(title), Style::fontSizeBody * scale, ColorRole::Label1));
      about->addChild(words(std::move(body), Tokens::typeFootnote.size * scale, ColorRole::Label2, 2));
      line->addChild(std::move(about));
      return line;
    }

    // The EasyEffects profile of one side; nothing without profiles.
    void addEffects(Flex& card, const SettingsSoundContext& ctx, AudioEffectsProfileKind kind, std::string title) {
      EasyEffectsService* effects = ctx.effects;
      if (effects == nullptr || effects->effectsProfiles(kind).empty()) {
        return;
      }
      const std::vector<std::string> profiles = effects->effectsProfiles(kind);
      const auto active = std::ranges::find(profiles, effects->activeEffectsProfile(kind));
      card.addChild(group::row(
          std::move(title),
          ui::select({
              .options = profiles,
              .selectedIndex = active == profiles.end()
                  ? std::nullopt
                  : std::optional(static_cast<std::size_t>(active - profiles.begin())),
              .onSelectionChanged =
                  [effects, kind](std::size_t, std::string_view profile) {
                    if (effects->loadEffectsProfile(kind, profile)) {
                      effects->refreshAsync();
                    }
                  },
          }),
          ctx.scale
      ));
    }

    void addSwitch(Flex& card, const RowPieces& page, std::string_view key, std::string title, float scale) {
      if (const auto* entry = page.row(key); entry != nullptr) {
        page.add(card, group::row(std::move(title), page.factory().makeEntryControl(*entry), scale), {entry});
      }
    }

    void addOutput(Flex& content, const SettingsSoundContext& ctx, const RowPieces& page) {
      const float scale = ctx.scale;
      SoundPageState* state = ctx.page;
      Flex& card = group::add(
          content, text("output"), scale,
          group::more(text("more"), text("more-output"), scale, [state, rebuild = ctx.rebuild] {
            state->moreOutput = !state->moreOutput;
            rebuild();
          })
      );
      const std::vector<SinkChoice> choices = sinkChoices(ctx.audio->state());
      if (choices.empty()) {
        card.addChild(nothing("volume-off", text("no-output"), text("no-output-body"), scale));
      } else {
        auto tiles = pieces::quarters(scale);
        tiles->setGap(Tokens::spaceP12 * scale);
        for (const SinkChoice& choice : choices) {
          tiles->addChild(tile(ctx, choice));
        }
        auto room = ui::column({.align = FlexAlign::Stretch, .fillWidth = true});
        room->setPadding(Tokens::spaceP16 * scale, 0.0F, Tokens::spaceP8 * scale, 0.0F);
        room->addChild(std::move(tiles));
        card.addChild(std::move(room));
      }
      if (const AudioNode* node = ctx.audio->defaultSink(); node != nullptr) {
        Volume volume = deviceVolume(ctx, *node, true);
        volume.action = group::button(text("test"), ButtonVariant::Default, scale, ctx.testSound);
        card.addChild(volumeRow(std::move(volume), scale));
      }
      if (state->moreOutput) {
        addSwitch(card, page, "audio.auto_switch_hdmi", text("switch-new"), scale);
        addSwitch(card, page, "audio.enable_overdrive", text("louder"), scale);
        addEffects(card, ctx, AudioEffectsProfileKind::Output, text("effects-profile"));
      }
    }

    // The level bars. The capture lives only as long as a row of them stands: one that goes, and that no rebuild
    // replaces in the same pass, ends it.
    class MeterRow final : public Flex {
    public:
      MeterRow(SoundPageState& page, float scale)
          : m_page(&page), m_alive(page.alive), m_row(++page.meterRow), m_bars(kMeterBars) {
        setDirection(FlexDirection::Horizontal);
        setAlign(FlexAlign::Center);
        setGap(kMeterBarGap * scale);
        for (Box*& bar : m_bars) {
          addChild(ui::box({
              .out = &bar,
              .radius = Tokens::spaceP2 * scale,
              .width = kMeterBarWidth * scale,
              .height = kMeterBarHeight * scale,
          }));
        }
        paint();
      }

      ~MeterRow() override {
        DeferredCall::callLaterIfAlive(m_alive, [page = m_page, row = m_row] {
          if (page->meterRow == row) {
            page->stopMicrophone();
          }
        });
      }

      void paint() {
        for (int i = 0; i < kMeterBars; ++i) {
          m_bars[static_cast<std::size_t>(i)]->setFill(
              colorSpecFromRole(i < m_page->meterLit ? ColorRole::Success : ColorRole::Fill2)
          );
        }
      }

      // Follows the microphone for what is left of the check, on the window's frames.
      void listen(AnimationManager& animations, PipeWireService& audio, const std::function<void()>& rebuild) {
        const auto left = std::chrono::duration<float, std::milli>(m_page->micUntil - std::chrono::steady_clock::now());
        const auto end = [this, rebuild] {
          m_page->stopMicrophone();
          rebuild();
        };
        animations.animateTimer(
            0.0F, 1.0F, std::max(left.count(), 0.0F), Easing::Linear,
            [this, &audio, end, next = std::chrono::steady_clock::time_point{}](float /*progress*/) mutable {
              const auto now = std::chrono::steady_clock::now();
              if (m_page->microphone == nullptr || now < next) {
                return;
              }
              next = now + kMeterInterval;
              // Frames count a stall short, so the clock ends the check too.
              if (audio.state().defaultSourceId == 0 || now >= m_page->micUntil) {
                end();
                return;
              }
              const float peak = m_page->microphone->takePeak();
              const float db = peak > 0.0F ? 20.0F * std::log10(peak) : kMeterFloorDb;
              const float part = std::clamp((db - kMeterFloorDb) / -kMeterFloorDb, 0.0F, 1.0F);
              const int lit = static_cast<int>(std::lround(part * kMeterBars));
              // Falls slower than it rises, so a word can be seen.
              m_page->meterLit = std::max(lit, m_page->meterLit - 2);
              paint();
            },
            end, this
        );
      }

    private:
      SoundPageState* m_page;
      std::weak_ptr<const void> m_alive;
      std::uint64_t m_row;
      std::vector<Box*> m_bars;
    };

    // Listens to the microphone in use while pressed and shows how loud it hears.
    void addMicrophoneCheck(Flex& line, const SettingsSoundContext& ctx) {
      const float scale = ctx.scale;
      SoundPageState* page = ctx.page;
      PipeWireService* audio = ctx.audio;
      const std::uint32_t source = audio->state().defaultSourceId;
      if (source == 0) {
        page->stopMicrophone(); // the capture would fall back to what the speakers play
        return;
      }
      if (page->microphone != nullptr) {
        page->microphone->setTargetNodeId(source);
        page->microphone->handleAudioStateChanged();
      }
      auto control = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale});
      control->addChild(group::button(
          text(page->microphone != nullptr ? "mic-check-stop" : "mic-check-start"), ButtonVariant::Tonal, scale,
          [page, audio, rebuild = ctx.rebuild] {
            if (page->microphone != nullptr) {
              page->stopMicrophone();
            } else if (const std::uint32_t id = audio->state().defaultSourceId; id != 0) {
              page->microphone = std::make_unique<PipeWireSpectrum>(*audio);
              page->microphone->setTargetNodeId(id);
              (void)page->microphone->addChangeListener(1, [] {});
              page->micUntil = std::chrono::steady_clock::now() + kMeterLongest;
            }
            rebuild();
          }
      ));
      auto bars = std::make_unique<MeterRow>(*page, scale);
      if (page->microphone != nullptr && ctx.animations != nullptr) {
        bars->listen(*ctx.animations, *audio, ctx.rebuild);
      }
      control->addChild(std::move(bars));
      line.addChild(words(text("mic-check"), Style::fontSizeBody * scale, ColorRole::Label2));
      line.addChild(std::move(control));
    }

    void addInput(Flex& content, const SettingsSoundContext& ctx) {
      const float scale = ctx.scale;
      SoundPageState* page = ctx.page;
      PipeWireService* audio = ctx.audio;
      const AudioState& state = audio->state();
      std::unique_ptr<Node> more;
      if (ctx.effects != nullptr && !ctx.effects->effectsProfiles(AudioEffectsProfileKind::Input).empty()) {
        more = group::more(text("more"), text("more-input"), scale, [page, rebuild = ctx.rebuild] {
          page->moreInput = !page->moreInput;
          rebuild();
        });
      }
      Flex& card = group::add(content, text("input"), scale, std::move(more));

      std::vector<std::string> names;
      std::vector<std::pair<std::uint32_t, AudioPortId>> picks;
      std::optional<std::size_t> current;
      for (const AudioNode& node : state.sources) {
        if (node.available || node.id == state.defaultSourceId) {
          if (node.id == state.defaultSourceId) {
            current = names.size();
          }
          names.push_back(audioDeviceLabel(node));
          picks.emplace_back(node.id, AudioPortId{});
        }
      }
      for (const AudioPort& port : state.otherProfileInputs) {
        names.push_back(port.label);
        picks.emplace_back(0, port.id);
      }
      if (names.empty()) {
        card.addChild(nothing("microphone-off", text("no-input"), text("no-input-body"), scale));
        return;
      }
      // The microphone in use at the start of the line, the check of it at the end.
      auto line = ui::row({.align = FlexAlign::Center,
                           .wrap = true,
                           .gap = Tokens::spaceP12 * scale,
                           .minHeight = metrics::kGroupRowHeight * scale,
                           .fillWidth = true});
      line->setPadding(Tokens::spaceP8 * scale, 0.0F); // a row that wraps packs its lines at the top
      line->addChild(page_rows::symbol("microphone",Tokens::sizeSymbol * scale, ColorRole::Label2));
      Select* select = nullptr;
      line->addChild(ui::select({
          .out = &select,
          .options = std::move(names),
          .selectedIndex = current,
          .width = Tokens::componentSettingsControlWide * scale,
          .onSelectionChanged =
              [audio, picks](std::size_t index, std::string_view) {
                if (index >= picks.size()) {
                  return;
                }
                const auto& [id, port] = picks[index];
                if (id == 0) {
                  (void)audio->requestDefaultDevice(0, port);
                } else {
                  audio->setDefaultSource(id);
                }
              },
      }));
      select->accessibleState().name = text("input-device");
      line->addChild(ui::row({.flexGrow = 1.0F}));
      addMicrophoneCheck(*line, ctx);
      card.addChild(std::move(line));
      if (const AudioNode* node = audio->defaultSource(); node != nullptr) {
        card.addChild(volumeRow(deviceVolume(ctx, *node, false), scale));
      }
      if (page->moreInput) {
        addEffects(card, ctx, AudioEffectsProfileKind::Input, text("mic-effects"));
      }
    }

    // Each app that plays: its picture and name, where it plays, its own volume and mute.
    void addPrograms(Flex& content, const SettingsSoundContext& ctx) {
      const float scale = ctx.scale;
      SoundPageState* page = ctx.page;
      PipeWireService* audio = ctx.audio;
      const AudioState& state = audio->state();
      if (state.programOutputs.empty()) {
        return;
      }
      Flex& card = group::add(content, text("apps"), scale);
      const auto entries = desktopEntriesSnapshot();
      const std::vector<SinkChoice> sinks = sinkChoices(state);
      for (const auto& program : state.programOutputs) {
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
        const std::string name = !program.applicationName.empty() ? program.applicationName
            : !program.streamTitle.empty()                        ? program.streamTitle
                                                                   : program.description;
        const std::uint32_t id = program.id;
        auto block = ui::column({.align = FlexAlign::Stretch, .fillWidth = true});
        auto line = ui::row({.align = FlexAlign::Center,
                             .gap = Tokens::spaceP12 * scale,
                             .minHeight = metrics::kGroupRowHeight * scale,
                             .fillWidth = true});
        line->addChild(std::move(icon));
        auto about = ui::column({.align = FlexAlign::Start, .width = Tokens::componentSettingsAppNameWidth * scale});
        about->addChild(ui::button({
            .text = name,
            .glyph = "chevron-down",
            .fontSize = Style::fontSizeBody * scale,
            .glyphSize = Tokens::sizeSymbolInline * scale,
            .contentAlign = ButtonContentAlign::Start,
            .variant = ButtonVariant::Ghost,
            .tooltip = i18n::tr("settings.sound.play-on", "app", name),
            .minHeight = Tokens::sizeControlS * scale,
            .maxWidth = 200.0F * scale,
            .paddingV = 0.0F,
            .paddingH = 0.0F,
            .gap = Tokens::spaceP4 * scale,
            .onClick =
                [page, id, rebuild = ctx.rebuild] {
                  page->routing = page->routing == id ? 0 : id;
                  rebuild();
                },
            .configure = [](Button& button) { button.setGlyphTrailing(true); },
        }));
        if (program.routePinned) {
          const auto it = std::ranges::find(state.sinks, program.routeSinkId, &AudioNode::id);
          about->addChild(words(
              i18n::tr(
                  "settings.sound.on-device", "device",
                  it != state.sinks.end() ? audioDeviceLabel(*it) : text("device-missing")
              ),
              Tokens::typeFootnote.size * scale, ColorRole::Label2
          ));
        }
        line->addChild(std::move(about));
        Slider* slider = nullptr;
        auto volume = volumeRow(
            {.value = program.volume,
             .muted = program.muted,
             .name = name,
             .glyph = program.muted ? "volume-off" : "volume",
             .mute = [audio, id, muted = program.muted] { audio->setProgramOutputMuted(id, !muted); },
             .moved = [audio, id](double value) { audio->setProgramOutputVolume(id, static_cast<float>(value)); },
             .out = &slider,
             .action = nullptr,
             .muteLast = true},
            scale
        );
        volume->setFillWidth(false);
        volume->setFlexGrow(1.0F);
        line->addChild(std::move(volume));
        if (ctx.programSliders != nullptr) {
          ctx.programSliders->emplace_back(id, slider);
        }
        block->addChild(std::move(line));
        if (page->routing == id) {
          const auto choose = [&](std::string label, bool on, std::uint32_t sink) {
            block->addChild(pieces::listRow(
                {.glyph = {},
                 .label = std::move(label),
                 .detail = {},
                 .chosen = on,
                 .press =
                     [audio, page, id, sink, rebuild = ctx.rebuild] {
                       page->routing = 0;
                       audio->moveProgramOutput(id, sink);
                       rebuild();
                     }},
                scale
            ));
          };
          choose(text("follow-desktop"), !program.routePinned, 0);
          for (const SinkChoice& sink : sinks) {
            // Another card profile's port has no node to move a stream to.
            if (sink.node != nullptr && sink.available() && sink.port == nullptr) {
              choose(sink.label(), program.routePinned && program.routeSinkId == sink.node->id, sink.node->id);
            }
          }
        }
        card.addChild(std::move(block));
      }
      group::rule(card, scale);
    }

    // The values side by side; picking one sets `field` to it.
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
          .onChange = [change = ctx.changeSpeakers, values, field](std::size_t i) {
            if (i < values.size()) {
              change([&](SpeakerStatus& wanted) { wanted.*field = values[i]; });
            }
          },
      });
    }

    bool hasSpeakers(const SettingsSoundContext& ctx) {
      return ctx.audio != nullptr && ctx.speakerStatus != nullptr && ctx.speakerStatus->speakers
          && ctx.speakerPhase != SpeakerPhase::Unavailable;
    }

    std::string speakerSummary(const SpeakerStatus& s) {
      if (!s.enabled) {
        return text("off");
      }
      if (s.basic()) {
        return text("basic");
      }
      return text("style-" + s.profile) + " · " + text("tone-" + s.ieq);
    }

    // The laptop's own speakers, under their row once opened.
    void addSpeakers(Flex& card, const SettingsSoundContext& ctx) {
      const float scale = ctx.scale;
      const auto change = ctx.changeSpeakers;
      const SpeakerStatus s = *ctx.speakerStatus;
      const bool ready = ctx.speakerPhase != SpeakerPhase::Importing;
      const bool on = ready && s.enabled;

      card.addChild(group::row(
          text("enhance-speakers"),
          ui::toggle({
              .checked = s.enabled,
              .enabled = ready,
              .scale = scale,
              .onChange =
                  [change](bool checked) { change([&](SpeakerStatus& wanted) { wanted.enabled = checked; }); },
          }),
          scale
      ));
      if (!s.basic() && s.profiles.size() > 1) {
        card.addChild(group::row(text("style"), pick(s.profiles, &SpeakerStatus::profile, "style-", on, ctx, s), scale));
      }
      if (!s.basic() && s.ieqs.size() > 1) {
        card.addChild(group::row(text("tone"), pick(s.ieqs, &SpeakerStatus::ieq, "tone-", on, ctx, s), scale));
      }
      // Apply once it rests: each apply restarts the filter chain.
      const auto add = [&](std::string_view label, double max, double step, double SpeakerStatus::* field) {
        auto slider = pieces::amount(
            {.value = s.*field,
             .min = 0.0,
             .max = max,
             .step = step,
             .name = text(label),
             .low = nullptr,
             .high = nullptr,
             .moved = {},
             .commit =
                 [change, field](double value) { change([&](SpeakerStatus& wanted) { wanted.*field = value; }); },
             .enabled = on},
            scale
        );
        slider->setFillWidth(false);
        slider->setMinWidth(Tokens::componentSettingsControl * scale);
        card.addChild(group::row(text(label), std::move(slider), scale));
      };
      add("bass", 10.0, 1.0, &SpeakerStatus::bass);
      add("loudness", 12.0, 1.0, &SpeakerStatus::loudnessDb);
      if (!s.basic()) {
        add("width", 1.0, 0.1, &SpeakerStatus::width);
      }

      if (s.basic() && s.windows) {
        const bool importing = ctx.speakerPhase == SpeakerPhase::Importing;
        const bool failed = ctx.speakerPhase == SpeakerPhase::ImportFailed;
        card.addChild(group::row(
            importing    ? text("windows-reading")
                : failed ? ctx.speakerError
                         : text("windows-found"),
            importing ? std::unique_ptr<Node>(
                            ui::spinner({.spinnerSize = Tokens::sizeSymbolInline * scale, .spinning = true})
                        )
                      : group::button(
                            text(failed ? "try-again" : "use-tuning"), ButtonVariant::Default, scale, ctx.importSpeakers
                        ),
            scale
        ));
      }
      const bool applyFailed = ctx.speakerPhase == SpeakerPhase::ApplyFailed;
      auto note = words(
          applyFailed
              ? ctx.speakerError
              : (s.basic() ? text("basic-tuning") : i18n::tr("settings.sound.tuned-from-windows", "vendor", s.source))
                  + " · " + text("speaker-note"),
          Tokens::typeFootnote.size * scale, applyFailed ? ColorRole::DangerText : ColorRole::Label2, 3
      );
      card.addChild(std::move(note));
    }

    // Whether the search result being shown is one of these registry rows or place labels.
    bool searched(
        const SettingsSoundContext& ctx, const RowPieces& page, std::initializer_list<std::string_view> rows,
        std::initializer_list<std::string_view> labels
    ) {
      if (ctx.highlight.empty()) {
        return false;
      }
      for (const std::string_view key : rows) {
        if (const auto* entry = page.row(key); entry != nullptr && settingEntryKey(*entry) == ctx.highlight) {
          return true;
        }
      }
      const auto* place = settingsPlaceFromId(ctx.highlight);
      return place != nullptr && std::ranges::find(labels, place->label) != labels.end();
    }

    void addSpeakersAndAlerts(Flex& content, const SettingsSoundContext& ctx, const RowPieces& page) {
      const float scale = ctx.scale;
      SoundPageState* state = ctx.page;
      const auto* sounds = page.row("audio.enable_sounds");
      const bool speakers = hasSpeakers(ctx);
      if (sounds == nullptr && !speakers) {
        return;
      }
      if (searched(ctx, page, {}, {"settings.sound.enhance-speakers", "settings.sound.style"})) {
        state->speakers = true;
      }
      if (searched(
              ctx, page,
              {"audio.enable_sounds", "audio.enable_notification_sounds", "audio.enable_volume_sounds",
               "audio.enable_screenshot_sounds", "audio.sound_volume"},
              {}
          )) {
        state->desktop = true;
      }
      Flex& card = group::add(content, text("speakers-and-alerts"), scale);
      if (speakers) {
        card.addChild(group::link(
            text("speakers"), speakerSummary(*ctx.speakerStatus), scale,
            [state, rebuild = ctx.rebuild] {
              state->speakers = !state->speakers;
              rebuild();
            },
            "device-speaker"
        ));
        if (state->speakers) {
          addSpeakers(card, ctx);
        }
      }
      if (sounds != nullptr) {
        const auto* value = std::get_if<ToggleSetting>(&sounds->control);
        card.addChild(group::link(
            text("effects"), value == nullptr ? std::string{} : text(value->checked ? "on" : "off"), scale,
            [state, rebuild = ctx.rebuild] {
              state->desktop = !state->desktop;
              rebuild();
            },
            "bell"
        ));
        if (state->desktop) {
          addSwitch(card, page, "audio.enable_sounds", text("effects-play"), scale);
          if (const auto* loud = page.row("audio.sound_volume"); loud != nullptr) {
            auto slider = pieces::amount(page.slider(*loud, text("effects-volume")), scale);
            slider->setFillWidth(false);
            slider->setMinWidth(Tokens::componentSettingsControl * scale);
            page.add(card, group::row(text("effects-volume"), std::move(slider), scale), {loud});
          }
          addSwitch(card, page, "audio.enable_notification_sounds", text("effects-alerts"), scale);
          addSwitch(card, page, "audio.enable_volume_sounds", text("effects-volume-keys"), scale);
          addSwitch(card, page, "audio.enable_screenshot_sounds", text("effects-screenshots"), scale);
        }
      }
      group::rule(card, scale);
    }

  } // namespace

  void addSettingsSound(Flex& content, const SettingsSoundContext& ctx) {
    const float scale = ctx.scale;
    const RowPieces page(*ctx.factory, ctx.rows);
    if (searched(ctx, page, {"audio.auto_switch_hdmi", "audio.enable_overdrive"}, {})) {
      ctx.page->moreOutput = true;
    }
    if (ctx.audio == nullptr) {
      group::feature(
          content, {.glyph = "volume-off", .on = false, .title = text("unavailable"), .status = text("unavailable-body")},
          scale
      );
    } else {
      addOutput(content, ctx, page);
      addInput(content, ctx);
      addPrograms(content, ctx);
    }
    addSpeakersAndAlerts(content, ctx, page);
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
      out += std::format("{}{}:{},", node.id, node.muted ? "m" : "", node.available);
    }
    out += otherProfileSignature(state);
    out += '|';
    for (const auto& node : state.programOutputs) {
      out += std::format("{}{}:{}:{},", node.id, node.muted ? "m" : "", node.routePinned, node.routeSinkId);
    }
    return out;
  }

} // namespace settings
