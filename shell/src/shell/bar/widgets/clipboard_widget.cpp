#include "shell/bar/widgets/clipboard_widget.h"

#include "clipboard/clipboard_service.h"
#include "i18n/i18n.h"
#include "render/scene/input_area.h"
#include "shell/live_activity.h"
#include "tokens/bar.h"
#include "ui/builders.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <utility>

namespace {
  constexpr auto kTick = std::chrono::milliseconds(1500);
  // A copy older than this was read back from disk or is a repeat: no check for it.
  constexpr auto kFresh = std::chrono::seconds(3);
  constexpr std::size_t kPreviewBytes = 80;
  constexpr const char* kTickGlyph = "clipboard-check";

  // The first line that says something, cut at a character.
  std::string firstLine(const std::string& text) {
    const std::size_t from = text.find_first_not_of(" \t\r\n");
    if (from == std::string::npos) {
      return {};
    }
    std::string line = text.substr(from, text.find_first_of("\r\n", from) - from);
    if (line.size() > kPreviewBytes) {
      std::size_t cut = kPreviewBytes;
      while (cut > 0 && (static_cast<unsigned char>(line[cut]) & 0xC0U) == 0x80U) {
        --cut;
      }
      line = line.substr(0, cut) + "…";
    }
    return line;
  }
} // namespace

ClipboardWidget::ClipboardWidget(const ClipboardService* clipboard, const LiveActivities* activities, Options options)
    : m_clipboard(clipboard), m_activities(activities), m_serial(clipboard != nullptr ? clipboard->changeSerial() : 0), m_barGlyphId(std::move(options.glyph)),
      m_customImage(widget_custom_image::fromConfig(options.customImage, options.customImageColorize)) {}

void ClipboardWidget::create() {
  auto area = ui::inputArea({});
  m_area = area.get();

  if (m_customImage.enabled()) {
    area->addChild(ui::image({.out = &m_image, .fit = ImageFit::Contain}));
  } else {
    area->addChild(
        ui::glyph({
            .out = &m_glyph,
            .glyph = m_barGlyphId,
            .glyphSize = Tokens::componentBarIcon * m_contentScale,
            .color = widgetIconColorOr(colorSpecFromRole(ColorRole::Label1)),
        })
    );
  }

  setRoot(std::move(area));
  syncTooltip();
}

void ClipboardWidget::doUpdate(Renderer& renderer) {
  if (m_activities != nullptr && m_activities->watched() != m_watched) {
    syncTooltip();
  }
  if (m_clipboard == nullptr || m_clipboard->changeSerial() == m_serial) {
    return;
  }
  m_serial = m_clipboard->changeSerial();
  syncTooltip();
  const auto& history = m_clipboard->history();
  if (m_glyph == nullptr || history.empty()) {
    return;
  }
  const bool fresh = std::ranges::any_of(history, [](const ClipboardEntry& entry) {
    return std::chrono::system_clock::now() - entry.capturedAt < kFresh;
  });
  if (!fresh) {
    return;
  }
  // The check takes the symbol's own box, so nothing beside it moves.
  m_ticked = true;
  m_glyph->setGlyph(kTickGlyph);
  m_glyph->measure(renderer);
  requestRedraw();
  m_tick.start(kTick, [this] {
    m_ticked = false;
    if (m_glyph != nullptr) {
      m_glyph->setGlyph(m_barGlyphId);
      requestUpdate();
    }
  });
}

// What the newest copy was. Passwords and codes never enter the history, so they never show here.
void ClipboardWidget::syncTooltip() {
  if (m_area == nullptr) {
    return;
  }
  m_watched = m_activities != nullptr && m_activities->watched();
  const std::string title = i18n::tr("settings.widgets.types.clipboard");
  if (m_watched || m_clipboard == nullptr || m_clipboard->history().empty()) {
    m_area->setTooltip(title);
    return;
  }
  const auto& history = m_clipboard->history();
  const auto newest = std::ranges::max_element(history, {}, &ClipboardEntry::capturedAt);
  std::string what;
  if (newest->isImage()) {
    what = i18n::tr("launcher.clipboard.image");
  } else if (newest->isFiles()) {
    const auto files = ClipboardService::parseFilesPreview(newest->textPreview);
    if (!files.paths.empty()) {
      const std::string_view path = files.paths.front();
      what = std::string(path.substr(path.find_last_of('/') + 1));
      if (files.count > 1) {
        what += " +" + std::to_string(files.count - 1);
      }
    }
  } else {
    what = firstLine(newest->textPreview);
  }
  m_area->setTooltip(what.empty() ? title : title + " · " + what);
}

void ClipboardWidget::doLayout(Renderer& renderer, float /*containerWidth*/, float /*containerHeight*/) {
  if (m_image != nullptr) {
    widget_custom_image::sync(
        *m_image, renderer, m_customImage, m_contentScale, widgetIconColorOr(colorSpecFromRole(ColorRole::Label1))
    );
    if (auto* node = root(); node != nullptr) {
      node->setSize(m_image->width(), m_image->height());
    }
    return;
  }
  if (m_glyph == nullptr) {
    return;
  }
  m_glyph->setGlyphSize(Tokens::componentBarIcon * m_contentScale);
  m_glyph->setColor(widgetIconColorOr(colorSpecFromRole(ColorRole::Label1)));
  m_glyph->measure(renderer);
  if (auto* node = root(); node != nullptr) {
    node->setSize(m_glyph->width(), m_glyph->height());
  }
}
