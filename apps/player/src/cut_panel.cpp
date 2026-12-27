#include "cut_panel.h"

#include "clock_text.h"
#include "core/input/input_codes.h"
#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/controls/progress_bar.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <utility>

namespace {
  constexpr float kPad = 16.0F;
  constexpr float kStrip = 64.0F;
  constexpr float kFrame = 2.0F;    // the frame stands this much around its piece
  constexpr float kHandle = 14.0F;
  constexpr float kReach = 7.0F;    // past a handle that still takes hold of it
  constexpr float kShortest = 44.0F;
  constexpr float kGap = 4.0F;
  constexpr float kHead = 3.0F;
  constexpr float kHeadPast = 5.0F; // over the strip and under it
  constexpr float kRestAlpha = 0.3F;
  constexpr float kBusyAlpha = 0.4F;

  // With tenths: a cut is a matter of them.
  std::string exact(double seconds) {
    const auto tenths = static_cast<long>(std::floor(std::max(0.0, seconds) * 10.0 + 0.001));
    return std::format("{}.{}", clock(static_cast<double>(tenths / 10)), tenths % 10);
  }

  std::string lengthText(double seconds) {
    constexpr double kShort = 10.0;
    return seconds < kShort ? exact(seconds) : clock(std::round(seconds));
  }

  LayoutSize sizeOf(Node& node, Renderer& renderer) { return node.measure(renderer, {}); }

  ColorSpec white(float alpha = 1.0F) { return fixedColorSpec(rgba(1.0F, 1.0F, 1.0F, alpha)); }
  ColorSpec black(float alpha) { return fixedColorSpec(rgba(0.0F, 0.0F, 0.0F, alpha)); }
} // namespace

float CutPanel::panelHeight(float scale, bool low) {
  if (low) {
    return std::round((2.0F * kPad + Tokens::sizeControlL) * scale);
  }
  return std::round((kPad + Tokens::sizeControlL + 14.0F + kStrip + Tokens::spaceP8 + Tokens::typeFootnote.line + Tokens::spaceP12) * scale);
}

float CutPanel::panelWidth(float windowWidth, float scale) {
  constexpr float kShare = 0.83F;
  constexpr float kComfortable = 720.0F;
  constexpr float kMost = 1600.0F;
  const float room = windowWidth - 2.0F * Tokens::spaceP24 * scale;
  return std::round(std::min({std::max(windowWidth * kShare, kComfortable * scale), room, kMost * scale}));
}

CutPanel::CutPanel(float scale, const CutList& list, CutPictures& pictures, Actions actions)
    : m_scale(scale), m_list(list), m_pictures(pictures), m_actions(std::move(actions)) {
  const float s = scale;
  const float text = Tokens::typeFootnote.size * s;
  const float side = Tokens::sizeControlL * s;
  m_fill = static_cast<Box*>(addChild(ui::box({.radius = Style::scaledRadius(Tokens::radiusR24, s),
                                               .configure = [](Box& box) { box.setGlassFill(glass::Kind::Tooltip); }})));
  addChild(ui::button({.out = &m_play, .glyph = std::string("player-play-filled"), .glyphSize = Tokens::sizeSymbolL * s,
                       .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("player.commands.player-play-pause"), .padding = 0.0F,
                       .radius = side / 2.0F, .width = side, .height = side, .onClick = [this] { m_actions.playPause(); }}));
  addChild(ui::label({.out = &m_now, .fontSize = Tokens::typeBody.size * s, .fontWeight = FontWeight::SemiBold, .fontFeatures = "tnum",
                      .maxLines = 1}));
  addChild(ui::label({.out = &m_all, .fontSize = Tokens::typeBody.size * s, .fontFeatures = "tnum",
                      .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1}));
  addChild(ui::label({.out = &m_saving, .fontSize = Tokens::typeBody.size * s, .fontWeight = FontWeight::SemiBold, .fontFeatures = "tnum",
                      .maxLines = 1, .ellipsize = TextEllipsize::End, .visible = false}));
  auto tools = ui::row({.out = &m_tools, .align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
  m_split = tool(*tools, "scissors", i18n::tr("player.cut.split"), "player.cut.split-tip", [this] { m_actions.split(); });
  m_remove = tool(*tools, "trash", i18n::tr("player.cut.remove"), "player.cut.remove-tip", [this] { m_actions.remove(); });
  m_add = tool(*tools, "plus", i18n::tr("player.cut.add"), "player.cut.add-tip", [this] { m_actions.add(); });
  // In place of these three while the picture is cropped.
  m_shape = tool(*tools, "chevron-down", i18n::tr("player.cut.shape-any"), "player.cut.shape-tip", [this] { m_actions.shapes(*m_shape); });
  m_shape->setGlyphTrailing(true);
  m_whole = tool(*tools, "maximize", i18n::tr("player.cut.whole"), "player.cut.whole-tip", [this] { m_actions.whole(); });
  m_crop = tool(*tools, "crop", i18n::tr("player.cut.crop"), "player.cut.crop-tip", [this] { m_actions.crop(); });
  m_turn = tool(*tools, "rotate-clockwise", i18n::tr("player.cut.turn"), "player.cut.turn-tip", [this] { m_actions.turn(); });
  addChild(std::move(tools));
  const auto pill = [&](Button** out, ButtonVariant variant, const char* name, std::function<void()> action) {
    addChild(ui::button({.out = out, .text = i18n::tr(name), .fontSize = text, .controlHeight = side, .variant = variant,
                         .paddingV = 0.0F, .paddingH = Tokens::spaceP16 * s, .radius = side / 2.0F, .height = side,
                         .onClick = std::move(action)}));
  };
  pill(&m_cancel, ButtonVariant::Tonal, "player.cut.cancel", [this] { m_actions.cancel(); });
  pill(&m_save, ButtonVariant::Primary, "player.cut.save", [this] { m_actions.save(); });

  auto strip = ui::inputArea({});
  m_strip = strip.get();
  strip->setFocusable(true);
  strip->setCursorShape(CursorShape::Pointer);
  strip->setAcceptedButtons(InputArea::buttonMask({BTN_LEFT, BTN_RIGHT}));
  strip->setOnPress([this](const InputArea::PointerData& data) {
    if (data.button == BTN_RIGHT) {
      if (data.pressed && !m_state.saving) {
        m_actions.pick(m_layout.placeAt(m_list, data.localX).piece);
        m_actions.menu(data.sceneX, data.sceneY);
      }
      return;
    }
    if (data.pressed) {
      pressed(data.localX);
    } else {
      released();
    }
  });
  strip->setOnMotion([this](const InputArea::PointerData& data) { moved(data.localX); });
  strip->setOnCancel([this] { released(); });
  strip->accessibleState().role = AccessibleRole::Slider;
  strip->accessibleState().name = i18n::tr("player.cut.strip");
  auto view = ui::node({.out = &m_view});
  view->setClipChildren(true);
  const float round = Style::scaledRadius(Tokens::radiusR8, s);
  const auto tiles = [&](float alpha) {
    auto clip = ui::node({.opacity = alpha});
    clip->setClipRadii(Radii(round));
    return m_view->addChild(std::move(clip));
  };
  m_lead.clip = tiles(kRestAlpha);
  m_tail.clip = tiles(kRestAlpha);
  strip->addChild(std::move(view));
  // Over the pieces, in the same clip: they go out of the strip with their piece.
  m_frame = static_cast<Box*>(m_view->addChild(ui::box({.radius = round + kFrame * s})));
  m_frame->setBorder(colorSpecFromRole(ColorRole::Accent), (kFrame + 1.0F) * s);
  m_frame->setZIndex(1);
  for (std::size_t i = 0; i < 2; ++i) {
    m_handles[i] = static_cast<Box*>(m_view->addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Accent)})));
    m_handles[i]->setZIndex(1);
    m_grips[i] = static_cast<Box*>(m_handles[i]->addChild(ui::box({.fill = white(), .radius = s})));
  }
  m_head = static_cast<Box*>(strip->addChild(ui::box({.fill = white(), .radius = kHead * s / 2.0F})));
  m_head->setBorder(black(0.25F), std::max(0.5F, 0.5F * s));
  m_head->setZIndex(2);
  addChild(std::move(strip));

  auto progress = ui::progressBar({.out = &m_progress, .fill = colorSpecFromRole(ColorRole::Accent), .track = colorSpecFromRole(ColorRole::Fill2),
                                   .radius = Tokens::spaceP2 * s, .visible = false});
  addChild(std::move(progress));
  setState({.playing = false});
}

Button* CutPanel::tool(Flex& row, const char* glyph, const std::string& name, const char* tip, std::function<void()> action) {
  Button* out = nullptr;
  const float s = m_scale;
  row.addChild(ui::button({.out = &out, .text = name, .glyph = std::string(glyph), .fontSize = Tokens::typeFootnote.size * s,
                           .glyphSize = Tokens::sizeSymbol * s, .controlHeight = Tokens::sizeControlL * s, .variant = ButtonVariant::Tonal,
                           .tooltip = i18n::tr(tip), .minWidth = Tokens::sizeControlL * s, .paddingV = 0.0F, .paddingH = Tokens::spaceP12 * s,
                           .gap = Tokens::spaceP8 * s, .radius = Tokens::sizeControlL * s / 2.0F, .height = Tokens::sizeControlL * s, .onClick = std::move(action)}));
  out->accessibleState().name = name; // also where there is no room for the word
  return out;
}

bool CutPanel::setTime(double time) {
  const std::string now = exact(time);
  const bool same = std::abs(time - m_time) < 0.0005 && now == m_now->text();
  m_time = time;
  if (same) {
    return false;
  }
  m_now->setText(now);
  m_strip->accessibleState().value = AccessibleValue{.current = time, .minimum = 0.0, .maximum = m_list.length(), .step = 1.0};
  placeHead();
  return true;
}

bool CutPanel::setState(const State& state) {
  if (state == m_state && m_now->text().size() > 0) {
    return false;
  }
  m_state = state;
  const bool busy = state.saving.has_value();
  m_play->setGlyph(state.playing ? "player-pause-filled" : "player-play-filled");
  m_split->setEnabled(state.canSplit);
  m_remove->setEnabled(state.canRemove);
  m_save->setEnabled(state.canSave);
  m_whole->setEnabled(state.cropped);
  for (Button* button : {m_split, m_remove, m_add, m_shape, m_whole}) {
    const bool shown = state.cropping == (button == m_shape || button == m_whole);
    button->setVisible(shown);
    button->setParticipatesInLayout(shown);
  }
  if (state.cropping) {
    m_shape->setText(state.shape);
    m_shape->accessibleState().name = i18n::tr("player.cut.shape-is", "shape", state.shape);
  }
  const std::string crop = i18n::tr(state.cropping ? "player.cut.crop-done" : "player.cut.crop");
  m_crop->setGlyph(state.cropping ? "check" : "crop");
  m_crop->setText(crop);
  m_crop->setTooltip(i18n::tr(state.cropping ? "player.cut.crop-done-tip" : "player.cut.crop-tip"));
  m_crop->accessibleState().name = crop;
  for (Node* node : std::initializer_list<Node*>{m_play, m_now, m_all, m_tools, m_save, m_head, m_frame, m_handles[0], m_handles[1]}) {
    node->setVisible(!busy);
  }
  m_strip->setEnabled(!busy);
  m_strip->setOpacity(busy ? kBusyAlpha : 1.0F);
  m_saving->setVisible(busy);
  m_progress->setVisible(busy);
  if (busy) {
    const int percent = static_cast<int>(std::floor(std::clamp(*state.saving, 0.0, 1.0) * 100.0));
    std::string text = i18n::tr("player.cut.saving", "percent", percent);
    m_saving->setText(state.left.empty() ? text : text + " · " + state.left);
    m_progress->setProgress(static_cast<float>(*state.saving));
  }
  if (m_now->text().empty()) {
    m_now->setText(exact(m_time));
  }
  markLayoutDirty();
  return true;
}

void CutPanel::setLow(bool low) {
  if (std::exchange(m_low, low) != low) {
    markLayoutDirty();
  }
}

void CutPanel::layRow(Renderer& renderer, float width) {
  const float s = m_scale;
  const float pad = kPad * s;
  const float side = Tokens::sizeControlL * s;
  const float gap = Tokens::spaceP8 * s;
  const float middle = pad + side / 2.0F;
  const auto place = [&](Node& node, float x) {
    const LayoutSize size = node.measure(renderer, {});
    node.arrange(renderer, {.x = std::round(x), .y = std::round(middle - size.height / 2.0F), .width = size.width, .height = size.height});
    return size.width;
  };
  m_all->setText(i18n::tr("player.cut.of", "length", clock(std::round(m_list.length()))));
  float right = width - pad;
  if (m_state.saving) {
    m_cancel->setVisible(true);
    right -= sizeOf(*m_cancel, renderer).width;
    place(*m_cancel, right);
    m_saving->setMaxWidth(std::max(0.0F, right - 2.0F * pad));
    place(*m_saving, pad);
    return;
  }
  // What has no room leaves in this order: the words of the tools, the whole length, Cancel (Back and Escape do it too).
  const auto needs = [&](bool words, bool all, bool cancel) {
    for (Button* button : {m_split, m_remove, m_add, m_whole, m_crop, m_turn}) { // the shape is its word
      button->label()->setVisible(words);
      button->label()->setParticipatesInLayout(words);
      button->markLayoutDirty();
    }
    m_all->setVisible(all);
    m_cancel->setVisible(cancel);
    return side + gap + sizeOf(*m_now, renderer).width + (all ? gap / 2.0F + sizeOf(*m_all, renderer).width : 0.0F)
        + 2.0F * gap + sizeOf(*m_tools, renderer).width + 2.0F * gap
        + (cancel ? sizeOf(*m_cancel, renderer).width + gap : 0.0F) + sizeOf(*m_save, renderer).width;
  };
  const float room = width - 2.0F * pad;
  if (needs(true, true, true) > room && needs(false, true, true) > room && needs(false, false, true) > room) {
    (void)needs(false, false, false);
  }
  float left = pad - Tokens::spaceP4 * s;
  left += place(*m_play, left) + gap;
  // The time keeps its place while it counts.
  left += place(*m_now, left);
  if (m_all->visible()) {
    left += gap / 2.0F;
    left += place(*m_all, left);
  }
  right -= sizeOf(*m_save, renderer).width;
  place(*m_save, right);
  if (m_cancel->visible()) {
    right -= sizeOf(*m_cancel, renderer).width + gap;
    place(*m_cancel, right);
  }
  const float tools = sizeOf(*m_tools, renderer).width;
  place(*m_tools, std::clamp((width - tools) / 2.0F, std::min(left + 2.0F * gap, right - tools - 2.0F * gap), std::max(left + 2.0F * gap, right - tools - 2.0F * gap)));
}

void CutPanel::layTiles(Renderer& renderer, Tiles& tiles, const CutPiece& piece, double from, double to, float x, float width) {
  const float s = m_scale;
  const float height = kStrip * s;
  const bool shown = width >= 1.0F && to > from;
  tiles.clip->setVisible(shown);
  if (!shown) {
    return;
  }
  tiles.clip->setPosition(x, kFrame * s);
  tiles.clip->setSize(width, height);
  const double pixels = static_cast<double>(width) / (to - from); // of one second
  constexpr float kNarrowest = 0.45F;
  constexpr float kWidest = 2.4F;
  // The crop has a frame of its own in the window meanwhile.
  const video_cut::View view = m_state.cropping ? video_cut::View{.turns = piece.view.turns} : piece.view;
  const CutPictures::Source source{.file = piece.file, .view = view};
  const bool turned = view.turns % 2 != 0;
  const double across = (turned ? piece.facts.height : piece.facts.width) * view.width;
  const double down = (turned ? piece.facts.width : piece.facts.height) * view.height;
  const float aspect = std::clamp(static_cast<float>(across / std::max(1.0, down)), kNarrowest, kWidest);
  const float tile = std::max(1.0F, std::round(height * aspect));
  const double step = static_cast<double>(tile) / pixels;
  constexpr double kSameStep = 0.001;
  if (tiles.source != source || std::abs(step - tiles.step) > step * kSameStep) {
    for (const auto& [number, image] : tiles.images) {
      (void)tiles.clip->removeChild(image);
    }
    tiles.images.clear();
    tiles.shown.clear();
    tiles.source = source;
    tiles.step = step;
  }
  const auto seen = static_cast<double>(m_view->width());
  const auto first = static_cast<long>(std::floor((from + std::max(0.0, -static_cast<double>(x)) / pixels) / tiles.step));
  const auto last = static_cast<long>(std::floor((to - std::max(0.0, static_cast<double>(x + width) - seen) / pixels - 1e-6) / tiles.step));
  std::erase_if(tiles.images, [&](const auto& entry) {
    if (entry.first >= first && entry.first <= last) {
      return false;
    }
    (void)tiles.clip->removeChild(entry.second);
    tiles.shown.erase(entry.first);
    return true;
  });
  const float density = renderer.renderScale();
  const int pictureHeight = static_cast<int>(std::lround(height * density));
  const int pictureWidth = static_cast<int>(std::lround(tile * density));
  for (long number = first; number <= last; ++number) {
    Image*& image = tiles.images[number];
    if (image == nullptr) {
      image = static_cast<Image*>(tiles.clip->addChild(ui::image({.fit = ImageFit::Cover})));
      image->setSize(tile, height);
    }
    image->setPosition(static_cast<float>((static_cast<double>(number) * tiles.step - from) * pixels), 0.0F);
    const double time = std::clamp((static_cast<double>(number) + 0.5) * tiles.step, 0.0, piece.facts.length);
    m_wanted.push_back({.source = source, .time = time, .slack = tiles.step / 2.0, .width = pictureWidth, .height = pictureHeight});
    const CutPictures::Found found = m_pictures.find(source, time);
    if (found.picture != nullptr && !found.picture->pixels.empty() && (!tiles.shown.contains(number) || tiles.shown[number] != found.stamp)) {
      tiles.shown[number] = found.stamp;
      const video_cut::Picture& picture = *found.picture;
      (void)image->setSourceRaw(renderer, picture.pixels.data(), picture.pixels.size(), picture.width, picture.height, picture.width * 4, PixmapFormat::RGBA);
    }
  }
}

void CutPanel::doLayout(Renderer& renderer) {
  const float s = m_scale;
  const float w = width();
  m_fill->setSize(w, height());
  layRow(renderer, w);
  const float pad = kPad * s;
  const float stripWidth = std::max(1.0F, w - 2.0F * pad);
  const float past = kHeadPast * s;
  const float top = (kPad + Tokens::sizeControlL + 14.0F) * s;
  m_strip->setPosition(pad, top - past);
  m_strip->setSize(stripWidth, kStrip * s + 2.0F * past);
  m_strip->setVisible(!m_low);
  m_view->setPosition(0.0F, past - kFrame * s);
  m_view->setSize(stripWidth, (kStrip + 2.0F * kFrame) * s);

  const auto& pieces = m_list.pieces();
  if (m_drag && m_drag->index < pieces.size()) {
    m_layout = CutLayout::dragged(m_drag->held, m_drag->before, m_list, m_drag->index, m_drag->end, kGap * s);
  } else {
    m_layout = CutLayout::fit(m_list, stripWidth, kGap * s, kShortest * s);
  }
  m_wanted.clear();
  std::erase_if(m_pieces, [&](auto& entry) {
    if (std::ranges::contains(pieces, entry.first, &CutPiece::id)) {
      return false;
    }
    (void)m_view->removeChild(entry.second.tiles.clip);
    (void)removeChild(entry.second.length);
    return true;
  });
  const float labels = top + (kStrip + Tokens::spaceP8) * s;
  for (std::size_t i = 0; i < pieces.size(); ++i) {
    const CutPiece& piece = pieces[i];
    const CutLayout::Span& span = m_layout.spans[i];
    Piece& shown = m_pieces[piece.id];
    if (shown.length == nullptr) {
      auto clip = ui::node({});
      clip->setClipRadii(Radii(Style::scaledRadius(Tokens::radiusR8, s)));
      shown.tiles.clip = m_view->addChild(std::move(clip));
      addChild(ui::label({.out = &shown.length, .fontSize = Tokens::typeFootnote.size * s, .fontFeatures = "tnum", .maxLines = 1}));
    }
    layTiles(renderer, shown.tiles, piece, piece.from, piece.to, span.x, span.width);
    shown.length->setText(lengthText(piece.length()));
    shown.length->setColor(colorSpecFromRole(i == m_list.picked() ? ColorRole::Label1 : ColorRole::Label2));
    const LayoutSize size = sizeOf(*shown.length, renderer);
    // In the middle of what is seen of the piece.
    const float from = std::max(0.0F, span.x);
    const float to = std::min(stripWidth, span.right());
    shown.length->setVisible(!m_state.saving && !m_low && to - from >= size.width);
    shown.length->arrange(renderer, {.x = std::round(pad + (from + to - size.width) / 2.0F), .y = std::round(labels), .width = size.width, .height = size.height});
  }
  // What was cut off outside, beside its piece.
  const float gap = kGap * s;
  const CutPiece& front = pieces.front();
  const CutPiece& back = pieces.back();
  const auto rest = [&](Tiles& tiles, const CutPiece& piece, float x, float restWidth, bool before) {
    const double seconds = before ? piece.from : piece.facts.length - piece.to;
    const std::size_t at = before ? 0 : pieces.size() - 1;
    const double pixels = static_cast<double>(m_layout.spans[at].width) / std::max(1e-6, piece.length());
    // At the scale of the piece; a long one shows only the part beside it.
    const double visible = std::min(seconds, static_cast<double>(restWidth) / std::max(1e-6, pixels));
    const float trimmed = std::max(0.0F, static_cast<float>(visible * pixels) - gap / 2.0F);
    const double shownSeconds = static_cast<double>(trimmed) / std::max(1e-6, pixels);
    if (before) {
      layTiles(renderer, tiles, piece, piece.from - visible, piece.from - visible + shownSeconds, x + restWidth - gap / 2.0F - trimmed, trimmed);
    } else {
      layTiles(renderer, tiles, piece, piece.to + visible - shownSeconds, piece.to + visible, x + gap / 2.0F, trimmed);
    }
  };
  rest(m_lead, front, m_layout.spans.front().x - m_layout.lead, m_layout.lead, true);
  rest(m_tail, back, m_layout.spans.back().right(), m_layout.tail, false);

  const CutLayout::Span& picked = m_layout.spans[m_list.picked()];
  const float around = kFrame * s;
  m_frame->setPosition(picked.x - around, 0.0F);
  m_frame->setSize(picked.width + 2.0F * around, m_view->height());
  const float round = Style::scaledRadius(Tokens::radiusR8, s) + around;
  const float handle = std::min(kHandle * s, (picked.width + 2.0F * around) / 2.5F);
  for (std::size_t i = 0; i < 2; ++i) {
    m_handles[i]->setPosition(i == 0 ? picked.x - around : picked.right() + around - handle, 0.0F);
    m_handles[i]->setSize(handle, m_view->height());
    m_handles[i]->setRadii(i == 0 ? Radii(round, 0.0F, 0.0F, round) : Radii(0.0F, round, round, 0.0F));
    const float line = 2.0F * s;
    const float tall = 18.0F * s;
    m_grips[i]->setSize(line, tall);
    m_grips[i]->setPosition((handle - line) / 2.0F, (m_view->height() - tall) / 2.0F);
  }
  m_progress->setSize(stripWidth, Tokens::spaceP4 * s);
  m_progress->setPosition(pad, labels + Tokens::spaceP4 * s);
  placeHead();
  Node::doLayout(renderer);
  if (!m_drag) {
    m_pictures.want(m_wanted);
  }
}

void CutPanel::placeHead() {
  if (m_layout.spans.size() != m_list.pieces().size()) {
    return;
  }
  const float s = m_scale;
  CutList::Place place = m_list.at(m_time);
  float x = m_layout.xOf(m_list, place);
  if (m_drag) {
    x = m_drag->end == CutList::End::From ? m_layout.spans[m_drag->index].x : m_layout.spans[m_drag->index].right();
  }
  const float head = kHead * s;
  m_head->setSize(head, m_strip->height());
  m_head->setPosition(std::round((std::clamp(x, 0.0F, m_strip->width()) - head / 2.0F) * 2.0F) / 2.0F, 0.0F);
  m_head->setVisible(!m_state.saving && !m_drag);
}

std::optional<CutList::End> CutPanel::endAt(float x) const {
  if (m_layout.spans.size() != m_list.pieces().size()) {
    return std::nullopt;
  }
  const float s = m_scale;
  const CutLayout::Span& span = m_layout.spans[m_list.picked()];
  const float handle = std::min((kHandle + kFrame) * s, span.width / 2.5F);
  if (x >= span.x - kReach * s && x <= span.x + handle) {
    return CutList::End::From;
  }
  if (x >= span.right() - handle && x <= span.right() + kReach * s) {
    return CutList::End::To;
  }
  return std::nullopt;
}

void CutPanel::pressed(float x) {
  if (m_state.saving || m_drag) {
    return;
  }
  if (const auto end = endAt(x)) {
    const std::size_t index = m_list.picked();
    const CutLayout::Span& span = m_layout.spans[index];
    m_drag = Drag{.index = index, .end = *end, .held = m_layout, .before = m_list.pieces(),
                  .grabbed = x - (*end == CutList::End::From ? span.x : span.right())};
    m_actions.hold();
    m_actions.trim(index, *end, *end == CutList::End::From ? m_drag->before[index].from : m_drag->before[index].to);
    return;
  }
  const CutList::Place place = m_layout.placeAt(m_list, x);
  if (place.piece != m_list.picked()) {
    m_actions.pick(place.piece);
  }
  m_scrubbing = true;
  m_actions.seek(m_list.timeOf(place));
}

void CutPanel::moved(float x) {
  if (m_drag) {
    const Drag& drag = *m_drag;
    const CutPiece& before = drag.before[drag.index];
    const CutLayout::Span& span = drag.held.spans[drag.index];
    const double pixels = static_cast<double>(span.width) / std::max(1e-6, before.length());
    const float end = drag.end == CutList::End::From ? span.x : span.right();
    const double by = static_cast<double>(x - drag.grabbed - end) / pixels;
    m_actions.trim(drag.index, drag.end, (drag.end == CutList::End::From ? before.from : before.to) + by);
    return;
  }
  if (m_scrubbing) {
    m_actions.seek(m_list.timeOf(m_layout.placeAt(m_list, x)));
    return;
  }
  m_strip->setCursorShape(!m_state.saving && endAt(x) ? CursorShape::EwResize : CursorShape::Pointer);
}

void CutPanel::released() {
  m_scrubbing = false;
  if (m_drag) {
    const Drag drag = std::move(*m_drag);
    m_drag.reset();
    m_actions.dropped(drag.index, drag.end);
  }
}
