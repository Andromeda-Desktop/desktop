#include "shell/desktop/cards/world_clock_card.h"

#include "config/config_service.h"
#include "config/locale_settings.h"
#include "i18n/i18n.h"
#include "shell/desktop/cards/card_color.h"
#include "shell/desktop/cards/card_samples.h"
#include "shell/panel/panel_manager.h"
#include "time/time_format.h"
#include "ui/controls/label.h"

#include <utility>

namespace desktop_cards {

  using desktop_widgets::WidgetSize;

  WorldClockCard::WorldClockCard(
      WidgetSize size, std::array<std::string, kFaces> zones, const ConfigService* config
  )
      : WidgetCard(size), m_zones(std::move(zones)), m_config(config) {}

  void WorldClockCard::build(Node& content) {
    setGlassInks({{.ink = white(kInkSecondary)}});
    for (std::size_t i = 0; i < kFaces; ++i) {
      m_names[i] = addText(content);
      m_lines[i] = addText(content);
    }
  }

  bool WorldClockCard::sync() {
    const std::string format = m_config != nullptr ? localeSettings(m_config->config()).timeFormat : std::string{};
    const bool hour24 = format.empty() || formatIs24Hour(format);
    const auto now = sampled() ? sample::now() : std::chrono::system_clock::now();
    std::vector<WorldClockFace> faces;
    const std::size_t count = size() == WidgetSize::Medium ? kFaces : 1;
    for (std::size_t i = 0; i < count; ++i) {
      faces.push_back(worldClockFace(m_zones[i], now, hour24));
    }
    if (faces == m_faces) {
      return false;
    }
    m_faces = std::move(faces);
    std::string spoken;
    for (const WorldClockFace& face : m_faces) {
      spoken += (spoken.empty() ? "" : ", ") + face.name + " " + face.time;
    }
    setCardAction(spoken, [] {
      if (PanelManager* panels = PanelManager::current(); panels != nullptr) {
        panels->openPanel("calendar", PanelOpenRequest{});
      }
    });
    setGround([faces = m_faces, size = size()](float pixelsPerUnit) { return paintDials(faces, size, pixelsPerUnit); });
    return true;
  }

  std::optional<std::chrono::milliseconds> WorldClockCard::nextChange() const {
    const auto since = std::chrono::system_clock::now().time_since_epoch() % std::chrono::minutes{1};
    return std::chrono::ceil<std::chrono::milliseconds>(std::chrono::minutes{1} - since);
  }

  void WorldClockCard::present(Renderer& renderer) {
    const bool small = m_faces.size() == 1;
    for (std::size_t i = 0; i < kFaces; ++i) {
      const bool used = i < m_faces.size();
      const float x = dialPlace(i, m_faces.size()).x;
      const float room = small ? 136.0F : 100.0F;
      textCentred(
          *m_names[i], renderer, small ? CardText::Footnote : CardText::Body, used ? m_faces[i].name : "", x,
          small ? 126.0F : 104.0F, room
      );
      // The small card's dial takes the room of the second line.
      textCentred(
          *m_lines[i], renderer, CardText::Footnote, used && !small ? m_faces[i].line : "", x, 124.0F, room,
          kInkSecondary
      );
    }
  }

} // namespace desktop_cards
