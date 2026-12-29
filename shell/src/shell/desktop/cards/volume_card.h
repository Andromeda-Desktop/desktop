#pragma once

#include "shell/desktop/cards/widget_card.h"

#include <memory>
#include <string>

class Box;
class ConfigService;
class Glyph;
class Label;
class PipeWireService;
struct AudioNode;

namespace desktop_cards {

  struct VolumeCardData {
    // Nothing plays or records sound; the rest is empty then.
    CardNotice notice;
    std::string device;
    std::string percent;
    std::string glyph;
    float level = 0.0F;
    bool muted = false;

    bool operator==(const VolumeCardData&) const = default;
  };

  // The volume of the speakers or the microphone. A click mutes, the wheel and the medium card's buttons change it.
  class VolumeCard final : public WidgetCard {
  public:
    struct Options {
      bool input = false;
      bool showDevice = true;
      float step = 0.05F;
    };

    VolumeCard(
        desktop_widgets::WidgetSize size, PipeWireService& audio, const ConfigService* config, Options options
    );

  protected:
    void build(Node& content) override;
    bool sync() override;
    void present(Renderer& renderer) override;

  private:
    [[nodiscard]] const AudioNode* node() const;
    void mute();
    void change(float by);

    PipeWireService& m_audio;
    const ConfigService* m_config;
    Options m_options;
    VolumeCardData m_card;
    bool m_synced = false;

    Node* m_content = nullptr;
    Glyph* m_symbol = nullptr;
    Label* m_device = nullptr;
    Label* m_percent = nullptr;
    Label* m_muted = nullptr;
    Box* m_track = nullptr;
    Box* m_fill = nullptr;
    std::unique_ptr<Button> m_down;
    std::unique_ptr<Button> m_up;
    Glyph* m_minus = nullptr;
    Glyph* m_plus = nullptr;
  };

} // namespace desktop_cards
