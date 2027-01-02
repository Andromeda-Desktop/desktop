#include "overview/snap_assist.h"

#include "chrome/app_icons.h"
#include "chrome/glass_panel.h"
#include "chrome/ssd_frame.h"
#include "config/config.h"
#include "config/resolve.h"
#include "core/animation_loop.h"
#include "core/color.h"
#include "design_tokens.h"
#include "model/model_events.h"
#include "output/output.h"
#include "output/screens.h"
#include "overview/overview_internal.h"
#include "policy/policy_context.h"
#include "policy/server_requests.h"
#include "scene/buffer_copy.h"
#include "scene/text_buffer.h"
#include "surface/client_protocols.h"
#include "surface/dsk_surface.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace andromeda {
  namespace {
    // Board desktop-layouts.html section 4: the scrim covers the empty zone as the snapped window would; cards are
    // thumbnails at window aspect over a left-aligned icon and title.
    constexpr int kMaxColumns = 3;
    constexpr int kMaxRows = 3;

    bool holds(const wlr_box& box, double x, double y) {
      return x >= box.x && y >= box.y && x < box.x + box.width && y < box.y + box.height;
    }

    bool zoneTaken(const Workspace& workspace, SnapZone zone) {
      return std::ranges::any_of(workspace.allViews(), [&](const View* view) {
        return view->mapped() && !view->minimized() && view->snapSpot() == std::optional<SnapSpot>(zone);
      });
    }

    const Tokens::Scheme& scheme() {
      return config().appearance.scheme == ColorScheme::Light ? Tokens::schemeLight : Tokens::schemeDark;
    }

    int titleBar(const View& view) { return view.ssdFrame() != nullptr ? view.titleBarHeight() : 0; }

    // Window height over width, title bar included.
    double aspect(const View& view) {
      const wlr_box geometry = view.committedContentBox();
      if (geometry.width <= 0 || geometry.height <= 0) {
        return 0.75;
      }
      return static_cast<double>(geometry.height + titleBar(view)) / geometry.width;
    }

    struct SurfaceWalk {
      View* view;
      DskSurfaceManager* dsk;
      wlr_scene_tree* parent;
      wlr_box geometry;
      double zoom;
      int radius;
      bool roundTop;
    };

    void copySurface(wlr_surface* surface, int sx, int sy, void* data) {
      const auto* walk = static_cast<const SurfaceWalk*>(data);
      wlr_scene_buffer* source = ovimpl::sourceBufferForSurface(&walk->view->sceneTree()->node, surface);
      if (source == nullptr || source->buffer == nullptr || !source->node.enabled) {
        return;
      }
      wlr_scene_buffer* copy = wlr_scene_buffer_create(walk->parent, source->buffer);
      if (copy == nullptr) {
        return;
      }
      holdReleaseForCopy(surface, source->buffer);
      wlr_scene_buffer_set_mirror(copy, true);
      wlr_scene_node_set_capture_excluded(&copy->node, wlr_scene_node_capture_excluded(&source->node));
      if (walk->dsk != nullptr && walk->dsk->secureTree(surface)) {
        walk->dsk->markSecureCopy(copy);
      }
      int width = 0;
      int height = 0;
      ovimpl::viewSurfaceSize(source, surface, &width, &height);
      const auto scaled = [zoom = walk->zoom](int v) { return static_cast<int>(std::lround(v * zoom)); };
      wlr_scene_node_set_position(&copy->node, scaled(sx - walk->geometry.x), scaled(sy - walk->geometry.y));
      wlr_scene_buffer_set_dest_size(copy, std::max(1, scaled(width)), std::max(1, scaled(height)));
      if (source->src_box.width > 0 && source->src_box.height > 0) {
        wlr_scene_buffer_set_source_box(copy, &source->src_box);
      }
      const wlr_box& fill = source->fill_box;
      const wlr_box scaledFill{scaled(fill.x), scaled(fill.y), scaled(fill.width), scaled(fill.height)};
      wlr_scene_buffer_set_fill_box(copy, &scaledFill);
      wlr_scene_buffer_set_transform(copy, source->transform);
      wlr_scene_buffer_copy_color(copy, source);
      wlr_scene_buffer_set_filter_mode(copy, WLR_SCALE_FILTER_BILINEAR);
      copy->point_accepts_input = ovimpl::rejectInput;
      if (surface == walk->view->rootSurface()) {
        const int top = walk->roundTop ? walk->radius : 0;
        wlr_scene_buffer_set_corner_radii(copy, corner_radii_new(top, top, walk->radius, walk->radius));
        const wlr_box corners{
            scaled(walk->geometry.x - sx), scaled(walk->geometry.y - sy), scaled(walk->geometry.width),
            scaled(walk->geometry.height)
        };
        wlr_scene_buffer_set_corner_box(copy, &corners);
      }
    }
  } // namespace

  SnapAssist::SnapAssist(const PolicyContext& context, wlr_scene_tree* parent)
      : m_context(context), m_tree(wlr_scene_tree_create(parent)),
        m_iconListener(context.requests.appIcons().subscribe([this] {
          if (active()) {
            build(front(), *front().mode.picture());
          }
        })) {
    for (Stage& stage : m_stages) {
      stage.tree = wlr_scene_tree_create(m_tree);
      wlr_scene_node_set_enabled(&stage.tree->node, false);
      stage.scrim = std::make_unique<GlassPanel>(stage.tree, glass::Role::Panel);
      stage.lens = std::make_unique<SelectionLens>(stage.tree);
    }
    m_context.model.animation.add(*this);
  }

  // The scene owns the tree and frees it with the rest of the chrome at teardown.
  SnapAssist::~SnapAssist() {
    m_context.requests.appIcons().unsubscribe(m_iconListener);
    m_context.model.animation.remove(*this);
  }

  SnapAssist::Picture::Picture(Picture&& other) noexcept
      : content(std::exchange(other.content, nullptr)), cards(std::move(other.cards)) {}

  SnapAssist::Picture::~Picture() {
    cards.clear();
    if (content != nullptr) {
      wlr_scene_node_destroy(&content->node);
    }
  }

  const std::vector<std::unique_ptr<SnapAssist::Card>>& SnapAssist::cards() {
    static const std::vector<std::unique_ptr<Card>> none;
    const Picture* picture = front().mode.picture();
    return picture != nullptr ? picture->cards : none;
  }

  void SnapAssist::start(View& anchor, SnapZone zone) {
    m_members = {{Ref<View>(&anchor), zone}};
    m_zone = zone;
    m_context.requests.appIcons().refreshTheme();
    if (!showNextZone()) {
      end();
      m_members.clear();
    }
  }

  bool SnapAssist::showNextZone() {
    View* anchor = m_members.empty() ? nullptr : m_members.front().view.get();
    Workspace* workspace = anchor != nullptr ? anchor->workspace() : nullptr;
    if (workspace == nullptr) {
      return false;
    }
    const size_t layout = m_members.front().zone.layout;
    std::optional<SnapZone> target;
    for (size_t zone = 0; zone < snapLayoutZones(layout) && !target; ++zone) {
      const SnapZone candidate{.layout = static_cast<uint8_t>(layout), .zone = static_cast<uint8_t>(zone)};
      if (!zoneTaken(*workspace, candidate)) {
        target = candidate;
      }
    }
    Picture picture;
    if (target) {
      for (View* view : std::views::reverse(workspace->allViews())) {
        const auto spot = view->snapSpot();
        const auto* zone = spot ? std::get_if<SnapZone>(&*spot) : nullptr;
        if (view->mapped()
            && view->floating()
            && !view->minimized()
            && view->canSnap()
            && (zone == nullptr || zone->layout != layout)) {
          auto card = std::make_unique<Card>();
          card->view = Ref<View>(view);
          picture.cards.push_back(std::move(card));
        }
      }
    }
    if (!target || picture.cards.empty()) {
      return false;
    }
    m_zone = *target;
    const auto resolved =
        anchor->workspace() != nullptr ? anchor->workspace()->layoutConfig() : resolveGlobalLayout(config());
    const wlr_box box =
        snapZoneBox(anchor->floatingMarginArea(anchor->floatingUsableArea(), &resolved), m_zone, resolved.totalGap);
    const Output* output = m_context.model.screens.at(box.x + box.width / 2.0, box.y + box.height / 2.0);
    // The same zone again takes over the stage that shows it, at the opacity it has.
    if (front().mode.picture() != nullptr && !wlr_box_equal(&front().box, &box)) {
      leave(front());
      m_front = 1 - m_front;
      close(front());
    }
    Stage& stage = front();
    stage.box = box;
    stage.output = output != nullptr ? output->wlr() : nullptr;
    m_lit = 0;
    stage.mode.show(std::move(picture));
    wlr_scene_node_raise_to_top(&stage.tree->node);
    wlr_scene_node_set_enabled(&stage.tree->node, true);
    if (!config().animation.enabled) {
      stage.fade.snap(1.0);
    } else if (stage.fade.target() != 1.0) {
      stage.fade.steerSpring(1.0, motionSpring(Tokens::springFade));
    }
    build(stage, *stage.mode.picture());
    moveLens(false);
    if (stage.output != nullptr) {
      Output::requestFrameOn(stage.output);
    }
    return true;
  }

  void SnapAssist::draw(Stage& stage) {
    Picture* picture = stage.mode.picture();
    if (picture == nullptr) {
      return;
    }
    const auto opacity = static_cast<float>(std::clamp(stage.fade.current(), 0.0, 1.0));
    stage.scrim->place(stage.box, windowCornerRadius(), opacity);
    stage.lens->draw(
        stage.lens->box(), scaledRadius(Tokens::componentSnapAssistLensRadius, config().appearance.uiScale), opacity,
        config().appearance.scheme == ColorScheme::Light
    );
    for (const auto& card : picture->cards) {
      if (card->frame != nullptr) {
        card->frame->setAlpha(opacity);
      }
    }
    if (picture->content != nullptr) {
      wlr_scene_node_for_each_buffer(
          &picture->content->node,
          [](wlr_scene_buffer* buffer, int /*sx*/, int /*sy*/, void* data) {
            wlr_scene_buffer_set_opacity(buffer, *static_cast<float*>(data));
          },
          const_cast<float*>(&opacity)
      );
    }
  }

  void SnapAssist::build(Stage& stage, Picture& picture) {
    // Card frames and listeners live in the content tree: release them before it goes.
    for (const auto& card : picture.cards) {
      card->frame.reset();
      card->commit.disconnect();
      card->destroy.disconnect();
      card->tree = nullptr;
      card->surfaces = nullptr;
    }
    if (picture.content != nullptr) {
      wlr_scene_node_destroy(&picture.content->node);
    }
    picture.content = wlr_scene_tree_create(stage.tree);
    if (picture.content == nullptr) {
      return;
    }
    const auto& colors = scheme();
    const bool light = config().appearance.scheme == ColorScheme::Light;

    // Scrim over the empty zone only, on a plain blur of what it covers: white 36 % light, the scheme scrim (black
    // 40 %) dark.
    std::array<float, 4> scrim{0.36F, 0.36F, 0.36F, 0.36F};
    if (!light) {
      premultiplied(scrim.data(), tokenColor(colors.scrim), 1.0F);
    }
    stage.scrim->setScrim(scrim);
    const wlr_box& zone = stage.box;

    const double ui = config().appearance.uiScale;
    const int gap = scaledChrome(Tokens::componentSnapAssistGap);
    const int iconSize = scaledChrome(Tokens::componentSnapAssistIcon);
    const int iconGap = scaledChrome(Tokens::componentSnapAssistIconGap);
    const int labelGap = scaledChrome(Tokens::componentSnapAssistLabelGap);
    const int labelH = scaledChrome(Tokens::componentSnapAssistLabel);
    const int maxCardW = scaledChrome(Tokens::componentSnapAssistCardMax);
    const int minCardW = scaledChrome(Tokens::componentSnapAssistCardMin);
    // Grid: as many cards as fit at the least card width or more, up to 3 x 3; slots are 4:3, each thumbnail fits its
    // slot.
    const int pad = scaledChrome(
        picture.cards.size() == 1 ? Tokens::componentSnapAssistSolePadding : Tokens::componentSnapAssistPadding
    );
    const int areaW = zone.width - 2 * pad;
    const int areaH = zone.height - 2 * pad;
    const int rowExtra = labelGap + labelH;
    size_t count = std::min(picture.cards.size(), static_cast<size_t>(kMaxColumns * kMaxRows));
    int columns = 1;
    int rows = 1;
    int cardW = 0;
    for (;; --count) {
      columns = std::min(kMaxColumns, static_cast<int>(count));
      rows = (static_cast<int>(count) + columns - 1) / columns;
      const int byWidth = (areaW - (columns - 1) * gap) / columns;
      const int byHeight = ((areaH - (rows - 1) * gap) / rows - rowExtra) * 4 / 3;
      cardW = std::min({maxCardW, byWidth, byHeight});
      if (cardW >= minCardW || count == 1) {
        break;
      }
    }
    cardW = std::max(cardW, 1);
    picture.cards.resize(count);
    m_columns = columns;
    const int slotH = cardW * 3 / 4;
    const int cardH = slotH + rowExtra;
    const int left = zone.x + (zone.width - (columns * cardW + (columns - 1) * gap)) / 2;
    const int top = zone.y + (zone.height - (rows * cardH + (rows - 1) * gap)) / 2;
    const double scale = rasterScale(stage.output);

    for (size_t i = 0; i < picture.cards.size(); ++i) {
      Card& card = *picture.cards[i];
      View* view = card.view.get();
      const int column = static_cast<int>(i) % columns;
      const int row = static_cast<int>(i) / columns;
      card.box = {left + column * (cardW + gap), top + row * (cardH + gap), cardW, cardH};
      if (view == nullptr) {
        continue;
      }
      const double ratio = aspect(*view);
      const int thumbW = ratio * cardW > slotH ? static_cast<int>(std::lround(slotH / ratio)) : cardW;
      const int thumbH = std::min(slotH, static_cast<int>(std::lround(cardW * ratio)));
      card.thumb = {card.box.x + (cardW - thumbW) / 2, card.box.y + (slotH - thumbH) / 2, thumbW, thumbH};
      const wlr_box geometry = view->committedContentBox();
      card.zoom = geometry.width > 0 ? static_cast<double>(thumbW) / geometry.width : 1.0;
      card.tree = wlr_scene_tree_create(picture.content);
      if (card.tree != nullptr) {
        wlr_scene_node_set_position(&card.tree->node, card.thumb.x, card.thumb.y);
        const wlr_box clip{0, 0, thumbW, thumbH};
        wlr_scene_tree_set_clip(card.tree, &clip);
        syncThumbnail(stage, card);
        if (wlr_surface* root = view->rootSurface(); root != nullptr) {
          card.commit.connect(&root->events.commit, [this, &stage, &card](void*) {
            syncThumbnail(stage, card);
            draw(stage);
          });
          card.destroy.connect(&root->events.destroy, [&card](void*) {
            card.commit.disconnect();
            card.destroy.disconnect();
          });
        }
      }

      // Label: the icon and the title (footnote 500, label_1) from the card's leading edge.
      const char* title = view->title();
      const auto text = renderTextBuffer({
          .markup = std::format(
              "<span weight=\"500\" foreground=\"#{:06x}\" alpha=\"{}%\">{}</span>", colors.label1 >> 8,
              static_cast<int>(std::lround((colors.label1 & 0xFFU) * 100.0 / 255.0)),
              escapeMarkup(title != nullptr ? title : "")
          ),
          .font = tokenFont(Tokens::typeFootnote),
          .maxWidth = std::max(1, cardW - iconSize - iconGap),
          .padding = 0,
          .scale = scale,
          .fontScale = ui,
          .ellipsize = true,
      });
      wlr_buffer* icon = nullptr;
      if (const char* appId = view->appId(); appId != nullptr) {
        icon = m_context.requests.appIcons().get(appId, rasterPixels(iconSize, scale));
      }
      int x = card.box.x;
      const int labelY = card.box.y + slotH + labelGap;
      if (icon != nullptr) {
        wlr_scene_buffer* node = wlr_scene_buffer_create(picture.content, icon);
        wlr_scene_buffer_set_dest_size(node, iconSize, iconSize);
        wlr_scene_node_set_position(&node->node, x, labelY + (labelH - iconSize) / 2);
        x += iconSize + iconGap;
      }
      if (wlr_scene_buffer* node = addTextNode(picture.content, text); node != nullptr) {
        wlr_scene_node_set_position(&node->node, x, labelY + (labelH - text.logicalHeight) / 2);
      }
    }
    if (m_lit >= picture.cards.size()) {
      m_lit = 0;
    }
    draw(stage);
  }

  void SnapAssist::syncThumbnail(const Stage& stage, Card& card) {
    const double uiScale = config().appearance.uiScale;
    View* view = card.view.get();
    if (view == nullptr || card.tree == nullptr) {
      return;
    }
    const int bar = static_cast<int>(std::lround(titleBar(*view) * card.zoom));
    if (card.surfaces != nullptr) {
      wlr_scene_node_destroy(&card.surfaces->node);
    }
    card.surfaces = wlr_scene_tree_create(card.tree);
    if (card.surfaces == nullptr) {
      return;
    }
    wlr_scene_node_set_position(&card.surfaces->node, 0, bar);
    if (wlr_surface* root = view->rootSurface(); root != nullptr) {
      SurfaceWalk walk{
          .view = view,
          .dsk = m_context.model.protocols.dskSurfaces.get(),
          .parent = card.surfaces,
          .geometry = view->committedContentBox(),
          .zoom = card.zoom,
          .radius = scaledRadius(Tokens::componentSnapAssistThumbRadius, uiScale),
          .roundTop = bar == 0,
      };
      wlr_surface_for_each_surface(root, copySurface, &walk);
    }
    if (const SsdFrame* live = view->ssdFrame(); live != nullptr) {
      if (card.frame == nullptr) {
        card.frame = live->makePreview(card.tree);
      }
      if (card.frame != nullptr) {
        const wlr_box geometry = view->committedContentBox();
        live->syncPreview(*card.frame);
        card.frame->layout({
            .contentX = 0,
            .contentY = static_cast<int>(std::lround(bar / card.zoom)),
            .contentWidth = geometry.width,
            .contentHeight = geometry.height,
            .cornerRadius = scaledRadius(Tokens::componentSnapAssistThumbRadius, uiScale / card.zoom),
            .titleBarHeight = titleBar(*view),
            .scale = static_cast<float>(rasterScale(stage.output)),
            .zoom = card.zoom,
        });
      }
    }
  }

  void SnapAssist::moveLens(bool animate) {
    if (m_lit >= cards().size()) {
      return;
    }
    const wlr_box& box = cards()[m_lit]->box;
    const int pad = scaledChrome(Tokens::componentSnapAssistLensPadding);
    Stage& stage = front();
    stage.lens->moveTo({box.x - pad, box.y - pad, box.width + 2 * pad, box.height + 2 * pad}, animate);
    draw(stage);
    if (stage.output != nullptr) {
      Output::requestFrameOn(stage.output);
    }
  }

  bool SnapAssist::tickAnimations(double nowMsec) {
    for (Stage& stage : m_stages) {
      const bool faded = stage.fade.tick(nowMsec);
      if (faded) {
        static_cast<void>(stage.fade.finishSpringTail(255.0));
      }
      const bool moved = stage.lens->tick(nowMsec);
      if (stage.mode.fading() && !stage.fade.animating()) {
        close(stage);
      } else if (faded || moved) {
        draw(stage);
      }
    }
    return hasActiveAnimations();
  }

  bool SnapAssist::hasActiveAnimations() const { return std::ranges::any_of(m_stages, &Stage::animating); }

  bool SnapAssist::animatesOn(const Output* output) const {
    return output != nullptr && std::ranges::any_of(m_stages, [output](const Stage& stage) {
             return stage.output == output->wlr() && stage.animating();
           });
  }

  void SnapAssist::end(bool animate) {
    if (animate) {
      leave(front());
      return;
    }
    for (Stage& stage : m_stages) {
      close(stage);
    }
  }

  void SnapAssist::leave(Stage& stage) {
    if (!config().animation.enabled) {
      close(stage);
      return;
    }
    if (!stage.mode.fadeOut()) {
      return;
    }
    for (const auto& card : stage.mode.picture()->cards) {
      card->commit.disconnect();
    }
    stage.lens->settle();
    stage.fade.steerSpring(0.0, motionSpring(Tokens::springFadeOut));
    if (stage.output != nullptr) {
      Output::requestFrameOn(stage.output);
    }
  }

  void SnapAssist::close(Stage& stage) {
    stage.mode.close();
    stage.fade.snap(0.0);
    stage.lens->settle();
    stage.output = nullptr;
    wlr_scene_node_set_enabled(&stage.tree->node, false);
  }

  void SnapAssist::finish() {
    end();
    std::erase_if(m_members, [](const Member& member) { return member.view.get() == nullptr; });
    if (m_members.size() >= 2) {
      // A window belongs to one group: picking it into a new one takes it out of the old.
      for (auto& group : m_groups) {
        std::erase_if(group.members, [&](const Member& old) {
          return std::ranges::any_of(m_members, [&](const Member& m) { return m.view.get() == old.view.get(); });
        });
      }
      std::erase_if(m_groups, [](const Group& group) { return group.members.size() < 2; });
      m_groups.push_back({.id = m_nextGroupId++, .members = std::move(m_members)});
      m_context.model.ports.events->windowsChanged(true);
    }
    m_members.clear();
  }

  void SnapAssist::pick(size_t index) {
    View* view = index < cards().size() ? cards()[index]->view.get() : nullptr;
    if (view == nullptr || !view->snapTo(SnapSpot{m_zone})) {
      finish();
      return;
    }
    view->raiseToTop();
    m_members.push_back({Ref<View>(view), m_zone});
    if (!showNextZone()) {
      finish();
    }
  }

  std::optional<size_t> SnapAssist::cardAt(double lx, double ly) {
    for (size_t i = 0; i < cards().size(); ++i) {
      if (holds(cards()[i]->box, lx, ly)) {
        return i;
      }
    }
    return std::nullopt;
  }

  bool SnapAssist::anchorHolds() {
    const View* anchor = m_members.empty() ? nullptr : m_members.front().view.get();
    if (anchor != nullptr
        && anchor->mapped()
        && anchor->snapSpot() == std::optional<SnapSpot>(m_members.front().zone)) {
      return true;
    }
    finish();
    return false;
  }

  void SnapAssist::hover(double lx, double ly) {
    if (active() && !anchorHolds()) {
      return;
    }
    if (const auto index = active() ? cardAt(lx, ly) : std::nullopt; index && *index != m_lit) {
      m_lit = *index;
      moveLens(true);
    }
  }

  bool SnapAssist::press(double lx, double ly) {
    if (!active() || !anchorHolds()) {
      return false;
    }
    if (const auto index = cardAt(lx, ly)) {
      pick(*index);
      return true;
    }
    if (holds(front().box, lx, ly)) {
      return true;
    }
    finish();
    return false;
  }

  bool SnapAssist::key(uint32_t keysym) {
    if (!active() || cards().empty() || !anchorHolds()) {
      return false;
    }
    const auto count = static_cast<long>(cards().size());
    const auto move = [&](long by) {
      m_lit = static_cast<size_t>(((static_cast<long>(m_lit) + by) % count + count) % count);
      moveLens(true);
    };
    switch (keysym) {
    case XKB_KEY_Left:
      move(-1);
      return true;
    case XKB_KEY_Right:
    case XKB_KEY_Tab:
      move(1);
      return true;
    case XKB_KEY_Up:
      move(-m_columns);
      return true;
    case XKB_KEY_Down:
      move(m_columns);
      return true;
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
    case XKB_KEY_space:
      pick(m_lit);
      return true;
    case XKB_KEY_Escape:
      finish();
      return true;
    default:
      finish();
      return false;
    }
  }

  void SnapAssist::pruneGroups() {
    // Members still in their zone and on the first member's workspace stay; the rest drop out.
    for (auto& group : m_groups) {
      const View* first = group.members.empty() ? nullptr : group.members.front().view.get();
      const Workspace* home = first != nullptr ? first->workspace() : nullptr;
      std::erase_if(group.members, [&](const Member& member) {
        const View* v = member.view.get();
        return v == nullptr
            || !v->mapped()
            || v->workspace() != home
            || v->snapSpot() != std::optional<SnapSpot>(member.zone);
      });
    }
    std::erase_if(m_groups, [](const Group& group) { return group.members.size() < 2; });
  }

  std::vector<View*> SnapAssist::groupMates(const View* view) {
    if (!config().input.snapGroups) {
      return {};
    }
    pruneGroups();
    for (const Group& group : m_groups) {
      if (std::ranges::any_of(group.members, [&](const Member& member) { return member.view.get() == view; })) {
        std::vector<View*> mates;
        for (const Member& member : group.members) {
          if (member.view.get() != view) {
            mates.push_back(member.view.get());
          }
        }
        return mates;
      }
    }
    return {};
  }

  std::optional<uint32_t> SnapAssist::groupOf(const View* view) {
    if (!config().input.snapGroups) {
      return std::nullopt;
    }
    pruneGroups();
    for (const Group& group : m_groups) {
      if (std::ranges::any_of(group.members, [&](const Member& member) { return member.view.get() == view; })) {
        return group.id;
      }
    }
    return std::nullopt;
  }
} // namespace andromeda
