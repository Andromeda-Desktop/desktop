#pragma once

#include "shell/desktop/cards/music_card_model.h"
#include "shell/desktop/cards/widget_card.h"

#include <memory>
#include <string>
#include <unordered_set>

class Box;
class CompositorPlatform;
class HttpClient;
class Image;
class MprisService;

namespace desktop_cards {

  class MusicCard final : public WidgetCard {
  public:
    struct Services {
      MprisService& mpris;
      CompositorPlatform* platform = nullptr;
      HttpClient* http = nullptr;
    };

    MusicCard(desktop_widgets::WidgetSize size, const Services& services, bool hideWhenNoMedia);

  private:
    struct Control {
      std::unique_ptr<Button> button;
      Image* symbol = nullptr;
      std::optional<MediaGlyph> glyph;
      float scale = 0.0F;
    };

    void build(Node& content) override;
    bool sync() override;
    void present(Renderer& renderer) override;
    [[nodiscard]] std::optional<std::chrono::milliseconds> nextChange() const override;

    void updateArt(const MprisPlayerInfo& player);
    void updateGround();
    // Takes the layout with or without a next track; the text moves to it as the ground painted for it goes up.
    void settleQueue();
    void groundShown(bool fading) override;
    void moveQueue(bool animated);
    // How far the large card's text and controls stand below their place above the next row, in units.
    [[nodiscard]] float shift() const noexcept;
    void presentQueue(Renderer& renderer);
    void showSymbol(Renderer& renderer, Control& control, MediaGlyph glyph, float units, bool onWhite);
    void presentControls(Renderer& renderer);
    void presentProgress(Renderer& renderer);
    void openPlayer();
    void playOrPause();

    Services m_services;
    bool m_hideWhenNoMedia = false;
    MusicCardData m_card;
    bool m_synced = false;
    std::string m_busName;
    std::string m_artUrl;
    std::string m_artPath;
    std::unordered_set<std::string> m_pendingArt;
    // What the painted ground was last asked for.
    std::string m_groundKey;
    // 1 with the next row, 0 without it, between while it changes.
    float m_queue = 0.0F;
    bool m_queued = false;
    bool m_queueKnown = false;
    std::uint32_t m_queueFade = 0;
    // The next row's words, kept while it fades out.
    std::string m_nextTitle;
    std::string m_nextArtist;
    Box* m_rule = nullptr;
    Label* m_nextLead = nullptr;
    Label* m_nextName = nullptr;
    Label* m_nextBy = nullptr;

    Label* m_title = nullptr;
    Label* m_line = nullptr;
    Label* m_elapsed = nullptr;
    Label* m_length = nullptr;
    Label* m_replayText = nullptr;
    Box* m_track = nullptr;
    Box* m_played = nullptr;
    Box* m_knob = nullptr;
    Control m_previous;
    Control m_play;
    Control m_next;
    std::unique_ptr<Button> m_replay;
    std::shared_ptr<void> m_artAlive = std::make_shared<int>(0);
  };

} // namespace desktop_cards
