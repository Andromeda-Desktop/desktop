#include "shell/desktop/cards/volume_card.h"

#include "config/config_service.h"
#include "i18n/i18n.h"
#include "pipewire/audio_glyphs.h"
#include "pipewire/audio_settings.h"
#include "pipewire/pipewire_service.h"
#include "shell/desktop/cards/card_color.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/glyph.h"
#include "ui/controls/label.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <utility>

namespace desktop_cards {

  namespace {

    using desktop_widgets::WidgetSize;

    constexpr float kTrackInk = 0.26F;
    constexpr float kButton = 40.0F;
    constexpr float kButtonFill = 0.16F;

    Box* addBox(Node& parent) {
      auto* box = static_cast<Box*>(parent.addChild(ui::box({})));
      box->setHitTestVisible(false);
      return box;
    }

    Glyph* addGlyph(Node& parent, const char* name = nullptr) {
      auto* glyph = static_cast<Glyph*>(parent.addChild(std::make_unique<Glyph>()));
      glyph->setHitTestVisible(false);
      if (name != nullptr) {
        glyph->setGlyph(name);
      }
      return glyph;
    }

  } // namespace

  VolumeCard::VolumeCard(WidgetSize size, PipeWireService& audio, const ConfigService* config, Options options)
      : WidgetCard(size), m_audio(audio), m_config(config), m_options(options) {}

  void VolumeCard::build(Node& content) {
    setGlassInks({{.ink = white(kInkDimmed)}});
    m_content = content.addChild(ui::node({}));
    m_symbol = addGlyph(*m_content);
    m_device = addText(*m_content);
    m_percent = addText(*m_content);
    m_muted = addText(*m_content);
    m_track = addBox(*m_content);
    m_fill = addBox(*m_content);
    if (size() == WidgetSize::Medium) {
      m_down = makeButton(content, [this] { change(-m_options.step); });
      m_minus = addGlyph(*m_down->node(), "minus");
      m_up = makeButton(content, [this] { change(m_options.step); });
      m_plus = addGlyph(*m_up->node(), "plus");
    }
  }

  const AudioNode* VolumeCard::node() const {
    return m_options.input ? m_audio.defaultSource() : m_audio.defaultSink();
  }

  void VolumeCard::mute() {
    if (const AudioNode* shown = node(); shown != nullptr) {
      if (m_options.input) {
        m_audio.setSourceMuted(shown->id, !shown->muted);
      } else {
        m_audio.setSinkMuted(shown->id, !shown->muted);
      }
    }
  }

  void VolumeCard::change(float by) {
    const AudioNode* shown = node();
    if (shown == nullptr) {
      return;
    }
    const float most = m_config != nullptr ? maxAudioVolume(audioSettings(m_config->config())) : 1.0F;
    const float volume = std::clamp(shown->volume + by, 0.0F, most);
    if (m_options.input) {
      m_audio.setSourceVolume(shown->id, volume);
    } else {
      m_audio.setSinkVolume(shown->id, volume);
    }
  }

  bool VolumeCard::sync() {
    VolumeCardData card;
    const auto show = [&](std::string device, float volume, bool muted) {
      card.device = std::move(device);
      card.percent = std::format("{}%", static_cast<int>(std::round(std::max(0.0F, volume) * 100.0F)));
      card.glyph = audioVolumeGlyph(volume, muted, m_options.input);
      card.level = std::clamp(volume, 0.0F, 1.0F);
      card.muted = muted;
    };
    const std::string kind =
        i18n::tr(m_options.input ? "desktop-widgets.volume.mic" : "desktop-widgets.volume.volume");
    if (sampled()) {
      show(kind, 0.6F, false);
    } else if (const AudioNode* shown = node(); shown != nullptr) {
      show(m_options.showDevice ? audioDeviceLabel(*shown) : kind, shown->volume, shown->muted);
    } else {
      card.notice = {
          .symbol = m_options.input ? "microphone-off" : "volume-off",
          .title = i18n::tr(
              m_options.input ? "desktop-widgets.cards.volume.no-input" : "desktop-widgets.cards.volume.no-output"
          ),
          .line = i18n::tr("desktop-widgets.cards.volume.none-line"),
      };
    }
    if (m_synced && card == m_card) {
      return false;
    }
    m_synced = true;
    m_card = std::move(card);
    return true;
  }

  void VolumeCard::present(Renderer& renderer) {
    showNotice(renderer, m_card.notice, {});
    const bool here = m_card.notice.title.empty();
    m_content->setVisible(here);
    if (m_down != nullptr) {
      m_down->setVisible(here);
      m_up->setVisible(here);
    }
    if (!here) {
      setCardAction(m_card.notice.title, {});
      return;
    }
    setCardAction(
        i18n::tr(m_card.muted ? "desktop-widgets.cards.volume.unmute" : "desktop-widgets.cards.volume.mute"),
        [this] { mute(); }, [this](float steps) { change(-steps * m_options.step); }
    );

    const bool small = size() != WidgetSize::Medium;
    const float left = small ? 16.0F : 20.0F;
    const float right = small ? 144.0F : 316.0F;
    m_symbol->setGlyph(m_card.glyph);
    m_symbol->setGlyphSize(px(16.0F));
    m_symbol->setColor(white(kInk));
    m_symbol->measure(renderer);
    m_symbol->setPosition(std::round(px(left)), std::round(px(16.0F)));
    text(*m_device, renderer, CardText::Footnote, m_card.device, left + 24.0F, 16.0F, right - left - 24.0F, kInkSecondary);
    const float ink = m_card.muted ? kInkDimmed : kInk;
    text(*m_percent, renderer, CardText::Hero, m_card.percent, left - 2.0F, 40.0F, 150.0F, ink);
    text(
        *m_muted, renderer, CardText::Footnote,
        m_card.muted ? i18n::tr("desktop-widgets.volume.muted") : std::string{}, left, 96.0F, 128.0F, kInkSecondary
    );

    const float height = 6.0F;
    m_track->setPosition(std::round(px(left)), std::round(px(126.0F)));
    m_track->setSize(px(right - left), px(height));
    m_track->setRadius(px(height * 0.5F));
    m_track->setFill(white(kTrackInk));
    m_fill->setVisible(m_card.level > 0.0F);
    m_fill->setPosition(std::round(px(left)), std::round(px(126.0F)));
    m_fill->setSize(px(std::max(height, (right - left) * m_card.level)), px(height));
    m_fill->setRadius(px(height * 0.5F));
    m_fill->setFill(white(ink));

    if (small) {
      return;
    }
    const auto place = [&](Button& button, Glyph& glyph, float x, const char* nameKey) {
      button.place(px(1.0F), x, 56.0F, kButton, kButton, kButton * 0.5F);
      button.setFill(kButtonFill);
      button.setName(i18n::tr(nameKey));
      glyph.setGlyphSize(px(20.0F));
      glyph.setColor(white(kInk));
      glyph.measure(renderer);
      glyph.setPosition(
          std::round((px(kButton) - glyph.width()) * 0.5F), std::round((px(kButton) - glyph.height()) * 0.5F)
      );
    };
    place(*m_down, *m_minus, right - 2.0F * kButton - 8.0F, "desktop-widgets.cards.volume.quieter");
    place(*m_up, *m_plus, right - kButton, "desktop-widgets.cards.volume.louder");
  }

} // namespace desktop_cards
