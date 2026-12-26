// The photo editor's zoom and the parts of a photo that have a light of their own (rulebook 9.19).
#include "ui/files/photo_editor.h"

#include "core/blocking_pool.h"
#include "core/input/input_codes.h"
#include "core/input/pointer_axis.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "render/scene/texture_shader_node.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/files/photo_shader.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <iterator>
#include <numbers>
#include <ranges>
#include <tuple>
#include <utility>

using photo_edit::Mask;
using photo_edit::Picture;
using photo_edit::Recipe;
using photo_edit::Size;
using photo_parts::Bounds;
using photo_parts::Cover;

namespace {
  constexpr Logger kLog("photo-editor");
  constexpr float kZoomStep = 1.25F; // per wheel step, as in the Gallery
  constexpr auto kDoubleClick = std::chrono::milliseconds(400);
  constexpr float kStill = 4.0F;     // a press that moved no further is one press and no stroke
  constexpr int kThumbPx = 96;
  constexpr int kStripPx = 720;

  Size sizeOf(const Picture& p) { return {.width = p.width, .height = p.height}; }
  Bounds everything() { return {}; }

  // A region of a picture, 0 to 1 each way.
  Picture cut(const Picture& p, const Bounds& b) {
    const int left = std::clamp(static_cast<int>(std::floor(b.left * static_cast<float>(p.width))), 0, std::max(0, p.width - 1));
    const int top = std::clamp(static_cast<int>(std::floor(b.top * static_cast<float>(p.height))), 0, std::max(0, p.height - 1));
    const int right = std::clamp(static_cast<int>(std::ceil(b.right * static_cast<float>(p.width))), left + 1, std::max(left + 1, p.width));
    const int bottom = std::clamp(static_cast<int>(std::ceil(b.bottom * static_cast<float>(p.height))), top + 1, std::max(top + 1, p.height));
    Picture out{.rgba = {}, .width = right - left, .height = bottom - top};
    if (p.rgba.empty()) {
      return {};
    }
    out.rgba.reserve(static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height) * 4);
    for (int y = top; y < bottom; ++y) {
      const auto* row = p.rgba.data() + (((static_cast<std::size_t>(y) * static_cast<std::size_t>(p.width)) + static_cast<std::size_t>(left)) * 4);
      out.rgba.insert(out.rgba.end(), row, row + (static_cast<std::size_t>(out.width) * 4));
    }
    return out;
  }
  // The same, grown on all sides by a share of its longer side and kept on the photo.
  Bounds grown(const Bounds& b, float share) {
    const float by = share * std::max(b.right - b.left, b.bottom - b.top);
    return {.left = std::max(0.0F, b.left - by), .top = std::max(0.0F, b.top - by), .right = std::min(1.0F, b.right + by), .bottom = std::min(1.0F, b.bottom + by)};
  }
} // namespace

void PhotoEditor::buildParts() {
  m_partsBar = static_cast<PhotoPartsBar*>(addChild(std::make_unique<PhotoPartsBar>(
      m_scale, PhotoPartsBar::Host{.choose = [this](int part) { choosePart(part); },
                                   .point = [this](int part) {
                                     m_pointed = part;
                                     m_markedDirty = true;
                                     refresh();
                                   },
                                   .pick = [this](Picking picking) { pick(picking); },
                                   .everythingElse = [this] { everythingElse(); },
                                   .remove = [this] { removePart(); },
                                   .download = [this] {
                                     if (m_session->finder != nullptr) {
                                       m_session->finder->download();
                                     }
                                   },
                                   .cancelDownload = [this] {
                                     if (m_session->finder != nullptr) {
                                       m_session->finder->cancelDownload();
                                     }
                                   }})));
  const float h = PhotoPartsBar::kH * m_scale;
  auto zoom = std::make_unique<Flex>();
  zoom->setDirection(FlexDirection::Horizontal);
  zoom->setAlign(FlexAlign::Center);
  zoom->setFill(colorSpecFromRole(ColorRole::Popover, 0.56F));
  zoom->setBorder(colorSpecFromRole(ColorRole::Stroke), std::max(1.0F, m_scale / 2.0F));
  zoom->setRadius(h / 2.0F);
  zoom->setMinHeight(h);
  zoom->setMaxHeight(h);
  zoom->addChild(ui::button({.out = &m_zoomText,
                             .text = "100%",
                             .fontSize = Style::fontSizeCaption * m_scale,
                             .variant = ButtonVariant::Ghost,
                             .tooltip = i18n::tr("desk.photo.zoom-fit"),
                             .minHeight = h,
                             .maxHeight = h,
                             .paddingV = 0.0F,
                             .paddingH = Tokens::spaceP12 * m_scale,
                             .radius = h / 2.0F,
                             .onClick = [this] {
                               m_zoom.fit();
                               refresh();
                             }}));
  m_zoomBar = static_cast<Flex*>(addChild(std::move(zoom)));
  m_zoomBar->setVisible(false);
  if (m_session->finder != nullptr) {
    m_session->finder->onChange = [this, alive = std::weak_ptr<bool>(m_alive)] {
      if (alive.expired()) {
        return; // the next editor of this session takes over
      }
      if (const auto state = m_session->finder->state(); state != photo_parts::Finder::State::Ready && state != photo_parts::Finder::State::Starting) {
        m_asking = m_waiting = false; // it answers no more
      }
      if (m_session->finder->state() == photo_parts::Finder::State::Absent || m_session->picking == Picking::None) {
        syncParts();
        return;
      }
      if (m_session->edges != nullptr) {
        m_session->finder->start(m_session->edges); // the download may just have come in
      }
      syncParts();
      askThing();
    };
  }
}

std::vector<TextureHandle*> PhotoEditor::ownTextures() {
  std::vector<TextureHandle*> all{&m_texture, &m_small, &m_hazy, &m_ofPart, &m_marked, &m_sharpTexture, &m_sharpBeyond, &m_beyond, &m_smallBeyond};
  for (TextureHandle& t : m_covers) {
    all.push_back(&t);
  }
  for (TextureHandle& t : m_sharpCovers) {
    all.push_back(&t);
  }
  for (TextureHandle& t : m_thumbs) {
    all.push_back(&t);
  }
  return all;
}

// ---- The zoom ----

bool PhotoEditor::handled() const { return !marking() && !zoomed() && m_session->part < 0 && m_session->picking == Picking::None; }

void PhotoEditor::zoomTo(float scale, float x, float y) {
  if (!canZoom()) {
    return;
  }
  const float top = stage(width(), height(), m_scale).y;
  if (scale > m_zoom.fitScale() * 1.001F) {
    m_zoom.zoomTo(scale, x, y - top);
    kLog.debug("photo edit zoom {}", std::lround(m_zoom.target() / m_zoom.fitScale() * 100.0F)); // tests/e2e/files_photo_parts.sh
  } else {
    m_zoom.fit();
  }
  refresh();
}

void PhotoEditor::zoomBy(float steps) {
  const LayoutRect free = stage(width(), height(), m_scale);
  zoomTo(m_zoom.target() * std::pow(kZoomStep, steps), width() / 2.0F, free.y + (free.height / 2.0F));
}

bool PhotoEditor::pan(const InputArea::PointerData& d) {
  if (!d.pressed) {
    if (!m_panning) {
      return false;
    }
    m_panning = false;
    m_zoom.release();
    return true;
  }
  const bool own = d.button == BTN_MIDDLE || (d.button == BTN_LEFT && m_session->picking == Picking::None && !marking());
  if (!own || !zoomed()) {
    return false;
  }
  if (d.button == BTN_LEFT && doubleClicked(d)) {
    return true;
  }
  m_panning = true;
  m_panX = d.localX;
  m_panY = d.localY;
  m_zoom.grab();
  return true;
}

bool PhotoEditor::doubleClicked(const InputArea::PointerData& d) {
  const auto now = std::chrono::steady_clock::now();
  if (now - m_clickedAt >= kDoubleClick) {
    m_clickedAt = now;
    return false;
  }
  m_clickedAt = {};
  if (!canZoom()) {
    return false;
  }
  const float whole = 1.0F / std::max(0.1F, m_renderer != nullptr ? m_renderer->renderScale() : 1.0F); // a photo pixel is a screen pixel
  zoomTo(zoomed() ? 0.0F : std::max(whole, m_zoom.fitScale() * kZoomStep), d.localX, d.localY);
  return true;
}

void PhotoEditor::wireZoom(InputArea& area) {
  area.setAcceptedScrollDirections(InputArea::allScrollDirections());
  area.setOnAxisHandler([this](const InputArea::PointerData& d) {
    if (!canZoom()) {
      return true;
    }
    if (d.axisSource == AxisSource::Finger) {
      if (zoomed()) {
        const float delta = -d.scrollDelta(1.0F);
        m_zoom.drag(d.axis == PointerAxis::Horizontal ? delta : 0.0F, d.axis == PointerAxis::Vertical ? delta : 0.0F);
      }
      return true;
    }
    if (d.axis == PointerAxis::Vertical) {
      const float steps = d.axisLines != 0.0F ? d.axisLines : static_cast<float>(d.axisValue) / 10.0F;
      zoomTo(m_zoom.target() * std::pow(kZoomStep, -steps), d.localX, d.localY);
    }
    return true;
  });
  area.setOnAxisStop([this](std::uint32_t axis) { return !m_panning && m_zoom.releaseAxis(axis); });
  area.setOnPinch([this](const InputArea::PinchData& d) {
    using Phase = InputArea::PinchData::Phase;
    const float y = d.localY - stage(width(), height(), m_scale).y;
    if (d.phase == Phase::Begin) {
      m_pinching = canZoom();
      if (m_pinching) {
        m_zoom.pinchBegin();
      }
    } else if (m_pinching && d.phase == Phase::Update) {
      m_zoom.pinch(d.scale, d.localX, y);
    } else if (m_pinching) {
      m_pinching = false;
      m_zoom.pinchEnd(d.cancelled, d.localX, y);
      zoomTo(m_zoom.target(), d.localX, d.localY);
    }
  });
}

// The photo's own pixels over the part of it that shows, once the texture under them is too small for the zoom.
void PhotoEditor::sharpen(Renderer& renderer) {
  const Session& at = *m_session;
  const Recipe& r = at.now.recipe;
  const auto photo = photo_edit::turnedSize(at.size, r.turns);
  const float scale = m_perPixel * renderer.renderScale(); // screen pixels per photo pixel
  const float have = static_cast<float>(at.preview.width) / static_cast<float>(std::max(1, at.size.width));
  if (at.pixels == nullptr || m_before || scale <= have * 1.1F || have >= 1.0F) {
    m_sharpNode->setVisible(false);
    return;
  }
  // What shows of the photo: the crop's rectangle on the screen, seen from the photo when it is tilted.
  const float middleX = m_photoRect.x + (m_photoRect.width / 2.0F);
  const float middleY = m_photoRect.y + (m_photoRect.height / 2.0F);
  const float left = std::max(0.0F, m_cropRect.x);
  const float top = std::max(0.0F, m_cropRect.y);
  const float right = std::min(width(), m_cropRect.x + m_cropRect.width);
  const float bottom = std::min(height(), m_cropRect.y + m_cropRect.height);
  if (right <= left || bottom <= top) {
    m_sharpNode->setVisible(false);
    return;
  }
  Bounds view{.left = 1.0F, .top = 1.0F, .right = 0.0F, .bottom = 0.0F};
  for (const auto& [x, y] : {std::pair{left, top}, std::pair{right, top}, std::pair{left, bottom}, std::pair{right, bottom}}) {
    const auto p = photo_marks::turned({.x = x - middleX, .y = y - middleY}, -r.degrees);
    const float u = std::clamp((p.x / m_photoRect.width) + 0.5F, 0.0F, 1.0F);
    const float v = std::clamp((p.y / m_photoRect.height) + 0.5F, 0.0F, 1.0F);
    view = {.left = std::min(view.left, u), .top = std::min(view.top, v), .right = std::max(view.right, u), .bottom = std::max(view.bottom, v)};
  }
  const auto holds = [&](const Sharp& s) {
    return s.pixels == at.pixels && s.turns == r.turns && s.mirror == r.mirror && s.region.left <= view.left && s.region.top <= view.top && s.region.right >= view.right &&
        s.patches == r.patches && s.region.bottom >= view.bottom && s.scale >= std::min(1.0F, scale) * 0.9F && s.scale <= std::max(have, std::min(1.0F, scale)) * 2.5F;
  };
  const bool fresh = m_sharp != nullptr && holds(*m_sharp);
  if (!fresh && !m_sharpening) {
    m_sharpening = true;
    auto next = std::make_shared<Sharp>(Sharp{.region = grown(view, 0.2F), .turns = r.turns, .mirror = r.mirror, .scale = std::min(1.0F, scale), .patches = r.patches, .pixels = at.pixels, .picture = {}, .beyond = {}});
    BlockingPool::instance().run<std::shared_ptr<Sharp>>(
        m_alive,
        [next, source = at.source, pixels = at.pixels, beyond = at.pixelsBeyond, size = at.size, photo] {
          Bounds& b = next->region;
          // On whole pixels, so that it lies exactly over the photo.
          const auto w = static_cast<float>(photo.width);
          const auto h = static_cast<float>(photo.height);
          b = {.left = std::floor(b.left * w) / w, .top = std::floor(b.top * h) / h, .right = std::ceil(b.right * w) / w, .bottom = std::ceil(b.bottom * h) / h};
          const Recipe part{.patches = next->patches, .turns = next->turns, .mirror = next->mirror, .cx = ((b.left + b.right) / 2.0F) - 0.5F, .cy = ((b.top + b.bottom) / 2.0F) - 0.5F,
                            .cw = b.right - b.left, .ch = b.bottom - b.top, .grade = {}, .parts = {}, .marks = {}};
          next->scale = next->scale < 0.8F ? next->scale : 1.0F;
          const auto cut = [&](const std::uint8_t* from, bool clear) {
            const Picture whole = photo_edit::render(from, size, part, 0, {}, clear);
            return photo_edit::shrunk(whole.rgba.data(), sizeOf(whole), static_cast<int>(std::ceil(static_cast<float>(whole.width) * next->scale)),
                                      static_cast<int>(std::ceil(static_cast<float>(whole.height) * next->scale)));
          };
          next->picture = cut(pixels, false);
          if (beyond != nullptr) {
            next->beyond = cut(beyond, true);
          }
          return next;
        },
        [this](std::shared_ptr<Sharp> done) {
          m_sharpening = false;
          m_sharp = std::move(done);
          m_sharpPainted = false;
          refresh();
        });
  }
  if (m_sharp == nullptr || m_sharp->pixels != at.pixels || m_sharp->turns != r.turns || m_sharp->mirror != r.mirror || m_sharp->patches != r.patches || m_sharp->picture.rgba.empty()) {
    m_sharpNode->setVisible(false);
    return;
  }
  TextureManager& textures = renderer.textureManager();
  if (!m_sharpPainted) {
    const Picture& p = m_sharp->picture;
    m_sharpPainted = textures.replace(m_sharpTexture, p.rgba.data(), p.width, p.height, TextureDataFormat::Rgba, TextureFilter::Linear, true);
    m_sharpNode->setTexture(m_sharpTexture.id);
    const Picture& past = m_sharp->beyond;
    const bool deep = !past.rgba.empty() &&
        textures.replace(m_sharpBeyond, past.rgba.data(), past.width, past.height, TextureDataFormat::Rgba, TextureFilter::Linear, true);
    photo_shader::setBeyond(*m_sharpNode, deep ? m_sharpBeyond.id : TextureId{}, at.top);
    paintParts(renderer, false);
    std::vector<const Cover*> covers;
    for (const auto& part : r.parts) {
      covers.push_back(coverOf(part.mask).get());
    }
    for (std::size_t i = 0; i < m_sharpCovers.size(); ++i) {
      const auto four = std::span(covers).subspan(std::min(covers.size(), i * 4), std::min<std::size_t>(4, covers.size() - std::min(covers.size(), i * 4)));
      if (!four.empty()) {
        const auto pack = photo_parts::packed(p, m_sharp->region, photo_parts::wayBack(r.turns, r.mirror), four);
        textures.replace(m_sharpCovers[i], pack.rgba.data(), pack.width, pack.height, TextureDataFormat::Rgba, TextureFilter::Linear, false);
      }
    }
  }
  photo_shader::setParts(*m_sharpNode, r.parts, m_sharpCovers[0].id, m_sharpCovers[1].id);
  const Bounds& b = m_sharp->region;
  const float w = (b.right - b.left) * m_photoRect.width;
  const float h = (b.bottom - b.top) * m_photoRect.height;
  const auto middle = photo_marks::turned({.x = (((b.left + b.right) / 2.0F) - 0.5F) * m_photoRect.width, .y = (((b.top + b.bottom) / 2.0F) - 0.5F) * m_photoRect.height}, r.degrees);
  m_sharpNode->setPosition(middleX + middle.x - (w / 2.0F) - m_cropRect.x, middleY + middle.y - (h / 2.0F) - m_cropRect.y);
  m_sharpNode->setSize(w, h);
  m_sharpNode->setRotation(r.degrees * std::numbers::pi_v<float> / 180.0F);
  photo_shader::setShape(*m_sharpNode, 0.0F);
  photo_shader::setMarked(*m_sharpNode, m_marked.id != 0 ? m_marked.id : TextureId{}, resolveColorSpec(colorSpecFromRole(ColorRole::Accent), this), b);
  // With an area marked, the mark lies on both alike.
  m_sharpNode->setVisible(true);
}

// ---- The parts ----

photo_edit::Grade& PhotoEditor::gradeOf(Recipe& recipe) const {
  const auto part = static_cast<std::size_t>(m_session->part);
  return m_session->part >= 0 && part < recipe.parts.size() ? recipe.parts[part].grade : recipe.grade;
}

const photo_edit::Part* PhotoEditor::partNow() const {
  const auto part = static_cast<std::size_t>(m_session->part);
  return m_session->part >= 0 && part < m_session->now.recipe.parts.size() ? &m_session->now.recipe.parts[part] : nullptr;
}

// Pressed on the chosen part's picture, it goes back to the whole photo.
void PhotoEditor::choosePart(int part) {
  const bool same = part >= 0 && part == m_session->part && m_session->picking == Picking::None;
  m_session->part = same ? -1 : part;
  m_session->picking = Picking::None;
  m_pointed = -1;
  if (partNow() != nullptr) {
    withEdges({});
  }
  kLog.debug("photo edit part {}", m_session->part + 1); // tests/e2e/files_photo_edit.sh
  syncControls();
}

void PhotoEditor::pick(Picking picking) {
  if (!live() || (picking == Picking::New && m_session->now.recipe.parts.size() >= photo_edit::kMostParts)) {
    return;
  }
  if (picking == Picking::New && !grading()) {
    show(Group::Light);
  }
  m_session->picking = picking;
  if (picking == Picking::New) {
    m_session->part = -1;
  }
  m_thing = nullptr;
  m_waiting = m_missed = m_unfilled = false;
  if (picking != Picking::None) {
    withEdges([this] {
      if (m_session->finder != nullptr) {
        m_session->finder->start(m_session->edges);
      }
      askThing();
    });
  }
  static constexpr std::array<std::string_view, 5> kNames{"none", "new", "more", "less", "remove"};
  kLog.debug("photo edit picking {}", kNames[static_cast<std::size_t>(picking)]); // tests/e2e/files_photo_parts.sh
  m_area->setCursorShape(picking == Picking::None ? CursorShape::Default : CursorShape::Crosshair);
  syncControls();
}

void PhotoEditor::withEdges(std::function<void()> then) {
  if (m_session->edges != nullptr) {
    if (then) {
      then();
    }
    return;
  }
  if (then) {
    m_onEdges.push_back(std::move(then));
  }
  if (std::exchange(m_makingEdges, true)) {
    return;
  }
  using Edges = std::shared_ptr<const photo_parts::Edges>;
  // The session outlives the editor, and so do the pixels it holds.
  BlockingPool::instance().run<Edges>(
      m_alive,
      [session = m_session, mended = m_session->mended] {
        const Picture& photo = mended != nullptr ? *mended : session->preview;
        return std::make_shared<const photo_parts::Edges>(photo_parts::guidePicture(photo.rgba.data(), sizeOf(photo)));
      },
      [this, mended = m_session->mended](Edges made) {
        m_makingEdges = false;
        if (mended != m_session->mended) {
          withEdges({}); // the photo has changed since
          return;
        }
        m_session->edges = std::move(made);
        m_autoLight.reset();
        for (const auto& waiting : std::exchange(m_onEdges, {})) {
          waiting();
        }
        syncControls();
      });
}

void PhotoEditor::everythingElse() {
  const auto* part = partNow();
  if (part == nullptr || m_taking || !live()) {
    return;
  }
  withEdges([this, mask = part->mask] {
    begin();
    Step next = m_session->now;
    if (partNow() != nullptr && partNow()->mask == mask) {
      next.recipe.parts[static_cast<std::size_t>(m_session->part)].mask = std::make_shared<const Mask>(photo_parts::everythingBut(*mask));
      change(std::move(next));
    }
    end();
  });
}

void PhotoEditor::removePart() {
  if (partNow() == nullptr) {
    return;
  }
  once([this](Step step) {
    step.recipe.parts.erase(step.recipe.parts.begin() + m_session->part);
    return step;
  });
  m_session->part = -1;
  m_session->picking = Picking::None;
  syncControls();
}

photo_edit::Point PhotoEditor::toUntouched(float x, float y) const {
  const Recipe& r = m_session->now.recipe;
  const auto p = photo_marks::turned({.x = x - m_photoRect.x - (m_photoRect.width / 2.0F), .y = y - m_photoRect.y - (m_photoRect.height / 2.0F)}, -r.degrees);
  return photo_parts::wayBack(r.turns, r.mirror)((p.x / m_photoRect.width) + 0.5F, (p.y / m_photoRect.height) + 0.5F);
}

bool PhotoEditor::onPhoto(float x, float y) const {
  const LayoutRect& c = m_cropRect;
  return c.width > 0.0F && x >= c.x && x < c.x + c.width && y >= c.y && y < c.y + c.height;
}

void PhotoEditor::hoverPart(float x, float y) {
  if (m_session->picking == Picking::None) {
    return;
  }
  if (!m_pointerIn || !onPhoto(x, y)) {
    if (std::exchange(m_thing, nullptr) != nullptr) {
      m_markedDirty = true;
    }
    refresh();
    return;
  }
  askThing();
  refresh(); // the brush's ring
}

void PhotoEditor::askThing() {
  const auto& finder = m_session->finder;
  if (finder == nullptr || m_asking || m_pressed || m_taking || m_waiting || m_session->picking == Picking::None || (m_session->edges == nullptr && !removing()) ||
      finder->state() != photo_parts::Finder::State::Ready || !m_pointerIn || !onPhoto(m_pointerX, m_pointerY)) {
    return;
  }
  const float x = m_pointerX;
  const float y = m_pointerY;
  if (m_thing != nullptr && std::hypot(x - m_thingX, y - m_thingY) < kStill) {
    return;
  }
  m_asking = true;
  const auto at = toUntouched(x, y);
  finder->find(at.x, at.y, [this, x, y, alive = std::weak_ptr<bool>(m_alive)](const MaskPtr& found) {
    if (alive.expired()) {
      return;
    }
    m_asking = false;
    if (m_waiting) {
      return; // a press took over
    }
    if (m_session->picking != Picking::None && m_pointerIn && !m_pressed) {
      // The finder looked at the photo before anything went.
      m_thing = found != nullptr && goneAlready(*found) ? nullptr : found;
      m_thingX = x;
      m_thingY = y;
      m_markedDirty = true;
      refresh();
      askThing(); // the pointer may have gone on
    }
  });
}

void PhotoEditor::pressPart(float x, float y) {
  if (m_taking || !onPhoto(x, y)) {
    return;
  }
  m_pressed = true;
  m_pressX = x;
  m_pressY = y;
  m_unfilled = false;
  if (std::exchange(m_missed, false)) {
    syncParts();
  }
}

void PhotoEditor::brush(float x, float y) {
  if (!m_pressed) {
    return;
  }
  if (m_session->edges == nullptr && !removing()) {
    m_early.push_back({.x = x, .y = y});
    return;
  }
  const Size size = photo_parts::maskSize(m_session->size);
  const float radius = brushNow() * m_scale / std::max(m_photoRect.width, m_photoRect.height) * static_cast<float>(std::max(size.width, size.height));
  const auto touch = [&](float px, float py) {
    const auto at = toUntouched(px, py);
    const float mx = at.x * static_cast<float>(size.width);
    const float my = at.y * static_cast<float>(size.height);
    // What is to go goes with its rim; a part ends at an edge.
    removing() ? photo_parts::round(*m_stroke, mx, my, radius) : photo_parts::dab(*m_stroke, m_session->edges->picture, mx, my, radius);
  };
  float fromX = m_panX;
  float fromY = m_panY;
  if (m_stroke == nullptr) {
    if (std::hypot(x - m_pressX, y - m_pressY) < kStill * m_scale) {
      return;
    }
    m_stroke = std::make_shared<Mask>(Mask{.width = size.width, .height = size.height,
                                           .cover = std::vector<std::uint8_t>(static_cast<std::size_t>(size.width) * static_cast<std::size_t>(size.height))});
    m_thing = nullptr;
    fromX = m_pressX;
    fromY = m_pressY;
    touch(fromX, fromY);
  }
  const float way = std::hypot(x - fromX, y - fromY);
  const int touches = std::max(1, static_cast<int>(std::ceil(way / (brushNow() * m_scale / 3.0F))));
  for (int i = 1; i <= touches; ++i) {
    const float t = static_cast<float>(i) / static_cast<float>(touches);
    touch(std::lerp(fromX, x, t), std::lerp(fromY, y, t));
  }
  m_panX = x;
  m_panY = y;
  m_markedDirty = true;
  refresh();
}

void PhotoEditor::endBrush() {
  if (!std::exchange(m_pressed, false)) {
    return;
  }
  if (m_session->edges == nullptr && !removing()) {
    // Quicker than the photo's edges are worked out: it counts once they are.
    withEdges([this, press = photo_edit::Point{.x = m_pressX, .y = m_pressY}, way = std::exchange(m_early, {}), picking = m_session->picking] {
      if (m_session->picking != picking) {
        return;
      }
      const auto now = std::make_tuple(m_pressed, m_pressX, m_pressY, std::exchange(m_early, {}));
      pressPart(press.x, press.y);
      for (const auto& p : way) {
        brush(p.x, p.y);
      }
      endBrush();
      std::tie(m_pressed, m_pressX, m_pressY, m_early) = now;
    });
    return;
  }
  if (m_stroke != nullptr && removing()) {
    takeOut(*std::exchange(m_stroke, nullptr));
    return;
  }
  if (m_stroke != nullptr) {
    take([stroke = std::exchange(m_stroke, nullptr), edges = m_session->edges] { return edges->snap.snapped(*stroke); });
    return;
  }
  if (removing()) {
    // On a place where something went: Try again and Bring back are for this one now.
    if (const int patch = patchAt(toUntouched(m_pressX, m_pressY)); patch >= 0 && m_thing == nullptr) {
      m_session->patch = patch;
      kLog.debug("photo edit place {}", patch + 1); // tests/e2e/files_photo_remove.sh
      syncControls();
      return;
    }
  }
  // One press: the thing under it.
  if (m_thing != nullptr && std::hypot(m_pressX - m_thingX, m_pressY - m_thingY) < kStill * m_scale) {
    take([thing = m_thing] { return *thing; });
    return;
  }
  const auto& finder = m_session->finder;
  using State = photo_parts::Finder::State;
  if (finder == nullptr || (finder->state() != State::Ready && finder->state() != State::Starting)) {
    // Without the finder a press is one touch of the brush.
    if (m_session->edges != nullptr || removing()) {
      m_pressed = true;
      m_pressX -= 2.0F * kStill * m_scale;
      brush(m_pressX + (2.0F * kStill * m_scale), m_pressY);
      endBrush();
    }
    return;
  }
  m_waiting = true;
  const auto at = toUntouched(m_pressX, m_pressY);
  finder->find(at.x, at.y, [this, alive = std::weak_ptr<bool>(m_alive)](const MaskPtr& found) {
    if (alive.expired() || !std::exchange(m_waiting, false)) {
      return;
    }
    m_asking = false;
    if (found != nullptr && !goneAlready(*found)) {
      take([found] { return *found; });
    } else {
      m_missed = true;
      kLog.debug("photo edit nothing found"); // tests/e2e/files_photo_parts.sh
    }
    syncParts();
  });
  syncParts();
}

void PhotoEditor::take(std::function<Mask()> found) {
  if (removing()) {
    m_thing = nullptr;
    takeOut(found());
    return;
  }
  if (m_session->edges == nullptr || m_taking) {
    return;
  }
  m_taking = true;
  struct Taken {
    MaskPtr mask;
    std::shared_ptr<const Cover> cover;
  };
  const auto* part = partNow();
  const auto picking = m_session->picking;
  const MaskPtr before = part != nullptr ? part->mask : nullptr;
  BlockingPool::instance().run<Taken>(
      m_alive,
      [found = std::move(found), picking, before, edges = m_session->edges]() -> Taken {
        Mask mask = found();
        if (before != nullptr && picking != Picking::New) {
          mask = picking == Picking::Add ? photo_parts::together(*before, mask) : photo_parts::without(*before, mask);
        }
        if (photo_parts::empty(mask)) {
          return {};
        }
        auto cover = std::make_shared<const Cover>(edges->enlarge, mask);
        return {.mask = std::make_shared<const Mask>(std::move(mask)), .cover = std::move(cover)};
      },
      [this, picking, before](const Taken& taken) {
        m_taking = false;
        m_thing = nullptr;
        m_markedDirty = true;
        if (taken.mask == nullptr || !live() || m_changing || m_session->picking != picking) {
          syncParts();
          return;
        }
        m_known.emplace_back(taken.mask, taken.cover);
        const auto* now = partNow();
        begin();
        Step next = m_session->now;
        if (picking == Picking::New) {
          next.recipe.parts.push_back({.mask = taken.mask, .grade = {}});
          // One press, and the sliders are its own.
          m_session->part = static_cast<int>(next.recipe.parts.size()) - 1;
          m_session->picking = Picking::None;
          m_area->setCursorShape(CursorShape::Default);
        } else if (now != nullptr && now->mask == before) {
          next.recipe.parts[static_cast<std::size_t>(m_session->part)].mask = taken.mask;
        }
        change(std::move(next));
        end();
        kLog.debug("photo edit part taken, {} in all, {:.3f} of the photo", m_session->now.recipe.parts.size(),
                   photo_parts::share(*taken.mask)); // tests/e2e/files_photo_parts.sh
        askThing();
      });
}

std::shared_ptr<const Cover> PhotoEditor::coverOf(const MaskPtr& mask) {
  const auto it = std::ranges::find(m_known, mask, &std::pair<MaskPtr, std::shared_ptr<const Cover>>::first);
  if (it != m_known.end()) {
    return it->second;
  }
  if (m_session->edges == nullptr) { // an edit opened again with its parts
    m_session->edges = std::make_shared<const photo_parts::Edges>(photo_parts::guidePicture(picture().rgba.data(), sizeOf(picture())));
  }
  return m_known.emplace_back(mask, std::make_shared<const Cover>(m_session->edges->enlarge, *mask)).second;
}

void PhotoEditor::syncParts() {
  if (m_partsBar == nullptr) {
    return;
  }
  const auto& finder = m_session->finder;
  const auto state = finder != nullptr ? finder->state() : photo_parts::Finder::State::None;
  m_partsBar->setVisible(grading() || removing());
  m_partsBar->show({.enabled = live(),
                    .chosen = partNow() != nullptr ? m_session->part : -1,
                    .parts = m_session->now.recipe.parts.size(),
                    .picking = m_session->picking,
                    .waiting = m_waiting,
                    .missed = m_missed,
                    .unfilled = m_unfilled,
                    .finder = state,
                    .percent = finder != nullptr ? static_cast<int>(finder->progress() * 100.0F) : 0,
                    .size = finder != nullptr ? finder->size() : std::string()});
  m_markedDirty = true;
  refresh();
}

// The textures of the parts, after the photo's own.
void PhotoEditor::paintParts(Renderer& renderer, bool fresh) {
  const Recipe& r = m_session->now.recipe;
  TextureManager& textures = renderer.textureManager();
  std::vector<MaskPtr> masks;
  std::ranges::transform(r.parts, std::back_inserter(masks), &photo_edit::Part::mask);
  if (fresh || masks != m_coversFor) {
    std::vector<const Cover*> covers;
    std::vector<std::shared_ptr<const Cover>> held;
    for (const MaskPtr& mask : masks) {
      covers.push_back(held.emplace_back(coverOf(mask)).get());
    }
    for (std::size_t i = 0; i < m_covers.size(); ++i) {
      const std::size_t first = i * 4;
      if (covers.size() <= first) {
        continue;
      }
      const auto pack = photo_parts::packed(m_turned, everything(), photo_parts::wayBack(r.turns, r.mirror),
                                            std::span(covers).subspan(first, std::min<std::size_t>(4, covers.size() - first)));
      textures.replace(m_covers[i], pack.rgba.data(), pack.width, pack.height, TextureDataFormat::Rgba, TextureFilter::Linear, true);
    }
    // Only the covers of the masks in use are kept: they are large.
    std::erase_if(m_known, [&](const auto& known) { return std::ranges::find(masks, known.first) == masks.end(); });
    m_coversFor = std::move(masks);
    m_sharpPainted = false;
  }
  const auto parts = m_before ? std::span<const photo_edit::Part>() : std::span<const photo_edit::Part>(r.parts);
  for (TextureShaderNode* picture : {m_outside, m_inside}) {
    photo_shader::setParts(*picture, parts, m_covers[0].id, m_covers[1].id);
  }
  syncMarked();
  photo_shader::setMarked(*m_inside, m_marked.id, resolveColorSpec(colorSpecFromRole(ColorRole::Accent), this), everything());
  paintThumbs(renderer);
}

// What is tinted on the photo: the thing under the pointer, the stroke, or the part whose picture is pointed at.
void PhotoEditor::syncMarked() {
  if (!m_markedDirty || m_renderer == nullptr) {
    return;
  }
  m_markedDirty = false;
  const auto& parts = m_session->now.recipe.parts;
  const auto picking = m_session->picking;
  const MaskPtr adds = m_stroke != nullptr ? MaskPtr(m_stroke) : m_thing;
  std::optional<Mask> shown;
  if (m_before) {
    // The photo as it was.
  } else if (picking == Picking::Remove) {
    shown = goingMask();
    if (adds != nullptr) {
      shown = shown ? photo_parts::together(*shown, *adds) : *adds;
    }
  } else if (picking == Picking::New && adds != nullptr) {
    shown = *adds;
  } else if ((picking == Picking::Add || picking == Picking::Take) && partNow() != nullptr) {
    const Mask& now = *partNow()->mask;
    shown = adds == nullptr ? now : picking == Picking::Add ? photo_parts::together(now, *adds) : photo_parts::without(now, *adds);
  } else if (m_pointed >= 0 && static_cast<std::size_t>(m_pointed) < parts.size()) {
    shown = *parts[static_cast<std::size_t>(m_pointed)].mask;
  }
  if (!shown) {
    if (m_marked.id != 0) {
      m_renderer->textureManager().unload(m_marked);
      m_marked = {};
    }
    return;
  }
  const Recipe& r = m_session->now.recipe;
  const Mask turned = r.turns == 0 && !r.mirror ? std::move(*shown) : photo_parts::turned(*shown, r.turns, r.mirror);
  m_renderer->textureManager().replace(m_marked, turned.cover.data(), turned.width, turned.height, TextureDataFormat::Alpha, TextureFilter::Linear, false);
}

// The round pictures of the parts, and the chosen one's own picture for the strips and tiles.
void PhotoEditor::paintThumbs(Renderer& renderer) {
  const Recipe& r = m_session->now.recipe;
  TextureManager& textures = renderer.textureManager();
  const auto* part = partNow();
  // Under the whole photo's light; a slider puts the part's own on it.
  std::vector<std::pair<MaskPtr, photo_edit::Grade>> wanted{{part != nullptr ? part->mask : nullptr, part != nullptr ? r.grade : photo_edit::Grade{}}};
  for (const auto& p : r.parts) {
    wanted.emplace_back(p.mask, m_changing && m_thumbsFor.size() == r.parts.size() + 1 ? m_thumbsFor[wanted.size()].second : p.grade);
  }
  const auto turn = std::pair{r.turns, r.mirror};
  const bool turnedOver = m_thumbsTurn != turn || (m_thumbsFor.empty());
  if (!turnedOver && wanted == m_thumbsFor) {
    return;
  }
  const auto lit = [&](const Mask& mask, int most, const photo_edit::Grade* own, bool dim) {
    const Bounds b = grown(photo_parts::turnedBounds(photo_parts::boundsOf(mask), r.turns, r.mirror), 0.04F);
    const Picture piece = cut(m_turned, b);
    Picture out = photo_edit::preview(piece.rgba.data(), sizeOf(piece), most);
    const auto light = photo_edit::light(r.grade);
    const auto part_ = own != nullptr ? std::optional(photo_edit::light(*own)) : std::nullopt;
    const Mask over = dim ? photo_parts::turned(mask, r.turns, r.mirror) : Mask{};
    photo_edit::applyLight(out.rgba.data(), out.rgba.data(), out.rgba.size() / 4, light);
    for (int y = 0; dim && y < out.height; ++y) {
      for (int x = 0; x < out.width; ++x) {
        std::uint8_t* p = out.rgba.data() + (((static_cast<std::size_t>(y) * static_cast<std::size_t>(out.width)) + static_cast<std::size_t>(x)) * 4);
        const auto cell = [](float from, float to, int i, int n, int side) {
          return std::clamp(static_cast<int>(std::lerp(from, to, (static_cast<float>(i) + 0.5F) / static_cast<float>(n)) * static_cast<float>(side)), 0, side - 1);
        };
        const float cover = static_cast<float>(over.cover[(static_cast<std::size_t>(cell(b.top, b.bottom, y, out.height, over.height)) * static_cast<std::size_t>(over.width)) +
                                                          static_cast<std::size_t>(cell(b.left, b.right, x, out.width, over.width))]) / 255.0F;
        std::array<std::uint8_t, 4> with{p[0], p[1], p[2], p[3]};
        if (part_) {
          photo_edit::applyLight(with.data(), with.data(), 1, *part_);
        }
        for (std::size_t c = 0; c < 3; ++c) {
          p[c] = static_cast<std::uint8_t>((static_cast<float>(with[c]) * cover) + ((128.0F + ((static_cast<float>(p[c]) - 128.0F) * 0.2F)) * (1.0F - cover)));
        }
      }
    }
    return out;
  };
  const auto load = [&](TextureHandle& texture, const Picture& p) {
    return !p.rgba.empty() && textures.replace(texture, p.rgba.data(), p.width, p.height, TextureDataFormat::Rgba, TextureFilter::Linear, true);
  };
  if (turnedOver || m_thumbsFor.empty() || wanted[0] != m_thumbsFor[0]) {
    const bool own = part != nullptr && load(m_ofPart, lit(*part->mask, kStripPx, nullptr, false));
    for (PhotoDial* dial : m_dials) {
      dial->setPicture(own ? m_ofPart : m_small, own ? TextureId{} : m_smallBeyond.id, m_session->top);
    }
    for (PhotoTile* tile : m_tiles) {
      if (std::ranges::none_of(m_drawTools, [tile](const ToolTile& t) { return t.tile == tile; })) {
        tile->setPicture(own ? m_ofPart : m_small);
      }
    }
  }
  for (std::size_t i = 0; i < r.parts.size() && i < m_thumbs.size(); ++i) {
    if (!turnedOver && i + 1 < m_thumbsFor.size() && wanted[i + 1] == m_thumbsFor[i + 1] && m_thumbsFor[0].second == wanted[0].second) {
      continue;
    }
    if (load(m_thumbs[i], lit(*r.parts[i].mask, kThumbPx, &wanted[i + 1].second, true))) {
      m_partsBar->setPicture(i, m_thumbs[i]);
    }
  }
  m_thumbsFor = std::move(wanted);
  m_thumbsTurn = turn;
}
