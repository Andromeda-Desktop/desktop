#include "shell/desktop/cards/music_card.h"

#include "dbus/mpris/mpris_art.h"
#include "dbus/mpris/mpris_service.h"
#include "i18n/i18n.h"
#include "render/animation/animation_manager.h"
#include "shell/desktop/cards/card_samples.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "render/scene/node.h"
#include "system/app_open.h"
#include "system/media_player_open.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <format>

namespace desktop_cards {

  namespace {

    using desktop_widgets::WidgetSize;

    constexpr const char* kOwnPlayer = "dev.andromeda.Player";
    // The progress line and its knob, in mockup units.
    constexpr float kBarThickness = 2.0F;
    constexpr float kKnobRadius = 3.5F;
    // What the large card's next row takes from the text and controls above it.
    constexpr float kQueueRoom = 36.0F;

    // What played last, for every music card while the shell runs.
    struct LastTrack {
      std::string title;
      std::string busName;
      std::string desktopEntry;
    };

    LastTrack& lastTrack() {
      static LastTrack last;
      return last;
    }

    Color white(float alpha) { return Color{1.0F, 1.0F, 1.0F, alpha}; }

  } // namespace

  MusicCard::MusicCard(WidgetSize size, const Services& services, bool hideWhenNoMedia)
      : WidgetCard(size), m_services(services), m_hideWhenNoMedia(hideWhenNoMedia) {}

  void MusicCard::build(Node& content) {
    m_title = addText(content);
    m_line = addText(content);
    if (size() != WidgetSize::Small) {
      m_elapsed = addText(content);
      m_length = addText(content);
      m_track = static_cast<Box*>(content.addChild(ui::box({})));
      m_played = static_cast<Box*>(content.addChild(ui::box({})));
      m_knob = static_cast<Box*>(content.addChild(ui::box({})));
    }
    if (size() == WidgetSize::Large) {
      m_rule = static_cast<Box*>(content.addChild(ui::box({})));
      m_nextLead = addText(content);
      m_nextName = addText(content);
      m_nextBy = addText(content);
    }
    const auto control = [&](Control& slot, std::function<void()> onClick) {
      slot.button = makeButton(content, std::move(onClick), LockedPress::Works);
      slot.symbol = static_cast<Image*>(slot.button->node()->addChild(std::make_unique<Image>()));
      slot.symbol->setFit(ImageFit::Stretch);
    };
    // The order the keys walk them in is the order they stand in.
    const bool small = size() == WidgetSize::Small;
    if (!small) {
      control(m_previous, [this] { (void)m_services.mpris.previous(m_busName); });
    }
    control(m_play, [this] { playOrPause(); });
    if (!small) {
      control(m_next, [this] { (void)m_services.mpris.next(m_busName); });
      m_replay = makeButton(content, [this] { playOrPause(); }, LockedPress::Works);
      m_replayText = addText(*m_replay->node());
    }
  }

  void MusicCard::updateArt(const MprisPlayerInfo& player) {
    const std::string url = mpris::effectiveArtUrl(player);
    if (url != m_artUrl) {
      m_artUrl = url;
      m_artPath = url.empty()
          ? std::string{}
          : mpris::resolveArtworkSource(
                m_services.http, m_pendingArt, url, [this] { requestUpdate(); }, m_artAlive
            );
    } else if (m_artPath.empty() && !url.empty()) {
      m_artPath = mpris::cachedArtworkPath(url);
    }
  }

  bool MusicCard::sync() {
    const std::optional<MprisPlayerInfo> player =
        sampled() ? std::optional(sample::player()) : m_services.mpris.activePlayer();
    if (sampled()) {
      MusicCardData card = musicCard({.player = &*player, .lastTitle = {}, .artPath = {}, .next = {}}, size());
      const bool changed = !m_synced || card != m_card;
      m_synced = true;
      m_card = std::move(card);
      return changed;
    }
    if (player.has_value()) {
      m_busName = player->busName;
      if (const std::string title = musicTrackTitle(*player); !title.empty()) {
        lastTrack() = {title, player->busName, player->desktopEntry};
      }
      updateArt(*player);
    } else {
      m_busName.clear();
      m_artUrl.clear();
      m_artPath.clear();
    }
    MusicCardData card = musicCard(
        {.player = player.has_value() ? &*player : nullptr,
         .lastTitle = lastTrack().title,
         .artPath = m_artPath,
         .next = player.has_value() ? m_services.mpris.nextTrack(player->busName) : std::nullopt},
        size()
    );
    if (m_synced && card == m_card) {
      return false;
    }
    m_synced = true;
    m_card = std::move(card);
    return true;
  }

  std::optional<std::chrono::milliseconds> MusicCard::nextChange() const {
    const std::optional<MprisPlayerInfo> player = m_services.mpris.activePlayer();
    return musicNextStep(
        {.player = player.has_value() ? &*player : nullptr, .lastTitle = {}, .artPath = {}, .next = {}}, size()
    );
  }

  void MusicCard::openPlayer() {
    if (onLock()) {
      return;
    }
    const std::string bus = !m_busName.empty() ? m_busName : lastTrack().busName;
    std::string entry = lastTrack().desktopEntry;
    if (const auto it = m_services.mpris.players().find(bus); it != m_services.mpris.players().end()) {
      entry = it->second.desktopEntry;
    }
    if (bus.empty()) {
      (void)app_open::launch(kOwnPlayer);
      return;
    }
    media_player_open::openPlayer(
        m_services.mpris, m_services.platform, bus, entry, media_player_open::Launch::Allowed
    );
  }

  void MusicCard::playOrPause() {
    if (m_card.state != MusicState::Quiet) {
      (void)m_services.mpris.playPause(m_busName);
      return;
    }
    // A stopped player resumes; one that has quit is opened again.
    if (m_busName.empty() || !m_services.mpris.play(m_busName)) {
      openPlayer();
    }
  }

  void MusicCard::updateGround() {
    if (m_card.state == MusicState::NoPlayer) {
      if (!m_groundKey.empty()) {
        m_groundKey.clear();
        setGround({});
      }
      return;
    }
    // The track is part of the key: a player may write every cover to one file.
    std::string key = std::format(
        "{}\n{}\n{}\n{}", radiusScale(), m_queued, m_card.artPath, m_card.artPath.empty() ? "" : m_card.title
    );
    if (key == m_groundKey) {
      return;
    }
    m_groundKey = std::move(key);
    setGround([paint = MusicPaint{.artPath = m_card.artPath, .radiusScale = radiusScale(), .queued = m_queued},
               size = size()](float pixelsPerUnit) { return paintMusic(paint, size, pixelsPerUnit); });
  }

  void MusicCard::settleQueue() {
    m_queued = !m_card.nextTitle.empty();
    if (m_queued) {
      m_nextTitle = m_card.nextTitle;
      m_nextArtist = m_card.nextArtist;
    }
    // A card that showed no track has nothing to move from: it takes its layout at once.
    if (!m_queueKnown) {
      moveQueue(false);
    }
    m_queueKnown = m_card.state != MusicState::NoPlayer;
  }

  void MusicCard::groundShown(bool fading) { moveQueue(fading); }

  void MusicCard::moveQueue(bool animated) {
    const float target = m_queued ? 1.0F : 0.0F;
    if (m_queueFade != 0 && m_animations != nullptr) {
      m_animations->cancel(m_queueFade);
      m_queueFade = 0;
    }
    if (m_queue == target) {
      return;
    }
    if (!animated || m_animations == nullptr) {
      m_queue = target;
      if (!isLayingOut()) {
        requestLayout();
      }
      return;
    }
    m_queueFade = m_animations->animateSpring(
        m_queue, target, Style::spring(Tokens::springFade),
        [this](float value) {
          m_queue = std::clamp(value, 0.0F, 1.0F);
          requestLayout();
        },
        [this] { m_queueFade = 0; }, this
    );
  }

  float MusicCard::shift() const noexcept {
    return size() == WidgetSize::Large ? kQueueRoom * (1.0F - m_queue) : 0.0F;
  }

  void MusicCard::presentQueue(Renderer& renderer) {
    if (size() != WidgetSize::Large) {
      return;
    }
    const bool shown = m_queue > 0.0F && m_card.state != MusicState::NoPlayer;
    const float rule = 288.0F + shift();
    const float row = 300.0F + shift();
    m_rule->setVisible(shown);
    m_rule->setPosition(px(Tokens::spaceP20), px(rule));
    m_rule->setSize(px(cardUnits(size()).width - Tokens::spaceP20 * 2.0F), px(1.0F));
    m_rule->setFill(white(0.18F * m_queue));

    // The mockup's fainter inks do not hold on a light cover.
    const float ink = kInkArtist * m_queue;
    text(
        *m_nextBy, renderer, CardText::Footnote, shown ? std::string_view(m_nextArtist) : std::string_view(), 196.0F,
        row, 120.0F, ink
    );
    float room = 296.0F;
    if (m_nextBy->visible()) {
      m_nextBy->setPosition(std::round(px(316.0F) - m_nextBy->width()), m_nextBy->y());
      room -= m_nextBy->width() / px(1.0F) + 12.0F;
    }
    const std::string lead = i18n::tr("desktop-widgets.cards.music.next-track");
    text(*m_nextLead, renderer, CardText::Body, shown ? std::string_view(lead) : std::string_view(), 20.0F, row, 80.0F, ink);
    const float after = m_nextLead->visible() ? m_nextLead->width() / px(1.0F) + 7.0F : 0.0F;
    text(
        *m_nextName, renderer, CardText::Body, shown ? std::string_view(m_nextTitle) : std::string_view(), 20.0F + after,
        row, room - after, m_queue
    );
  }

  void MusicCard::showSymbol(Renderer& renderer, Control& control, MediaGlyph glyph, float units, bool onWhite) {
    const float pixelsPerUnit = px(1.0F) * renderer.renderScale();
    if (control.glyph != glyph || control.scale != pixelsPerUnit) {
      const Raster raster = paintMediaGlyph(glyph, units, pixelsPerUnit, onWhite);
      control.symbol->setSize(px(units), px(units));
      control.symbol->setSourceRaw(
          renderer, raster.rgba.data(), raster.rgba.size(), raster.width, raster.height, raster.width * 4,
          PixmapFormat::RGBA
      );
      control.glyph = glyph;
      control.scale = pixelsPerUnit;
    }
    control.symbol->setSize(px(units), px(units));
    control.symbol->setPosition(std::round(px((32.0F - units) * 0.5F)), std::round(px((32.0F - units) * 0.5F)));
  }

  void MusicCard::presentControls(Renderer& renderer) {
    const bool small = size() == WidgetSize::Small;
    const bool large = size() == WidgetSize::Large;
    const bool quiet = m_card.state == MusicState::Quiet;
    const bool track = m_card.state == MusicState::Playing || m_card.state == MusicState::Paused;
    const bool playing = m_card.state == MusicState::Playing;
    const MediaGlyph playGlyph = playing ? MediaGlyph::Pause : MediaGlyph::Play;
    const std::string playName = i18n::tr(
        quiet ? "desktop-widgets.cards.music.play-again"
              : (playing ? "desktop-widgets.cards.music.pause" : "desktop-widgets.cards.music.play")
    );
    const float unit = px(1.0F);

    m_play.button->setName(playName);
    if (small) {
      m_play.button->setVisible(track || quiet);
      if (track || quiet) {
        m_play.button->place(unit, 112.0F, 112.0F, 32.0F, 32.0F, 16.0F);
        m_play.button->setFill(0.92F);
        m_play.button->setEnabled(m_card.playEnabled);
        showSymbol(renderer, m_play, playGlyph, 16.0F, true);
      }
      return;
    }

    const float top = large ? 208.0F + shift() : 108.0F;
    const auto place = [&](Control& control, float x, MediaGlyph glyph, float units, bool enabled) {
      control.button->setVisible(track);
      if (!track) {
        return;
      }
      control.button->place(unit, x, top, 32.0F, 32.0F, 16.0F);
      control.button->setEnabled(enabled);
      showSymbol(renderer, control, glyph, units, false);
    };
    place(m_previous, large ? 188.0F : 204.0F, MediaGlyph::Previous, 24.0F, m_card.previousEnabled);
    place(m_play, large ? 240.0F : 248.0F, playGlyph, 32.0F, m_card.playEnabled);
    place(m_next, 292.0F, MediaGlyph::Next, 24.0F, m_card.nextEnabled);
    m_previous.button->setName(i18n::tr("desktop-widgets.cards.music.previous"));
    m_next.button->setName(i18n::tr("desktop-widgets.cards.music.next"));

    m_replay->setVisible(quiet);
    if (quiet) {
      m_replay->place(unit, large ? 212.0F : 208.0F, top, 104.0F, 32.0F, 16.0F);
      m_replay->setFill(0.18F);
      m_replay->setName(m_card.replay);
      textCentred(*m_replayText, renderer, CardText::Button, m_card.replay, 52.0F, 8.0F, 96.0F);
    }
  }

  void MusicCard::presentProgress(Renderer& renderer) {
    if (size() == WidgetSize::Small) {
      return;
    }
    const bool large = size() == WidgetSize::Large;
    const bool shown = m_card.progressShown;
    const float left = large ? 20.0F : 212.0F;
    const float x = left + 1.0F;
    const float width = large ? 294.0F : 102.0F;
    const float centre = large ? 256.0F + shift() : 76.0F;
    const float played = width * m_card.progress;

    const auto bar = [&](Box& box, bool visible, float from, float length, float alpha) {
      box.setVisible(visible);
      box.setPosition(px(from), px(centre - kBarThickness * 0.5F));
      box.setSize(px(length), px(kBarThickness));
      box.setRadius(px(kBarThickness * 0.5F));
      box.setFill(white(alpha));
    };
    bar(*m_track, shown, x, width, 0.30F);
    bar(*m_played, shown && played > 0.0F, x, played, kInk);
    m_knob->setVisible(shown && m_card.seekable);
    m_knob->setPosition(px(x + played - kKnobRadius), px(centre - kKnobRadius));
    m_knob->setSize(px(kKnobRadius * 2.0F), px(kKnobRadius * 2.0F));
    m_knob->setRadius(px(kKnobRadius));
    m_knob->setFill(white(kInk));

    const float times = large ? 264.0F + shift() : 82.0F;
    text(*m_elapsed, renderer, CardText::Caption, m_card.elapsed, left, times, 60.0F, kInkArtist);
    textRight(*m_length, renderer, CardText::Caption, m_card.length, 316.0F, times, 60.0F, kInkArtist);
  }

  void MusicCard::present(Renderer& renderer) {
    const bool none = m_card.state == MusicState::NoPlayer;
    const bool quiet = m_card.state == MusicState::Quiet;
    setCardVisible(!(m_hideWhenNoMedia && (none || quiet)));
    settleQueue();
    updateGround();

    showNotice(renderer, m_card.notice, [this] { openPlayer(); });
    setCardAction(i18n::tr("desktop-widgets.cards.music.open-player"), [this] { openPlayer(); });

    switch (size()) {
    case WidgetSize::Mini:
    case WidgetSize::Small:
      text(*m_title, renderer, CardText::Track, m_card.title, 16.0F, 108.0F, 92.0F);
      text(*m_line, renderer, CardText::Footnote, m_card.line, 16.0F, 128.0F, 92.0F, 0.9F);
      break;
    case WidgetSize::Medium:
      text(
          *m_title, renderer, quiet ? CardText::Title : CardText::TrackMedium, m_card.title, 212.0F,
          quiet ? 28.0F : 16.0F, 110.0F
      );
      text(
          *m_line, renderer, CardText::Footnote, m_card.line, 212.0F, quiet ? 52.0F : 40.0F, 110.0F,
          quiet ? kInkSecondary : kInkArtist
      );
      break;
    case WidgetSize::Large:
      text(
          *m_title, renderer, quiet ? CardText::Title : CardText::TrackLarge, m_card.title, 20.0F, 204.0F + shift(),
          164.0F
      );
      text(*m_line, renderer, CardText::Footnote, m_card.line, 20.0F, 228.0F + shift(), 164.0F, 0.86F);
      break;
    }
    presentControls(renderer);
    presentProgress(renderer);
    presentQueue(renderer);
  }

} // namespace desktop_cards
