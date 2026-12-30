#include "up_next_panel.h"

#include "clock_text.h"
#include "core/input/key_symbols.h"
#include "core/input/pointer_axis.h"
#include "core/input/keybind_matcher.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "render/core/texture_manager.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/controls/scroll_view.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "tokens/player.h"

#include <algorithm>
#include <filesystem>
#include <memory>
#include <utility>

namespace {
  constexpr float kRing = 2.0F;
  constexpr float kBadgeAlpha = 0.85F;

  std::string subtitle(const std::vector<std::string>& queue) {
    const auto folder = std::filesystem::path(queue.front()).parent_path();
    const bool oneFolder = std::ranges::all_of(queue, [&](const std::string& path) {
      return std::filesystem::path(path).parent_path() == folder;
    });
    if (oneFolder && queue.front().starts_with('/') && !folder.filename().empty()) {
      return i18n::tr("player.up-next.in-folder", "count", queue.size(), "folder", folder.filename().string());
    }
    return i18n::tr("player.up-next.videos", "count", queue.size());
  }
} // namespace

float UpNextPanel::panelHeight() {
  return 2.0F * Tokens::spaceP12 + Tokens::sizeControlM + Tokens::spaceP8 + Tokens::componentPlayerPreviewHeight
      + Tokens::spaceP4 + Tokens::typeFootnote.line;
}

UpNextPanel::UpNextPanel(float scale, float width, const std::vector<std::string>& queue, Actions actions)
    : m_scale(scale), m_actions(std::move(actions)) {
  setClipChildren(true);
  const float s = m_scale;
  const float inset = Tokens::spaceP12 * s;
  const float button = Tokens::sizeControlM * s;
  auto page = ui::node({.out = &m_page, .width = width * s, .height = panelHeight() * s});

  auto header = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .width = width * s - 2.0F * inset, .height = button});
  header->setPosition(inset, inset);
  header->addChild(ui::label({.text = i18n::tr("player.up-next.title"), .fontSize = Tokens::typeBody.size * s,
                              .fontWeight = FontWeight::SemiBold, .maxLines = 1}));
  header->addChild(ui::label({.text = subtitle(queue), .fontSize = Tokens::typeFootnote.size * s,
                              .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1,
                              .ellipsize = TextEllipsize::Middle, .flexGrow = 1.0F}));
  const auto add = [&](Button** out, const char* glyph, const char* tooltip, const std::function<void()>& action) {
    header->addChild(ui::button({.out = out, .glyph = std::string(glyph), .glyphSize = Tokens::sizeSymbol * s,
                                 .controlHeight = button, .variant = ButtonVariant::Ghost, .tooltip = i18n::tr(tooltip),
                                 .minWidth = button, .padding = 0.0F, .radius = button / 2.0F, .width = button,
                                 .height = button, .onClick = action}));
  };
  add(&m_shuffle, "arrows-shuffle", "player.library.shuffle", m_actions.shuffle);
  add(&m_repeat, "repeat", "player.transport.repeat", m_actions.repeat);
  add(nullptr, "x", "player.up-next.close", m_actions.close);
  page->addChild(std::move(header));

  auto strip = ui::scrollView({.out = &m_scroll, .contentScale = s, .orientation = ScrollOrientation::Horizontal,
                               .scrollbarVisible = false, .viewportPaddingH = inset, .viewportPaddingV = 0.0F, .radius = 0.0F,
                               .width = width * s,
                               .height = (Tokens::componentPlayerPreviewHeight + Tokens::spaceP4 + Tokens::typeFootnote.line) * s});
  strip->clearFill();
  strip->clearBorder();
  strip->setPosition(0.0F, inset + button + Tokens::spaceP8 * s);
  strip->content()->setDirection(FlexDirection::Horizontal);
  strip->content()->setGap(inset);
  // A mouse has no sideways wheel: its wheel moves the strip too.
  strip->setAxisFilter([this](const InputArea::PointerData& data) {
    if (data.axisSource == AxisSource::Finger || data.axis != PointerAxis::Vertical || !m_scroll->scrollable()) {
      return false;
    }
    const float picture = (Tokens::componentPlayerPreviewWidth + Tokens::spaceP12) * m_scale; // a notch of the wheel moves by one
    m_scroll->scrollBy(data.scrollDelta(picture), data.axisLines);
    return true;
  });
  m_tiles.resize(queue.size());
  for (std::size_t i = 0; i < queue.size(); ++i) {
    strip->content()->addChild(tile(i, queue[i]));
  }
  page->addChild(std::move(strip));
  addChild(std::move(page));
}

UpNextPanel::~UpNextPanel() {
  if (m_actions.gone) {
    m_actions.gone(this);
  }
}

std::unique_ptr<Node> UpNextPanel::tile(std::size_t index, const std::string& path) {
  const float s = m_scale;
  const float w = Tokens::componentPlayerPreviewWidth * s;
  const float h = Tokens::componentPlayerPreviewHeight * s;
  const float radius = Style::scaledRadius(Tokens::radiusR8, s);
  Tile& tile = m_tiles[index];
  auto root = ui::column({.out = &tile.root, .align = FlexAlign::Start, .gap = Tokens::spaceP4 * s, .width = w,
                          .onClick = [this, index] { m_actions.play(index); }});
  auto frame = ui::node({.width = w, .height = h});
  frame->addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Fill1), .radius = radius, .width = w, .height = h}));
  auto glyph = ui::glyph({.glyph = std::string("movie"), .glyphSize = Tokens::sizeSymbolL * s, .color = colorSpecFromRole(ColorRole::Label3)});
  auto middle = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .width = w, .height = h});
  middle->addChild(std::move(glyph));
  frame->addChild(std::move(middle));
  auto picture = ui::image({.out = &tile.picture, .fit = ImageFit::Cover, .radius = radius, .width = w, .height = h, .visible = false});
  frame->addChild(std::move(picture));
  // The length, or that this one plays, in the corner of the picture.
  auto corner = ui::row({.align = FlexAlign::End, .justify = FlexJustify::End, .padding = Tokens::spaceP4 * s, .width = w, .height = h});
  auto badge = ui::row({.out = &tile.badge, .align = FlexAlign::Center, .paddingV = 0.0F, .paddingH = Tokens::spaceP8 * s,
                        .radius = Tokens::typeFootnote.line * s / 2.0F, .minHeight = Tokens::typeFootnote.line * s, .visible = false});
  badge->addChild(ui::label({.out = &tile.badgeText, .fontSize = Tokens::typeCaption.size * s, .fontFeatures = "tnum", .maxLines = 1}));
  corner->addChild(std::move(badge));
  frame->addChild(std::move(corner));
  frame->addChild(ui::box({.out = &tile.ring, .radius = radius, .width = w, .height = h, .visible = false}));
  root->addChild(std::move(frame));
  root->addChild(ui::label({.out = &tile.title, .text = std::filesystem::path(path).stem().string(),
                            .fontSize = Tokens::typeFootnote.size * s, .color = colorSpecFromRole(ColorRole::Label2),
                            .maxWidth = w, .maxLines = 1, .ellipsize = TextEllipsize::Middle}));
  mark(index);
  return root;
}

void UpNextPanel::mark(std::size_t index) {
  Tile& tile = m_tiles[index];
  const bool playing = std::cmp_equal(index, m_playing);
  const bool focused = std::cmp_equal(index, m_focus);
  tile.ring->setVisible(playing || focused);
  tile.ring->setBorder(colorSpecFromRole(playing ? ColorRole::Accent : ColorRole::Label2), kRing * m_scale);
  tile.title->setColor(colorSpecFromRole(playing || focused ? ColorRole::Label1 : ColorRole::Label2));
  tile.badge->setVisible(playing || !tile.length.empty());
  tile.badge->setFill(playing ? colorSpecFromRole(ColorRole::Accent) : colorSpecFromRole(ColorRole::Popover, kBadgeAlpha));
  tile.badgeText->setText(playing ? i18n::tr("player.library.playing") : tile.length);
  tile.badgeText->setColor(colorSpecFromRole(playing ? ColorRole::OnAccent : ColorRole::Label1));
}

void UpNextPanel::show(std::size_t index, const Clip& clip) {
  if (index >= m_tiles.size()) {
    return;
  }
  m_tiles[index].pending = clip.pixels;
  m_tiles[index].length = clip.seconds > 0.0 ? clock(clip.seconds) : std::string();
  mark(index);
}

bool UpNextPanel::setPlaying(std::int64_t index) {
  if (index == m_playing) {
    return false;
  }
  const std::int64_t last = std::exchange(m_playing, index);
  for (const std::int64_t at : {last, index}) {
    if (at >= 0 && std::cmp_less(at, m_tiles.size())) {
      mark(static_cast<std::size_t>(at));
    }
  }
  if (index >= 0 && std::cmp_less(index, m_tiles.size())) {
    reveal(static_cast<std::size_t>(index));
  }
  return true;
}

// The tile in the middle of the strip, so the ones before and after it show.
void UpNextPanel::reveal(std::size_t index) {
  const float tile = Tokens::componentPlayerPreviewWidth * m_scale;
  const float step = tile + Tokens::spaceP12 * m_scale;
  const float view = m_scroll->width() - 2.0F * Tokens::spaceP12 * m_scale;
  m_scroll->requestScrollToOffset(std::max(0.0F, static_cast<float>(index) * step - (view - tile) / 2.0F));
}

bool UpNextPanel::setModes(bool shuffled, MpvPlayer::Repeat repeat) {
  if (m_modes == std::pair(shuffled, repeat)) {
    return false;
  }
  m_modes.emplace(shuffled, repeat);
  m_shuffle->setSelected(shuffled);
  m_repeat->setSelected(repeat != MpvPlayer::Repeat::Off);
  m_repeat->setGlyph(repeat == MpvPlayer::Repeat::One ? "repeat-once" : "repeat");
  return true;
}

void UpNextPanel::doLayout(Renderer& renderer) {
  for (Tile& tile : m_tiles) {
    if (!tile.pending.empty()) {
      const auto pixels = std::exchange(tile.pending, {});
      tile.picture->setVisible(tile.picture->setSourceRaw(renderer, pixels.data(), pixels.size(), Clip::kWidth, Clip::kHeight,
                                                          Clip::kWidth * 4, PixmapFormat::RGBA, true));
    }
  }
  m_page->layout(renderer);
}

bool UpNextPanel::handlePopoverKey(const KeyboardEvent& event) {
  if (!event.pressed || event.preedit || m_tiles.empty()) {
    return false;
  }
  const auto key = [&](KeybindAction action) { return KeybindMatcher::matches(action, event.sym, event.modifiers); };
  const auto count = static_cast<std::int64_t>(m_tiles.size());
  if (key(KeybindAction::Validate)) {
    if (m_focus >= 0) {
      m_actions.play(static_cast<std::size_t>(m_focus));
    }
    return true;
  }
  std::int64_t to = m_focus >= 0 ? m_focus : std::max<std::int64_t>(m_playing, 0);
  if (key(KeybindAction::Left) || key(KeybindAction::Right)) {
    to += key(KeybindAction::Right) != Style::rtl() ? 1 : -1;
  } else if (KeySymbol::isHome(event.sym) || KeySymbol::isEnd(event.sym)) {
    to = KeySymbol::isHome(event.sym) ? 0 : count - 1;
  } else {
    return false;
  }
  to = std::clamp<std::int64_t>(to, 0, count - 1);
  const std::int64_t last = std::exchange(m_focus, to);
  if (last >= 0) {
    mark(static_cast<std::size_t>(last));
  }
  mark(static_cast<std::size_t>(to));
  reveal(static_cast<std::size_t>(to));
  return true;
}
