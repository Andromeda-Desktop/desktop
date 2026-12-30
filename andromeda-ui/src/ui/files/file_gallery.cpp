#include "ui/files/file_gallery.h"
#include "core/input/pointer_axis.h"


#include "core/deferred_call.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "render/core/thumbnail_service.h"
#include "render/scene/input_area.h"
#include "tokens/popover.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <format>
#include "core/input/input_codes.h"

namespace fs = std::filesystem;

namespace {
  constexpr Logger kLog("file-gallery");
  // The Gallery follows the scheme: window background stage, popover glass capsules with a stroke, label text.
  // Mockup .gcap 56 %, .ginfo 64 %: the wash under them is already blurred, so a see-through fill reads as glass.
  constexpr float kCapsuleAlpha = 0.56F;
  constexpr float kCardAlpha = 0.64F;
  ColorSpec role(ColorRole r) { return colorSpecFromRole(r); }
  constexpr float kAmbientOpacity = 0.56F;
  constexpr float kEditAmbientOpacity = 0.16F; // behind an edit the wash steps back: the crop is judged against it
  constexpr int kAmbientPx = 64; // DESIGN.md: the cached 64 px thumbnail, scaled up
  constexpr int kFilmPx = 96;
  constexpr int kPhotoMaxPx = 4096;
  constexpr std::size_t kFilmSide = 7; // neighbours shown on each side of the current photo
  constexpr auto kChromeIdle = std::chrono::seconds(2);

  const float& kCapsuleH = Tokens::spaceP40;
  const float& kFilmH = Tokens::spaceP64;
  const float& kFilmItemW = Tokens::spaceP32;
  const float& kFilmItemH = Tokens::spaceP48;
  const float& kEdge = Tokens::spaceP16;
  constexpr float kInfoW = 280.0F; // mockup .ginfo width, 4-grid
  constexpr float kMapH = 112.0F;   // mockup .gmap
  constexpr float kZoomStep = 1.25F; // per wheel step
  constexpr float kZoomMax = 8.0F;   // past 100 %: the photo's pixels get large
  constexpr int kZoomPx = 8192;      // decode size while zoomed: full resolution for most photos
  constexpr auto kDoubleClick = std::chrono::milliseconds(400);
  constexpr float kNavW = 96.0F;     // mockup .gnavi
  constexpr float kNavH = 72.0F;


  // A capsule with an input area over all of it.
  class Capsule final : public Flex {
  public:
    InputArea* area = nullptr;

  protected:
    void doLayout(Renderer& renderer) override {
      Flex::doLayout(renderer);
      placeArea();
    }
    void doArrange(Renderer& renderer, const LayoutRect& rect) override {
      Flex::doArrange(renderer, rect);
      placeArea();
    }

  private:
    void placeArea() {
      if (area != nullptr) {
        area->setPosition(0.0F, 0.0F);
        area->setSize(width(), height());
      }
    }
  };

  // Removes a flex's content; its fill node is a child too, outside the layout, and stays.
  void clearContent(Flex& flex) {
    std::vector<Node*> content;
    for (const auto& child : flex.children()) {
      if (child->participatesInLayout()) {
        content.push_back(child.get());
      }
    }
    for (Node* child : content) {
      (void)flex.removeChild(child);
    }
  }

  std::unique_ptr<Capsule> capsule(float s, float radius) {
    auto c = std::make_unique<Capsule>();
    c->setDirection(FlexDirection::Horizontal);
    c->setAlign(FlexAlign::Center);
    c->setFill(colorSpecFromRole(ColorRole::Popover, kCapsuleAlpha));
    c->setBorder(role(ColorRole::Stroke), std::max(1.0F, s / 2.0F));
    c->setRadius(radius);
    return c;
  }

  std::unique_ptr<Capsule> arrow(const char* glyph, float s, std::function<void()> onClick) {
    const float side = kCapsuleH * s;
    auto c = capsule(s, side / 2.0F);
    c->setJustify(FlexJustify::Center);
    c->setMinWidth(side);
    c->setMaxWidth(side);
    c->setMinHeight(side);
    c->setMaxHeight(side);
    c->addChild(ui::glyph({.glyph = std::string(glyph), .glyphSize = Tokens::sizeSymbol * s, .color = role(ColorRole::Label1)}));
    auto area = ui::inputArea({.participatesInLayout = false});
    area->setOnClick([onClick = std::move(onClick)](const InputArea::PointerData& data) {
      if (data.button == BTN_LEFT) {
        onClick();
      }
    });
    c->area = static_cast<InputArea*>(c->addChild(std::move(area)));
    return c;
  }
  // A 32 round button of the actions capsule; the "on" state fills it (mockup .gcap .gb.on).
  std::unique_ptr<Capsule> actionButton(const char* glyph, float s, Glyph** out,
                                        std::function<void(float sceneX, float sceneY)> onClick) {
    const float side = Tokens::spaceP32 * s;
    auto c = std::make_unique<Capsule>();
    c->setDirection(FlexDirection::Horizontal);
    c->setAlign(FlexAlign::Center);
    c->setJustify(FlexJustify::Center);
    c->setRadius(side / 2.0F);
    c->setMinWidth(side);
    c->setMaxWidth(side);
    c->setMinHeight(side);
    c->setMaxHeight(side);
    c->addChild(ui::glyph({.out = out, .glyph = std::string(glyph), .glyphSize = Tokens::sizeSymbol * s,
                           .color = role(ColorRole::Label1)}));
    auto area = ui::inputArea({.participatesInLayout = false});
    area->setOnClick([onClick = std::move(onClick)](const InputArea::PointerData& data) {
      if (data.button == BTN_LEFT) {
        onClick(data.sceneX, data.sceneY);
      }
    });
    c->area = static_cast<InputArea*>(c->addChild(std::move(area)));
    return c;
  }

  // Fixed decode sizes: a live resize must not start a decode (and a disk cache file) per frame.
  int photoBucket(float px) {
    for (const int bucket : {512, 1024, 2048, kPhotoMaxPx}) {
      if (px <= static_cast<float>(bucket)) {
        return bucket;
      }
    }
    return kPhotoMaxPx;
  }
} // namespace

FileGallery::FileGallery(float scale, ThumbnailService* thumbnails, AnimationManager& animations, Host host,
                         std::shared_ptr<State> state)
    : m_scale(scale), m_thumbs(thumbnails), m_host(std::move(host)), m_zoom(*this, [this] {
        placePhoto();
        if (zoomPercent() != m_shownPercent) {
          refresh(); // the zoom chip
        } else if (m_host.invalidate) {
          m_host.invalidate();
        }
      }), m_state(std::move(state)), m_animations(animations) {
  if (m_thumbs != nullptr) {
    m_thumbWake = m_thumbs->subscribePendingUpload([this] {
      if (visible()) {
        refresh();
      }
    });
  }
  const float s = scale;
  m_bg = static_cast<Box*>(addChild(ui::box({.fill = role(ColorRole::SolidRegular)})));
  m_ambientOld = static_cast<Image*>(addChild(std::make_unique<Image>()));
  m_ambientOld->setFit(ImageFit::Cover);
  m_ambientOld->setVisible(false);
  m_ambient = static_cast<Image*>(addChild(std::make_unique<Image>()));
  m_ambient->setFit(ImageFit::Cover);
  m_ambient->setOpacity(kAmbientOpacity);
  m_photoShadow = static_cast<Box*>(addChild(ui::box(
      {.fill = role(ColorRole::Shadow), .radius = Style::scaledRadius(Tokens::radiusR8, s), .visible = false})));
  m_photoShadow->setFill(colorSpecFromRole(ColorRole::Shadow, isResolvedLightTheme() ? 0.24F : 0.5F));
  m_photoShadow->setShadow(Tokens::spaceP64 * s, Tokens::spaceP24 * s);
  m_photo = static_cast<Image*>(addChild(std::make_unique<Image>()));
  m_photo->setFit(ImageFit::Contain);
  m_photo->setRadius(Style::scaledRadius(Tokens::radiusR8, s));
  // Under the capsules: a move anywhere brings the chrome back and restarts its idle time.
  auto hover = ui::inputArea({.participatesInLayout = false});
  hover->setOnEnter([this](const InputArea::PointerData&) { showChrome(); });
  hover->setOnMotion([this](const InputArea::PointerData& data) {
    showChrome();
    if (m_dragging) {
      m_zoom.drag(data.localX - m_pointerX, data.localY - m_pointerY);
    }
    m_pointerX = data.localX;
    m_pointerY = data.localY;
  });
  // Left presses zoom and pan the photo; a right press goes on to the stage (menus). An unused scroll goes on too.
  hover->setAcceptedButtons(InputArea::buttonMask(BTN_LEFT));
  hover->setAcceptedScrollDirections(InputArea::allScrollDirections());
  hover->setOnPress([this](const InputArea::PointerData& data) {
    if (data.button != BTN_LEFT) {
      return;
    }
    if (data.pressed) {
      m_pointerX = data.localX;
      m_pointerY = data.localY;
      const auto now = std::chrono::steady_clock::now();
      // Double-click: fit <-> 100 % at the pointer (mockup section 15).
      if (now - m_lastClickAt < kDoubleClick) {
        m_lastClickAt = {};
        m_wantHundred = !zoomed();
        m_hundredSteps = 1.0F;
        const float fit = m_zoom.fitScale();
        zoomPhoto(data.localX, data.localY, zoomed() ? fit : std::max(zoom100(), fit * kZoomStep));
        return;
      }
      m_lastClickAt = now;
      m_dragging = zoomed();
      if (m_dragging) {
        m_zoom.grab();
      }
      return;
    }
    if (m_dragging) {
      m_dragging = false;
      const ZoomPan::Box box = m_zoom.box();
      kLog.debug("gallery pan {} {}", std::lround(box.x), std::lround(box.y)); // tests/e2e/files_gallery.sh
      m_zoom.release();
    }
  });
  hover->setOnCancel([this] {
    if (m_dragging) {
      m_dragging = false;
      m_zoom.release();
    }
  });
  hover->setOnAxisHandler([this](const InputArea::PointerData& data) {
    const bool finger = data.axisSource == AxisSource::Finger;
    if (finger) {
      // A two-finger scroll pans a zoomed photo; at fit it is not ours.
      if (!zoomed()) {
        return false;
      }
      const float delta = -data.scrollDelta(1.0F);
      m_zoom.drag(data.axis == PointerAxis::Horizontal ? delta : 0.0F, data.axis == PointerAxis::Vertical ? delta : 0.0F);
      return true;
    }
    if (data.axis != PointerAxis::Vertical) {
      return false;
    }
    const float steps = data.axisLines != 0.0F ? data.axisLines : static_cast<float>(data.axisValue) / 10.0F;
    const float factor = std::pow(kZoomStep, -steps);
    if (m_wantHundred) {
      m_hundredSteps *= factor; // applied again on the true 100 % once the full decode tells the size
    }
    zoomPhoto(data.localX, data.localY, m_zoom.target() * factor);
    return true;
  });
  hover->setOnAxisStop([this](std::uint32_t axis) { return !m_dragging && m_zoom.releaseAxis(axis); });
  hover->setOnPinch([this](const InputArea::PinchData& data) {
    using Phase = InputArea::PinchData::Phase;
    if (data.phase == Phase::Begin) {
      m_pinching = canZoom();
      // The pinch now sets the zoom: a double-click's 100 % still waiting for the full decode no longer applies.
      m_wantHundred = false;
      m_hundredSteps = 1.0F;
      if (m_pinching) {
        m_zoom.pinchBegin();
      }
      return;
    }
    if (!m_pinching) {
      return;
    }
    const bool before = zoomed();
    if (data.phase == Phase::Update) {
      m_zoom.pinch(data.scale, data.localX, data.localY);
    } else {
      m_pinching = false;
      m_zoom.pinchEnd(data.cancelled, data.localX, data.localY);
      zoomPhoto(data.localX, data.localY, m_zoom.target());
    }
    if (before != zoomed()) {
      showChrome();
    }
  });
  m_hover = static_cast<InputArea*>(addChild(std::move(hover)));

  // Mockup .gcap: padding 0 4, a 32 back button, then place or name over "12 of 86 · date" (.gt: padding 0 8).
  auto title = capsule(s, kCapsuleH * s / 2.0F);
  title->setPadding(0.0F, Tokens::spaceP12 * s, 0.0F, Tokens::spaceP4 * s);
  title->setMinHeight(kCapsuleH * s);
  title->setMaxHeight(kCapsuleH * s);
  title->addChild(actionButton("chevron-left", s, nullptr, [this](float, float) {
    if (m_host.back) {
      m_host.back();
    }
  }));
  auto text = std::make_unique<Flex>();
  text->setDirection(FlexDirection::Vertical);
  text->setJustify(FlexJustify::Center);
  text->setPadding(0.0F, Tokens::spaceP8 * s);
  text->addChild(ui::label({.out = &m_name, .fontSize = Style::fontSizeBody * s, .fontWeight = FontWeight::SemiBold,
                             .color = role(ColorRole::Label1), .maxLines = 1, .ellipsize = TextEllipsize::Middle}));
  text->addChild(ui::label({.out = &m_position, .fontSize = Style::fontSizeCaption * s, .fontWeight = FontWeight::Medium,
                            .color = role(ColorRole::Label2), .maxLines = 1}));
  title->addChild(std::move(text));
  m_title = static_cast<Flex*>(addChild(std::move(title)));

  auto unshown = std::make_unique<Flex>();
  unshown->setDirection(FlexDirection::Vertical);
  unshown->setAlign(FlexAlign::Center);
  unshown->setGap(Tokens::spaceP12 * s);
  unshown->addChild(ui::glyph({.glyph = "photo", .glyphSize = Tokens::spaceP48 * s, .color = role(ColorRole::Label3)}));
  unshown->addChild(ui::label({.text = i18n::tr("desk.photo.unshown"), .fontSize = Style::fontSizeBody * s, .color = role(ColorRole::Label2)}));
  m_unshown = static_cast<Flex*>(addChild(std::move(unshown)));

  const auto step = [this](int delta) {
    if (m_items.empty()) {
      return;
    }
    const auto next = static_cast<std::ptrdiff_t>(m_current) + delta;
    if (next >= 0 && next < static_cast<std::ptrdiff_t>(m_items.size()) && m_host.select) {
      m_host.select(static_cast<std::size_t>(next));
    }
  };
  m_prev = static_cast<Flex*>(addChild(arrow("chevron-left", s, [step] { step(-1); })));
  m_next = static_cast<Flex*>(addChild(arrow("chevron-right", s, [step] { step(1); })));

  auto actions = capsule(s, kCapsuleH * s / 2.0F);
  actions->setGap(Tokens::spaceP2 * s);
  actions->setPadding(0.0F, Tokens::spaceP4 * s);
  actions->setMinHeight(kCapsuleH * s);
  actions->setMaxHeight(kCapsuleH * s);
  const auto act = [this](const char* id) {
    return [this, id](float x, float y) {
      kLog.debug("gallery action {}", id); // tests/e2e/files_gallery.sh
      if (m_host.action) {
        m_host.action(id, x, y);
      }
    };
  };
  const auto add = [&](const char* id, std::unique_ptr<Capsule> button) {
    Node* node = actions->addChild(std::move(button));
    m_actionIds.emplace_back(node, id);
    return static_cast<Flex*>(node);
  };
  add("favourite", actionButton("star", s, &m_starGlyph, act("favourite")));
  m_rotateButton = add("rotate", actionButton("rotate-clockwise", s, nullptr, act("rotate")));
  m_editButton = add("edit", actionButton("pencil", s, nullptr, act("edit")));
  m_phoneButton = add("phone", actionButton("device-mobile", s, nullptr, act("phone")));
  add("share", actionButton("share", s, nullptr, act("share")));
  m_infoButton = add("info", actionButton("info-circle", s, nullptr, [this](float, float) { toggleInfo(); }));
  add("more", actionButton("dots", s, nullptr, act("more")));
  m_actions = static_cast<Flex*>(addChild(std::move(actions)));

  // The Info card (mockup .ginfo): 280 wide, popover radius, 16 padding, 12 gap; filled by buildInfoCard.
  auto card = capsule(s, Style::scaledRadius(Tokens::componentPopoverRadius, s));
  card->setFill(colorSpecFromRole(ColorRole::Popover, kCardAlpha));
  card->setDirection(FlexDirection::Vertical);
  card->setAlign(FlexAlign::Stretch);
  card->setGap(Tokens::spaceP12 * s);
  card->setPadding(Tokens::spaceP16 * s, Tokens::spaceP16 * s);
  card->setMinWidth(kInfoW * s);
  card->setMaxWidth(kInfoW * s);
  card->setVisible(false);
  m_infoCard = static_cast<Flex*>(addChild(std::move(card)));

  auto film = capsule(s, Style::scaledRadius(Tokens::radiusR16, s));
  film->setGap(Tokens::spaceP4 * s);
  film->setPadding(Tokens::spaceP8 * s, Tokens::spaceP8 * s);
  film->setMinHeight(kFilmH * s);
  film->setMaxHeight(kFilmH * s);
  m_film = static_cast<Flex*>(addChild(std::move(film)));
  m_filmRing = static_cast<Box*>(addChild(ui::box({.radius = Style::scaledRadius(Tokens::radiusR8, s)})));
  m_filmRing->setBorder(role(ColorRole::Label1), Tokens::spaceP2 * s);
  m_filmRing->setZIndex(2);
  m_filmRing->setHitTestVisible(false);

  // While zoomed: the navigator bottom right (the whole photo, a frame for the view) and the zoom chip bottom left.
  m_navigator = static_cast<Image*>(addChild(std::make_unique<Image>()));
  m_navigator->setFit(ImageFit::Cover);
  m_navigator->setRadius(Style::scaledRadius(Tokens::radiusR8, s));
  m_navigator->setBorder(role(ColorRole::Stroke), std::max(1.0F, s / 2.0F));
  m_navigator->setHitTestVisible(false);
  m_navigatorFrame = static_cast<Box*>(addChild(ui::box({.radius = Tokens::spaceP2 * s})));
  m_navigatorFrame->setBorder(role(ColorRole::Label1), Tokens::spaceP2 * s);
  m_navigatorFrame->setHitTestVisible(false);
  auto chip = capsule(s, Tokens::spaceP32 * s / 2.0F);
  chip->setPadding(0.0F, Tokens::spaceP12 * s);
  chip->setMinHeight(Tokens::spaceP32 * s);
  chip->setMaxHeight(Tokens::spaceP32 * s);
  chip->setHitTestVisible(false);
  chip->addChild(ui::label({.out = &m_zoomLabel, .fontSize = Style::fontSizeCaption * s, .fontWeight = FontWeight::SemiBold,
                            .color = role(ColorRole::Label1), .maxLines = 1}));
  m_zoomChip = static_cast<Flex*>(addChild(std::move(chip)));

  // Scrubber (mockup .gscrub): play/pause, a progress capsule, "0:17 / 0:42". Progress only: the helper cannot seek.
  auto scrub = capsule(s, kCapsuleH * s / 2.0F);
  scrub->setGap(Tokens::spaceP12 * s);
  scrub->setPadding(0.0F, Tokens::spaceP16 * s);
  scrub->setMinHeight(kCapsuleH * s);
  scrub->setMaxHeight(kCapsuleH * s);
  auto play = actionButton("player-play", s, &m_scrubGlyph, [this](float, float) { togglePlay(); });
  scrub->addChild(std::move(play));
  auto track = ui::flex(FlexDirection::Horizontal, {.fill = role(ColorRole::Fill2), .radius = Tokens::spaceP2 * s,
                                                    .minHeight = Tokens::spaceP4 * s, .maxHeight = Tokens::spaceP4 * s,
                                                    .flexGrow = 1.0F});
  auto level = ui::box({.fill = role(ColorRole::Label1), .radius = Tokens::spaceP2 * s});
  level->setParticipatesInLayout(false);
  m_scrubLevel = static_cast<Box*>(track->addChild(std::move(level)));
  m_scrubTrack = static_cast<Flex*>(scrub->addChild(std::move(track)));
  scrub->addChild(ui::label({.out = &m_scrubTime, .text = std::string("0:00"), .fontSize = Style::fontSizeCaption * s,
                             .fontWeight = FontWeight::Medium, .color = role(ColorRole::Label1), .maxLines = 1}));
  scrub->setVisible(false);
  m_scrub = static_cast<Flex*>(addChild(std::move(scrub)));
  setClipChildren(true); // a zoomed photo is larger than the stage
  if (m_state != nullptr && !m_state->item.empty()) {
    m_zoom.setPlace(m_state->zoom);
    m_infoOpen = m_state->infoOpen;
    m_infoFor = m_state->infoFor;
    m_info = std::move(m_state->info);
    m_mapDirty = !m_info.mapBgra.empty();
    if (!m_info.name.empty()) {
      buildInfoCard();
    }
    m_videoActive = m_state->videoActive;
    m_scrubPlaying = m_state->scrubPlaying;
    m_scrubProgress = m_state->scrubProgress;
    m_scrubTime->setText(m_state->scrubTime);
    m_washPath = m_state->washPath;
    m_edit = m_state->edit;
    if (m_edit != nullptr) {
      buildEditor();
    }
    if (m_state->slideshowOn) {
      m_slideshowOn = false;
      togglePlay(); // restarts the slideshow timer on this node
    }
  }
}

float FileGallery::zoom100() const {
  return m_fitW > 0.0F && m_photoTexW > 0 ? static_cast<float>(m_photoTexW) / m_fitW : 1.0F;
}

// A playing video sits on its own subsurface at fit.
bool FileGallery::canZoom() const { return m_fitW > 0.0F && !currentIsVideo() && !m_videoActive; }

bool FileGallery::zoomed() const { return !m_zoom.fits() && m_zoom.target() > m_zoom.fitScale() * 1.001F; }

long FileGallery::zoomPercent() const { return std::lround(m_zoom.scale() / zoom100() * 100.0F); }

void FileGallery::zoomPhoto(float x, float y, float zoom) {
  if (!canZoom()) {
    return;
  }
  const bool before = zoomed();
  if (zoom > m_zoom.fitScale() * 1.001F) {
    m_zoom.zoomTo(zoom, x, y);
    kLog.debug("gallery zoom {}", std::lround(m_zoom.target() * 100.0F / zoom100())); // tests/e2e/files_gallery.sh
  } else {
    m_zoom.fit();
    kLog.debug("gallery zoom fit"); // tests/e2e/files_gallery.sh
  }
  if (before != zoomed()) {
    showChrome(); // the filmstrip leaves for the navigator, or comes back
  }
  refresh();
}

void FileGallery::resetZoom() {
  m_zoom.setPlace({.fits = true});
  m_wantHundred = false;
  m_pinching = false;
  m_dragging = false;
}

void FileGallery::placePhoto() {
  const ZoomPan::Box box = m_zoom.box();
  if (box.width <= 0.0F) {
    return;
  }
  // The photo grows out of what the chrome leaves free into the whole stage.
  const float fit = m_zoom.fitScale();
  const float grown = fit < 1.0F ? std::clamp((m_zoom.scale() - fit) / (1.0F - fit), 0.0F, 1.0F) : 1.0F;
  const float y = box.y + m_fitShift * (1.0F - grown);
  m_photo->setPosition(box.x, y);
  m_photo->setSize(box.width, box.height);
  m_photoShadow->setPosition(box.x, y + Tokens::spaceP24 * m_scale);
  m_photoShadow->setSize(box.width, box.height);
  placeVideo();
  const float fx0 = std::clamp(-box.x / box.width, 0.0F, 1.0F);
  const float fx1 = std::clamp((m_stageW - box.x) / box.width, 0.0F, 1.0F);
  const float fy0 = std::clamp(-y / box.height, 0.0F, 1.0F);
  const float fy1 = std::clamp((m_stageH - y) / box.height, 0.0F, 1.0F);
  m_navigatorFrame->setPosition(m_navigator->x() + fx0 * m_navigator->width(),
                                m_navigator->y() + fy0 * m_navigator->height());
  const float minFrame = Tokens::spaceP4 * m_scale;
  m_navigatorFrame->setSize(std::max(minFrame, (fx1 - fx0) * m_navigator->width()),
                            std::max(minFrame, (fy1 - fy0) * m_navigator->height()));
}

// The video subsurface covers the photo exactly; a video with no poster frame yet fits the free stage, keeping its own
// aspect. Its first placement starts it.
void FileGallery::placeVideo() {
  if (!m_videoActive || !m_host.placeVideo) {
    return;
  }
  const bool poster = m_photo->visible();
  const Node* on = poster ? static_cast<const Node*>(m_photo) : this;
  const LayoutRect local = poster ? LayoutRect{.width = m_photo->width(), .height = m_photo->height()} : m_free;
  float x0 = 0.0F;
  float y0 = 0.0F;
  float x1 = 0.0F;
  float y1 = 0.0F;
  Node::mapToScene(on, local.x, local.y, x0, y0);
  Node::mapToScene(on, local.x + local.width, local.y + local.height, x1, y1);
  const std::array<float, 4> rect{x0, y0, x1 - x0, y1 - y0};
  if (rect != m_videoRect) {
    m_videoRect = rect;
    m_host.placeVideo(rect);
  }
}

void FileGallery::showRoom(float room, float below) {
  const bool rtl = Style::rtl();
  const float left = rtl ? -room : 0.0F;
  const float right = rtl ? 0.0F : room;
  const float middle = (left + right) / 2.0F;
  const float half = below / 2.0F;
  const float out = std::max(0.0F, room);
  const float deeper = std::max(0.0F, below);
  setClipOutset(rtl ? out : 0.0F, rtl ? 0.0F : out, deeper);
  m_bg->setFrameSize(width() + out, height() + deeper);
  m_bg->setTranslation(rtl ? -out : 0.0F, 0.0F);
  m_title->setTranslation(left, 0.0F);
  m_prev->setTranslation(left, half);
  m_zoomChip->setTranslation(left, below);
  m_actions->setTranslation(right, 0.0F);
  m_infoCard->setTranslation(right, 0.0F);
  m_next->setTranslation(right, half);
  m_navigator->setTranslation(right, below);
  m_navigatorFrame->setTranslation(right, below);
  for (Node* n : {static_cast<Node*>(m_film), static_cast<Node*>(m_filmRing), static_cast<Node*>(m_scrub)}) {
    n->setTranslation(middle, below);
  }
  for (Node* n : {static_cast<Node*>(m_photo), static_cast<Node*>(m_photoShadow), static_cast<Node*>(m_ambient),
                  static_cast<Node*>(m_ambientOld)}) {
    n->setTranslation(middle, half);
  }
  if (m_editor != nullptr) {
    m_editor->setTranslation(middle, half);
  }
  const float wide = width() > 0.0F ? (width() + out) / width() : 1.0F;
  const float tall = height() > 0.0F ? (height() + deeper) / height() : 1.0F;
  m_ambient->setScale(wide, tall);
  m_ambientOld->setScale(wide, tall);
  float fits = 1.0F;
  if (!zoomed() && m_photoAspect > 0.0F && m_free.width > 0.0F) {
    const auto contain = [this](float freeWidth, float freeHeight) {
      return std::min(std::max(1.0F, freeWidth), std::max(1.0F, freeHeight) * m_photoAspect);
    };
    fits = contain(m_free.width + room, m_free.height + below) / contain(m_free.width, m_free.height);
  }
  m_photo->setScale(fits);
  m_photoShadow->setScale(fits);
  placeVideo();
}

FileGallery::~FileGallery() {
  *m_alive = false;
  m_slideshow.stop();
  // A rebuild replaces this node: the next one takes over (the video keeps playing on the host's subsurface).
  if (m_state != nullptr) {
    *m_state = State{.item = m_items.empty() ? fs::path() : m_items[m_current],
                     .zoom = m_zoom.place(),
                     .infoOpen = m_infoOpen,
                     // An answer still on its way is lost with this node: the next one asks again.
                     .infoFor = m_infoPending ? fs::path() : m_infoFor,
                     .info = std::move(m_info),
                     .videoActive = m_videoActive,
                     .scrubPlaying = m_scrubPlaying,
                     .scrubProgress = m_scrubProgress,
                     .scrubTime = std::string(m_scrubTime->text()),
                     .slideshowOn = m_slideshowOn,
                     .washPath = m_washPath,
                     .edit = m_edit};
  }
  m_animations.cancel(m_chromeAnim);
  m_animations.cancel(m_washAnim);
  releaseAll(m_held);
}

void FileGallery::showChrome() {
  driveChrome(1.0F);
  if (m_edit != nullptr) {
    m_hideTimer.stop(); // an editor's controls stay
    return;
  }
  m_hideTimer.start(kChromeIdle, [this] { driveChrome(0.0F); });
}

void FileGallery::toggleChrome() {
  if (m_edit != nullptr) {
    return;
  }
  if (m_chromeTarget > 0.5F) {
    m_hideTimer.stop();
    driveChrome(0.0F);
  } else {
    showChrome();
  }
}

void FileGallery::toggleInfo() {
  m_infoOpen = !m_infoOpen;
  kLog.debug("gallery info {}", m_infoOpen ? "shown" : "hidden"); // tests/e2e/files_gallery.sh
  showChrome();
  requestInfo();
  refresh();
}

void FileGallery::reloadInfo() {
  m_infoFor.clear();
  requestInfo();
}

void FileGallery::requestInfo() {
  if (!m_infoOpen || m_items.empty() || !m_host.info || m_infoFor == m_items[m_current]) {
    return;
  }
  m_infoFor = m_items[m_current];
  m_infoPending = true;
  const float s = m_scale;
  const int mapW = static_cast<int>(std::lround((kInfoW - Tokens::spaceP16 * 2.0F) * s));
  const int mapH = static_cast<int>(std::lround(kMapH * s));
  m_host.info(m_infoFor, mapW, mapH, [this, alive = std::weak_ptr<bool>(m_alive), path = m_infoFor](PhotoInfo info) {
    if (alive.expired() || path != m_infoFor) {
      return; // closed, or the user moved on to another photo
    }
    kLog.debug("gallery info for {} map {}", Private{path.filename().string()}, Private{info.mapBgra.empty() ? "none" : info.place});
    m_info = std::move(info);
    m_infoPending = false;
    m_mapDirty = true;
    buildInfoCard();
    refresh();
  });
}

void FileGallery::buildInfoCard() {
  clearContent(*m_infoCard);
  m_map = nullptr;
  m_originalPicture = nullptr;
  const float s = m_scale;
  auto head = ui::flex(FlexDirection::Vertical, {.align = FlexAlign::Start});
  head->addChild(ui::label({.text = m_info.name, .fontSize = Style::fontSizeTitle * s, .fontWeight = FontWeight::SemiBold,
                            .color = role(ColorRole::Label1), .maxLines = 2, .ellipsize = TextEllipsize::Middle}));
  head->addChild(ui::label({.text = m_info.kind, .fontSize = Style::fontSizeCaption * s, .color = role(ColorRole::Label2),
                            .maxLines = 1}));
  m_infoCard->addChild(std::move(head));
  if (!m_info.chips.empty()) {
    // A set width: the card's measure gives a stretched row no width, so it would count the chips as one line.
    auto chips = ui::flex(FlexDirection::Horizontal,
                          {.wrap = true, .gap = Tokens::spaceP4 * s, .width = (kInfoW - 2.0F * Tokens::spaceP16) * s});
    for (const std::string& chip : m_info.chips) {
      auto c = ui::flex(FlexDirection::Horizontal,
                        {.align = FlexAlign::Center, .paddingV = 0.0F, .paddingH = Tokens::spaceP8 * s,
                         .fill = role(ColorRole::Fill1), .radius = Tokens::spaceP24 * s / 2.0F,
                         .minHeight = Tokens::spaceP24 * s});
      c->addChild(ui::label({.text = chip, .fontSize = Style::fontSizeCaption * s, .color = role(ColorRole::Label1),
                             .maxLines = 1}));
      chips->addChild(std::move(c));
    }
    m_infoCard->addChild(std::move(chips));
  }
  if (!m_info.mapBgra.empty()) {
    // A fixed 112 slot; the map image fills it in doLayout (an Image has no size of its own until uploaded).
    auto slot = ui::flex(FlexDirection::Horizontal, {.minHeight = kMapH * s, .maxHeight = kMapH * s});
    auto map = std::make_unique<Image>();
    map->setRadius(Style::scaledRadius(Tokens::radiusR12, s));
    map->setFit(ImageFit::Cover);
    map->setParticipatesInLayout(false);
    m_map = static_cast<Image*>(slot->addChild(std::move(map)));
    m_infoCard->addChild(std::move(slot));
    m_infoCard->addChild(ui::label({.text = m_info.place, .fontSize = Style::fontSizeCaption * s,
                                    .fontWeight = FontWeight::SemiBold, .color = role(ColorRole::Label1), .maxLines = 1}));
  }
  for (const auto& [key, value] : m_info.rows) {
    auto row = ui::flex(FlexDirection::Horizontal, {.justify = FlexJustify::SpaceBetween, .gap = Tokens::spaceP12 * s});
    row->addChild(ui::label({.text = key, .fontSize = Style::fontSizeCaption * s, .color = role(ColorRole::Label2),
                             .maxLines = 1}));
    row->addChild(ui::label({.text = value, .fontSize = Style::fontSizeCaption * s, .color = role(ColorRole::Label1),
                             .maxLines = 1, .ellipsize = TextEllipsize::Middle}));
    m_infoCard->addChild(std::move(row));
  }
  if (!m_info.original.empty()) {
    // An edited photo: a small look at its untouched file, and the way back to it.
    const float side = Tokens::spaceP48 * s;
    auto kept = ui::flex(FlexDirection::Horizontal, {.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s});
    auto slot = ui::flex(FlexDirection::Horizontal, {.minWidth = side, .minHeight = side, .maxWidth = side, .maxHeight = side});
    auto picture = std::make_unique<Image>();
    picture->setRadius(Style::scaledRadius(Tokens::radiusR8, s));
    picture->setFit(ImageFit::Cover);
    picture->setParticipatesInLayout(false);
    m_originalPicture = static_cast<Image*>(slot->addChild(std::move(picture)));
    kept->addChild(std::move(slot));
    auto text = ui::flex(FlexDirection::Vertical, {.align = FlexAlign::Start, .gap = Tokens::spaceP4 * s});
    text->addChild(ui::label({.text = i18n::tr("desk.photo.original-kept"), .fontSize = Style::fontSizeCaption * s,
                              .fontWeight = FontWeight::SemiBold, .color = role(ColorRole::Label1), .maxLines = 1}));
    text->addChild(ui::button({.text = i18n::tr("desk.photo.to-original"), .fontSize = Style::fontSizeCaption * s,
                               .variant = ButtonVariant::Tonal, .minHeight = Tokens::spaceP24 * s, .maxHeight = Tokens::spaceP24 * s,
                               .paddingV = 0.0F, .paddingH = Tokens::spaceP12 * s, .radius = Tokens::spaceP12 * s,
                               .onClick = [this] {
                                 kLog.debug("gallery action original"); // tests/e2e/files_photo_edit.sh
                                 if (m_host.action) {
                                   m_host.action("original", 0.0F, 0.0F);
                                 }
                               }}));
    kept->addChild(std::move(text));
    m_infoCard->addChild(std::move(kept));
  }
}

void FileGallery::buildEditor() {
  auto editor = std::make_unique<PhotoEditor>(m_scale, PhotoEditor::Host{.invalidate = m_host.invalidate,
                                                                          .ask = [this](PhotoEditor::Ask ask) {
                                                                            if (m_host.photoEdit) {
                                                                              m_host.photoEdit(m_edit, ask);
                                                                            }
                                                                          },
                                                                          .menu = m_host.menu,
                                                                          .focus = m_host.focus}, m_edit);
  editor->setParticipatesInLayout(false);
  editor->setZIndex(3);
  m_editor = static_cast<PhotoEditor*>(addChild(std::move(editor)));
}

void FileGallery::beginEdit(std::shared_ptr<PhotoEditor::Session> session) {
  if (m_edit != nullptr || m_items.empty() || session == nullptr || session->path != m_items[m_current]) {
    return;
  }
  stopVideo();
  m_slideshowOn = false;
  m_slideshow.stop();
  m_hideTimer.stop();
  m_infoOpen = false;
  resetZoom();
  driveChrome(1.0F);
  m_edit = std::move(session);
  buildEditor();
  kLog.debug("gallery edit {}", Private{m_edit->path.filename().string()}); // tests/e2e/files_photo_edit.sh
  refresh();
}

void FileGallery::syncEdit() {
  if (m_editor != nullptr) {
    m_editor->sync();
    refresh();
  }
}

void FileGallery::endEdit() {
  if (m_edit == nullptr) {
    return;
  }
  m_edit.reset();
  // An answer to the editor's own button may be what runs: the node goes after it.
  if (Node* editor = std::exchange(m_editor, nullptr); editor != nullptr) {
    editor->setVisible(false);
    editor->setHitTestVisible(false);
    DeferredCall::callLater([this, editor, alive = std::weak_ptr<bool>(m_alive)] {
      if (!alive.expired()) {
        (void)removeChild(editor);
      }
    });
  }
  m_infoFor.clear(); // an edit changes what the card says
  kLog.debug("gallery edit ended"); // tests/e2e/files_photo_edit.sh
  showChrome();
  refresh();
}

void FileGallery::dropEdit() {
  if (const auto session = m_edit; session != nullptr && m_host.photoEdit && !session->busy) {
    m_host.photoEdit(session, PhotoEditor::Ask::Cancel);
  }
  endEdit();
}

float FileGallery::bottomControl() const {
  return m_items.empty() ? 0.0F : m_editor != nullptr ? m_editor->barTop() : (kFilmH + kEdge) * m_scale;
}

bool FileGallery::editKey(const KeyboardEvent& event) { return m_editor != nullptr && m_editor->onKey(event); }

void FileGallery::enter(std::shared_ptr<State> state) {
  dropEdit();
  m_state = std::move(state);
  resetZoom();
  m_infoOpen = false;
  m_videoActive = false;
  m_videoRect = {};
  m_slideshowOn = false;
  m_slideshow.stop();
  m_items.clear(); // the next sync counts as a new photo: its motion plays, its timings log
  m_itemInfo.clear();
  refresh();
}

void FileGallery::stopVideo() {
  m_motion.cancel();
  if (m_videoActive) {
    m_videoActive = false;
    m_videoRect = {};
    if (m_host.stopVideo) {
      m_host.stopVideo();
    }
  }
}

void FileGallery::startMotion() {
  if (m_items.empty() || !m_host.playVideo) {
    return;
  }
  const ItemInfo& item = m_itemInfo[m_current];
  const fs::path photo = m_items[m_current];
  if (!item.motionVideo.empty()) {
    m_videoActive = true;
    m_videoRect = {}; // placed by the next layout
    m_host.playVideo(item.motionVideo, false, m_videoRect);
    refresh();
    return;
  }
  if (!m_host.motionVideo) {
    return;
  }
  const LatestRequest::Ticket motionTicket = m_motion.begin();
  m_host.motionVideo(photo, [this, alive = std::weak_ptr<bool>(m_alive), motionTicket, photo](fs::path video) {
    if (alive.expired() || !m_motion.current(motionTicket) || video.empty() || m_items.empty() ||
        m_items[m_current] != photo) {
      return;
    }
    m_videoActive = true;
    m_videoRect = {};
    m_host.playVideo(video, false, m_videoRect);
    refresh();
  });
}

void FileGallery::togglePlay() {
  if (m_items.empty()) {
    return;
  }
  if (currentIsVideo()) {
    if (!m_videoActive) {
      if (m_host.playVideo) {
        m_videoActive = true;
        m_videoRect = {};
        m_host.playVideo(m_items[m_current], true, m_videoRect);
      }
    } else if (m_host.toggleVideo) {
      m_host.toggleVideo();
    }
    refresh();
    return;
  }
  // Photos: a slideshow, one photo every 3 s, until Space again or the last photo.
  m_slideshowOn = !m_slideshowOn;
  kLog.debug("gallery slideshow {}", m_slideshowOn ? "on" : "off"); // tests/e2e/files_gallery.sh
  if (!m_slideshowOn) {
    m_slideshow.stop();
    return;
  }
  m_slideshow.startRepeating(std::chrono::seconds(3), [this] {
    if (m_current + 1 >= m_items.size() || !m_host.select) {
      m_slideshowOn = false;
      m_slideshow.stop();
      return;
    }
    m_host.select(m_current + 1);
  });
}

void FileGallery::setVideoProgress(bool playing, float progress, const std::string& time) {
  m_scrubPlaying = playing;
  m_scrubProgress = progress;
  m_scrubTime->setText(time);
  refresh();
}

void FileGallery::videoEnded() {
  m_videoActive = false;
  m_videoRect = {};
  m_scrubPlaying = false;
  refresh();
}

void FileGallery::appendGeometry(std::string& out) const {
  if (visible() && m_editor != nullptr) {
    m_editor->appendGeometry(out);
    return;
  }
  if (!visible() || !m_actions->visible()) {
    return;
  }
  for (const auto& [node, id] : m_actionIds) {
    if (node->visible()) {
      float x = 0.0F;
      float y = 0.0F;
      Node::mapToScene(node, node->width() / 2.0F, node->height() / 2.0F, x, y);
      out += std::format("gallery-action {} {} {}\n", id, static_cast<int>(x), static_cast<int>(y));
    }
  }
}

void FileGallery::refresh() {
  markLayoutDirty();
  if (m_host.invalidate) {
    m_host.invalidate();
  }
}

void FileGallery::driveChrome(float target) {
  if (target == m_chromeTarget) {
    return;
  }
  m_chromeTarget = target;
  kLog.debug("gallery chrome {}", target > 0.5F ? "shown" : "hidden"); // tests/e2e/files_gallery.sh
  // spring.follow: the photo grows into the space the capsules free (DESIGN.md "Files v2 immersive Gallery").
  m_chromeAnim = m_animations.drive(m_chromeAnim, m_chrome, target, Style::spring(Tokens::springFollow), [this](float v) {
    m_chrome = v;
    markLayoutDirty();
    if (m_host.invalidate) {
      m_host.invalidate();
    }
  }, {}, this);
  // The spring ticks on frames; from the idle timer nothing else asks for one.
  markLayoutDirty();
  if (m_host.invalidate) {
    m_host.invalidate();
  }
}

void FileGallery::setItems(std::vector<fs::path> items, std::size_t current, std::vector<ItemInfo> info) {
  // A fresh node after a rebuild: the state's photo counts as shown, so its zoom, card and video carry over.
  const fs::path before = !m_items.empty() ? m_items[m_current] : m_state != nullptr ? m_state->item : fs::path();
  m_items = std::move(items);
  m_itemInfo = std::move(info);
  m_itemInfo.resize(m_items.size());
  m_current = m_items.empty() ? 0 : std::min(current, m_items.size() - 1);
  if (m_items.empty() || m_items[m_current] != before) {
    if (m_edit != nullptr && (m_items.empty() || m_items[m_current] != m_edit->path)) {
      dropEdit();
    }
    resetZoom(); // another photo opens at fit
    m_shownAt = std::chrono::steady_clock::now();
    m_loggedThumb = m_loggedFull = false;
    stopVideo();
    m_scrubProgress = 0.0F;
    m_scrubPlaying = false;
    m_scrubTime->setText("0:00");
    if (!m_items.empty() && m_itemInfo[m_current].motion) {
      startMotion(); // a motion photo plays once on open, muted (mockup section 15)
    }
  }
  m_filmDirty = true; // the filmstrip window moves with the current photo
  showChrome();
  requestInfo();
  markLayoutDirty();
  if (m_host.invalidate) {
    m_host.invalidate();
  }
}

void FileGallery::hold(const std::string& path, int px, std::vector<Held>& next, bool now) {
  if (m_thumbs == nullptr) {
    return;
  }
  (void)m_thumbs->acquire(path, px, now ? ThumbnailService::Priority::Now : ThumbnailService::Priority::Visible);
  next.push_back({.path = path, .px = px});
}

void FileGallery::releaseAll(std::vector<Held>& held) {
  if (m_thumbs != nullptr) {
    for (const Held& h : held) {
      m_thumbs->release(h.path, h.px);
    }
  }
  held.clear();
}

void FileGallery::rebuildFilm() {
  clearContent(*m_film);
  m_filmImages.clear();
  m_filmIndex.clear();
  const float s = m_scale;
  const std::size_t first = m_current > kFilmSide ? m_current - kFilmSide : 0;
  const std::size_t last = std::min(m_items.size(), m_current + kFilmSide + 1);
  for (std::size_t i = first; i < last; ++i) {
    if (i > first && m_itemInfo[i].day != m_itemInfo[i - 1].day) {
      // A new day (mockup .film b): a 1 x 32 hairline with 4 px on each side.
      auto divider = ui::box({.fill = role(ColorRole::Separator), .width = std::max(1.0F, s), .height = Tokens::spaceP32 * s});
      m_film->addChild(std::move(divider));
    }
    auto cell = std::make_unique<Capsule>();
    const float w = (i == m_current ? m_filmCurrentW : kFilmItemW) * s; // the current one settles at its aspect in layout
    cell->setMinWidth(w);
    cell->setMaxWidth(w);
    cell->setMinHeight(kFilmItemH * s);
    cell->setMaxHeight(kFilmItemH * s);
    auto image = std::make_unique<Image>();
    image->setFit(ImageFit::Cover);
    image->setRadius(Style::scaledRadius(Tokens::radiusR8, s));
    image->setSize(w, kFilmItemH * s);
    image->setOpacity(i == m_current ? 1.0F : 0.72F);
    m_filmImages.push_back(static_cast<Image*>(cell->addChild(std::move(image))));
    m_filmIndex.push_back(i);
    if (m_itemInfo[i].motion) {
      // Mockup .film .vm: a 6 px white dot at the bottom left marks a motion photo.
      const float dot = 6.0F * s;
      auto mark = ui::box({.radius = dot / 2.0F});
      mark->setFill(Color{1.0F, 1.0F, 1.0F, 1.0F}); // white on every scheme, as the mockup's ring
      mark->setParticipatesInLayout(false);
      mark->setPosition(Tokens::spaceP2 * s, kFilmItemH * s - Tokens::spaceP2 * s - dot);
      mark->setSize(dot, dot);
      mark->setZIndex(1);
      cell->addChild(std::move(mark));
    }
    auto area = ui::inputArea({.participatesInLayout = false});
    area->setOnClick([this, i](const InputArea::PointerData& data) {
      if (data.button == BTN_LEFT && m_host.select) {
        m_host.select(i);
      }
    });
    if (i == m_current && m_itemInfo[i].motion) {
      // Hovering the current motion photo's cell plays its motion again (mockup: "on hover over the dot").
      area->setOnEnter([this](const InputArea::PointerData&) {
        if (!m_videoActive) {
          startMotion();
        }
      });
    }
    cell->area = static_cast<InputArea*>(cell->addChild(std::move(area)));
    m_film->addChild(std::move(cell));
  }
  m_filmDirty = false;
}

void FileGallery::doArrange(Renderer& renderer, const LayoutRect& rect) {
  setPosition(rect.x, rect.y);
  setSize(rect.width, rect.height);
  doLayout(renderer);
}

void FileGallery::doLayout(Renderer& renderer) {
  const float s = m_scale;
  const float w = width();
  const float h = height();
  m_bg->setSize(w, h);
  m_hover->setPosition(0.0F, 0.0F);
  m_hover->setSize(w, h);
  if (m_filmDirty) {
    rebuildFilm();
  }
  const bool any = !m_items.empty();
  // While a photo is edited, the editor stands on the stage in place of the Gallery's own controls.
  const bool editing = any && m_edit != nullptr;
  m_hover->setVisible(!editing);
  // Hidden chrome takes no input: a click on the photo where a capsule was must not pick a neighbour.
  const bool chrome = m_chrome > 0.01F && !editing;
  // Zoomed, the navigator and the zoom chip take the filmstrip's and the arrows' place (mockup section 15 right).
  const bool zoomed = this->zoomed();
  // Until the way back to fit ends, the photo is still larger than its stage-size decode.
  const bool enlarged = zoomed || m_zoom.scale() > m_zoom.fitScale() * 1.01F;
  for (Node* n : {static_cast<Node*>(m_title), static_cast<Node*>(m_actions), static_cast<Node*>(m_film),
                  static_cast<Node*>(m_filmRing), static_cast<Node*>(m_prev), static_cast<Node*>(m_next),
                  static_cast<Node*>(m_navigator), static_cast<Node*>(m_navigatorFrame), static_cast<Node*>(m_zoomChip)}) {
    n->setOpacity(m_chrome);
  }
  for (Node* n : {static_cast<Node*>(m_title), static_cast<Node*>(m_actions)}) {
    n->setVisible(any && chrome);
  }
  // A video shows its scrubber in the filmstrip's place (mockup section 15 middle).
  const bool video = any && currentIsVideo();
  m_film->setVisible(any && chrome && !zoomed && !video);
  m_filmRing->setVisible(any && chrome && !zoomed && !video);
  m_scrub->setVisible(video && chrome);
  m_scrub->setOpacity(m_chrome);
  m_prev->setVisible(any && chrome && !zoomed && m_current > 0);
  m_next->setVisible(any && chrome && !zoomed && m_current + 1 < m_items.size());
  m_navigator->setVisible(false);
  m_navigatorFrame->setVisible(false);
  m_zoomChip->setVisible(false);
  if (!any) {
    m_photo->setVisible(false);
    m_photoShadow->setVisible(false);
    m_ambient->setVisible(false);
    m_unshown->setVisible(false);
    releaseAll(m_held);
    return;
  }

  // Textures: the photo at the stage size, its 64 px wash, the filmstrip crops; the old holds go after the new ones.
  std::vector<Held> next;
  const std::string current = m_items[m_current].string();
  const int photoPx = photoBucket(std::ceil(std::max(w, h) * renderer.renderScale()));
  hold(current, photoPx, next, true);
  if (enlarged) {
    hold(current, kZoomPx, next, true); // full resolution while zoomed; the stage-size one shows until it is ready
  }
  hold(current, kAmbientPx, next);
  hold(current, kFilmPx, next, true); // the stand-in while the stage size decodes
  if (!m_oldWashPath.empty()) {
    hold(m_oldWashPath, kAmbientPx, next); // until the cross-fade ends
  }
  for (std::size_t k = 0; k < m_filmIndex.size(); ++k) {
    hold(m_items[m_filmIndex[k]].string(), kFilmPx, next);
  }
  if (m_originalPicture != nullptr && !m_info.original.empty()) {
    hold(m_info.original.string(), kFilmPx, next);
  }
  releaseAll(m_held);
  m_held = std::move(next);

  const auto texture = [this](const std::string& path, int px) {
    return m_thumbs != nullptr ? m_thumbs->peek(path, px) : TextureHandle{};
  };
  TextureHandle photo = texture(current, photoPx);
  if (photo.id != 0) {
    const float aspect = static_cast<float>(photo.width) / static_cast<float>(std::max(1, photo.height));
    // A new aspect (another photo, or this one turned) changes the fit, which zoom multiplies: start again at fit.
    if (std::abs(aspect - m_photoAspect) > 0.01F) {
      m_photoAspect = aspect;
      m_photoTexW = photo.width;
      resetZoom();
      if (zoomed) {
        showChrome(); // the navigator leaves for the filmstrip, as a zoom back to fit does
      }
      kLog.debug("gallery photo aspect {:.2f}", aspect); // tests/e2e/files_gallery.sh
    }
  }
  if (const TextureHandle full = enlarged ? texture(current, kZoomPx) : TextureHandle{}; full.id != 0) {
    photo = full;
    m_photoTexW = full.width;
    if (m_wantHundred) {
      // The full decode gave the real size: the double-click goes on to true 100 %.
      m_wantHundred = false;
      m_zoom.setLimits(m_zoom.fitScale(), std::max(kZoomMax, zoom100()));
      zoomPhoto(m_pointerX, m_pointerY, std::max(zoom100(), m_zoom.fitScale() * kZoomStep) * m_hundredSteps);
      m_hundredSteps = 1.0F;
    }
  } else if (photo.id != 0 && m_photoTexW < photo.width) {
    m_photoTexW = photo.width; // until the full decode tells the real size
  }
  // The filmstrip already shows this photo's 96 px crop: it stands in for the wash and the photo until their own
  // decodes land, so a large photo never opens on an empty stage.
  const TextureHandle film = texture(current, kFilmPx);
  TextureHandle wash = texture(current, kAmbientPx);
  if (wash.id == 0) {
    wash = film;
  }
  if (photo.id == 0) {
    photo = wash; // the cached small one at once, the full size swaps in (DESIGN.md speed)
  }

  const float inset = Tokens::spaceP64 * s;
  const auto mix = [this](float hidden, float shown) { return hidden + (shown - hidden) * m_chrome; };
  if (wash.id != 0 && m_washPath != current) {
    // A new photo: its wash fades in over the old one (DESIGN.md: 300 ms cross-fade, no extra decode).
    m_oldWashPath = m_washPath;
    m_washPath = current;
    m_washFade = m_oldWashPath.empty() ? 1.0F : 0.0F;
    if (!m_oldWashPath.empty()) {
      m_washAnim = m_animations.drive(m_washAnim, 0.0F, 1.0F, Style::spring(Tokens::springFade), [this](float v) {
        m_washFade = std::clamp(v, 0.0F, 1.0F);
        refresh();
      }, [this] {
        m_washAnim = 0;
        m_oldWashPath.clear();
        refresh();
      }, this);
    }
  }
  const float ambient = editing ? kEditAmbientOpacity : kAmbientOpacity;
  m_ambient->setVisible(wash.id != 0);
  if (wash.id != 0) {
    m_ambient->setExternalTexture(renderer, wash);
    m_ambient->setOpacity(ambient * m_washFade);
    m_ambient->setPosition(-inset, -inset);
    m_ambient->setSize(w + inset + inset, h + inset + inset);
    m_ambient->layout(renderer);
  }
  const TextureHandle oldWash = m_oldWashPath.empty() ? TextureHandle{} : texture(m_oldWashPath, kAmbientPx);
  m_ambientOld->setVisible(oldWash.id != 0 && m_washFade < 1.0F);
  if (m_ambientOld->visible()) {
    m_ambientOld->setExternalTexture(renderer, oldWash);
    // Under the new wash (alpha a·f) the old one keeps the total coverage at a, so the stage shows no dip mid-fade:
    // 1 - (1 - a·f)(1 - o) = a  =>  o = a(1 - f) / (1 - a·f).
    const float newAlpha = ambient * m_washFade;
    m_ambientOld->setOpacity(ambient * (1.0F - m_washFade) / std::max(1e-3F, 1.0F - newAlpha));
    m_ambientOld->setPosition(-inset, -inset);
    m_ambientOld->setSize(w + inset + inset, h + inset + inset);
    m_ambientOld->layout(renderer);
  }
  // Speed budgets (DESIGN.md "Files v2" Gallery): next photo <= 16 ms from its cached thumbnail, full size <= 150 ms.
  const auto sinceAsked = [this] {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - m_shownAt).count();
  };
  if (!m_loggedThumb && photo.id != 0) {
    m_loggedThumb = true;
    kLog.debug("gallery photo shown in {:.1f} ms", sinceAsked());
  }
  if (!m_loggedFull && texture(current, photoPx).id != 0) {
    m_loggedFull = true;
    kLog.debug("gallery photo full size in {:.1f} ms", sinceAsked());
  }
  const LayoutRect stage = PhotoEditor::stage(w, h, s);
  const float side = editing ? stage.x : mix(kEdge * s, inset);
  // Mockup .photo top 96: the title row plus a 40 gap.
  const float top = editing ? stage.y : mix(kEdge * s, (kEdge + kCapsuleH + Tokens::spaceP40) * s);
  const float bottom = editing ? h - stage.y - stage.height : mix(kEdge * s, (kFilmH + kEdge + kEdge) * s);
  // The open Info card takes the right edge: the photo centres in what is left (mockup section 15).
  const float card = m_infoOpen ? (kInfoW + kEdge) * s : 0.0F;
  const float availW = std::max(1.0F, w - side - side - card);
  const float availH = std::max(1.0F, h - top - bottom);
  // The editor draws the photo itself once it has the pixels.
  const bool own = photo.id != 0 && !(editing && m_edit->ready);
  m_photo->setVisible(own);
  m_photoShadow->setVisible(own);
  m_free = {.x = side, .y = top, .width = availW, .height = availH};
  if (photo.id == 0) {
    placeVideo();
  }
  const bool unread = photo.id == 0 && !video && !editing && m_thumbs != nullptr &&
      std::ranges::none_of(std::array{photoPx, static_cast<int>(kAmbientPx), static_cast<int>(kFilmPx)}, [&](int px) { return m_thumbs->pending(current, px); });
  if (unread && !m_unshown->visible()) {
    kLog.debug("gallery photo cannot be shown"); // tests/e2e/files_photo_raw.sh
  }
  m_unshown->setVisible(unread);
  if (unread) {
    const LayoutSize size = m_unshown->measure(renderer, LayoutConstraints::available(availW, availH));
    m_unshown->arrange(renderer, LayoutRect{.x = std::round(side + ((availW - size.width) / 2.0F)), .y = std::round(top + ((availH - size.height) / 2.0F)),
                                            .width = size.width, .height = size.height});
  }
  if (photo.id != 0) {
    const float aspect = static_cast<float>(photo.width) / static_cast<float>(std::max(1, photo.height));
    const auto contain = [aspect](float width, float height) { return std::min(width, height * aspect); };
    m_stageW = w - card;
    m_stageH = h;
    m_fitShift = top + availH / 2.0F - h / 2.0F;
    m_fitW = contain(std::max(1.0F, m_stageW - 2.0F * kEdge * s), std::max(1.0F, h - 2.0F * kEdge * s));
    const float fit = std::min(1.0F, contain(availW, availH) / m_fitW);
    m_zoom.setLimits(fit, std::max(kZoomMax, zoom100()));
    m_zoom.layout(m_fitW, m_fitW / aspect, m_stageW, m_stageH, fit);
    m_shownPercent = zoomPercent();
    m_photo->setExternalTexture(renderer, photo);
    if (zoomed && chrome) {
      // Navigator: the whole photo contained in 96 x 72, a frame on the part in view.
      float nw = kNavW * s;
      float nh = nw / aspect;
      if (nh > kNavH * s) {
        nh = kNavH * s;
        nw = nh * aspect;
      }
      const float nx = w - card - kEdge * s - nw;
      const float ny = h - kEdge * s - nh;
      m_navigator->setVisible(true);
      m_navigator->setExternalTexture(renderer, photo);
      m_navigator->setPosition(std::round(nx), std::round(ny));
      m_navigator->setSize(std::round(nw), std::round(nh));
      m_navigator->layout(renderer);
      m_navigatorFrame->setVisible(true);
      m_zoomLabel->setText(std::format("{} %", m_shownPercent));
      m_zoomChip->setVisible(true);
      const LayoutSize chipSize = m_zoomChip->measure(renderer, LayoutConstraints::available(w, Tokens::spaceP32 * s));
      m_zoomChip->arrange(renderer, LayoutRect{.x = kEdge * s, .y = h - (kEdge + Tokens::spaceP32) * s,
                                               .width = chipSize.width, .height = Tokens::spaceP32 * s});
    }
    placePhoto();
    m_photo->layout(renderer);
  }

  if (m_editor != nullptr) {
    m_editor->setPosition(0.0F, 0.0F);
    m_editor->setSize(w, h);
    m_editor->layout(renderer);
  }

  // Mockup .gt: the place once the Info read found one, else the file name.
  const bool placed = m_infoFor == m_items[m_current] && !m_info.place.empty();
  m_name->setText(placed ? m_info.place : m_items[m_current].filename().string());
  std::string position = std::format("{} of {}", m_current + 1, m_items.size());
  if (const auto t = static_cast<std::time_t>(m_current < m_itemInfo.size() ? m_itemInfo[m_current].time : 0); t != 0) {
    std::tm local{};
    std::array<char, 32> date{};
    if (localtime_r(&t, &local) != nullptr && std::strftime(date.data(), date.size(), "%-d %b %Y, %H:%M", &local) > 0) {
      position += std::format(" · {}", date.data());
    }
  }
  m_position->setText(position);
  m_name->setMaxWidth(w / 2.0F);
  const LayoutSize titleSize = m_title->measure(renderer, LayoutConstraints::available(w / 2.0F, kCapsuleH * s));
  m_title->arrange(renderer, LayoutRect{.x = kEdge * s, .y = kEdge * s, .width = titleSize.width, .height = kCapsuleH * s});

  const fs::path& item = m_items[m_current];
  const bool starred = m_host.starred && m_host.starred(item);
  if (m_starGlyph->setGlyph(starred ? "star-filled" : "star")) {
    kLog.debug("gallery star {}", starred ? "filled" : "outline"); // tests/e2e/files_gallery.sh
  }
  m_starGlyph->setColor(role(starred ? ColorRole::Warning : ColorRole::Label1));
  std::string ext = item.extension().string();
  std::ranges::transform(ext, ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  m_rotateButton->setVisible(ext == ".jpg" || ext == ".jpeg"); // lossless only: the EXIF Orientation tag
  m_editButton->setVisible(m_host.editable && m_host.editable(item));
  m_phoneButton->setVisible(m_host.phoneName && !m_host.phoneName().empty());
  m_infoButton->setFill(m_infoOpen ? role(ColorRole::Fill2) : ColorSpec{});
  // The Info card (280 + edge) sits under the capsule's right end when open (mockup: right 312).
  const float actionsRight = kEdge * s + (m_infoOpen ? (kInfoW + kEdge) * s : 0.0F);
  const LayoutSize actionsSize = m_actions->measure(renderer, LayoutConstraints::available(w, kCapsuleH * s));
  m_actions->arrange(renderer, LayoutRect{.x = w - actionsRight - actionsSize.width, .y = kEdge * s,
                                          .width = actionsSize.width, .height = kCapsuleH * s});

  m_infoCard->setVisible(m_infoOpen && chrome && !m_info.name.empty() && m_infoFor == item);
  m_infoCard->setOpacity(m_chrome);
  if (m_infoCard->visible()) {
    const LayoutSize cardSize = m_infoCard->measure(renderer, LayoutConstraints::available(kInfoW * s, h));
    kLog.debug("gallery info card {}x{}", cardSize.width, cardSize.height);
    m_infoCard->arrange(renderer, LayoutRect{.x = w - (kEdge + kInfoW) * s, .y = (kEdge + kCapsuleH + kEdge) * s,
                                             .width = kInfoW * s, .height = cardSize.height});
    if (m_map != nullptr && m_map->parent() != nullptr) {
      if (m_mapDirty) {
        m_map->setSourceRaw(renderer, m_info.mapBgra.data(), m_info.mapBgra.size(), m_info.mapWidth, m_info.mapHeight,
                            m_info.mapWidth * 4, PixmapFormat::BGRA);
        m_mapDirty = false;
      }
      m_map->setPosition(0.0F, 0.0F);
      m_map->setSize(m_map->parent()->width(), m_map->parent()->height());
      m_map->layout(renderer);
    }
    if (m_originalPicture != nullptr) {
      if (const TextureHandle kept = texture(m_info.original.string(), kFilmPx); kept.id != 0) {
        m_originalPicture->setExternalTexture(renderer, kept);
      }
      m_originalPicture->setPosition(0.0F, 0.0F);
      m_originalPicture->setSize(m_originalPicture->parent()->width(), m_originalPicture->parent()->height());
      m_originalPicture->layout(renderer);
    }
  }

  const float arrowSide = kCapsuleH * s;
  const float arrowY = std::round((h - arrowSide) / 2.0F);
  m_prev->arrange(renderer, LayoutRect{.x = kEdge * s, .y = arrowY, .width = arrowSide, .height = arrowSide});
  if (m_scrub->visible()) {
    m_scrubGlyph->setGlyph(m_scrubPlaying ? "player-pause" : "player-play");
    const float card = m_infoOpen ? (kInfoW + kEdge) * s : 0.0F;
    const float scrubW = std::max(1.0F, w - card - kEdge * s * 2.0F);
    m_scrub->arrange(renderer, LayoutRect{.x = kEdge * s, .y = h - (kEdge + kCapsuleH) * s, .width = scrubW,
                                          .height = kCapsuleH * s});
    m_scrubLevel->setPosition(0.0F, 0.0F);
    m_scrubLevel->setSize(std::round(m_scrubTrack->width() * m_scrubProgress), m_scrubTrack->height());
  }
  // Left of an open Info card.
  const float nextX = w - kEdge * s - arrowSide - (m_infoOpen ? (kInfoW + kEdge) * s : 0.0F);
  m_next->arrange(renderer, LayoutRect{.x = nextX, .y = arrowY, .width = arrowSide, .height = arrowSide});

  for (std::size_t k = 0; k < m_filmImages.size(); ++k) {
    const TextureHandle t = texture(m_items[m_filmIndex[k]].string(), kFilmPx);
    if (t.id == 0) {
      continue;
    }
    m_filmImages[k]->setExternalTexture(renderer, t);
    if (m_filmIndex[k] == m_current && t.height > 0) {
      // The current photo at its own aspect (mockup .film i.on), 32 to 96 wide on the 4 grid.
      const float aspect = static_cast<float>(t.width) / static_cast<float>(t.height);
      const float cw = std::clamp(std::round(kFilmItemH * aspect / 4.0F) * 4.0F, kFilmItemW, 96.0F);
      if (cw != m_filmCurrentW) {
        m_filmCurrentW = cw;
        auto* cell = static_cast<Flex*>(m_filmImages[k]->parent());
        cell->setMinWidth(cw * s);
        cell->setMaxWidth(cw * s);
        m_filmImages[k]->setSize(cw * s, kFilmItemH * s);
      }
    }
  }
  // Fixed-size children: the strip is their sum, the gaps and the padding (measure undercounts fixed cells).
  const auto& filmChildren = m_film->children();
  float filmW = Tokens::spaceP8 * s * 2.0F;
  for (std::size_t k = 0; k < filmChildren.size(); ++k) {
    const auto* cell = dynamic_cast<const Flex*>(filmChildren[k].get());
    filmW += (cell != nullptr ? cell->minWidth() : std::max(1.0F, s)) + (k > 0 ? Tokens::spaceP4 * s : 0.0F);
  }
  filmW = std::min(filmW, w - kEdge * s * 2.0F);
  const float filmX = std::round((w - filmW) / 2.0F);
  const float filmY = h - kEdge * s - kFilmH * s;
  m_film->arrange(renderer, LayoutRect{.x = filmX, .y = filmY, .width = filmW, .height = kFilmH * s});
  for (std::size_t k = 0; k < m_filmIndex.size(); ++k) {
    if (m_filmIndex[k] != m_current) {
      continue;
    }
    const Node* cell = m_filmImages[k]->parent();
    m_filmRing->setPosition(filmX + cell->x(), filmY + cell->y());
    m_filmRing->setSize(cell->width(), cell->height());
  }
}
