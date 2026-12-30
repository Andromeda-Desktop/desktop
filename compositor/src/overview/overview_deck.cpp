#include "core/render_device.h"
#include "model/activity_port.h"
#include "overview/overview_internal.h"
#include "scene/scene_layers.h"
#include "scene/surface_shadow.h"
#include "settings/animation_settings.h"
#include "settings/appearance_settings.h"
#include "surface/client_protocols.h"
#include "surface/dsk_surface.h"
#include "view/close_snapshots.h"
#include "view/windows.h"

#include <cairo.h>
#include <wayland-server-core.h>

namespace andromeda {

  using namespace ovimpl;

  namespace {
    // The bake plane: places far from every real output, one region of the output's size to a place.
    constexpr int kPlaneOrigin = 1 << 20;
    constexpr int kPlaneStride = 1 << 14;
    constexpr size_t kPlaneColumns = 8;
    // Slots kept with no workspace, so a card scrolling into view reuses a buffer instead of allocating one.
    constexpr size_t kSpareSlots = 2;
    // Desktops baked beyond the cards in view, and how far past the band's edge, in card distances, one is looked for.
    constexpr size_t kWarmSlots = 2;
    constexpr double kPrewarmReach = 1.0;
    constexpr double kUnfolded = 0.999;
    // The chosen card, the one that zooms in and out of the desktop: its pose is flat and unrotated.
    constexpr double kChosenDistance = 1e-6;
    // A card that left the view fades out as a ghost only when its fade is visible, not at a fraction of one level.
    constexpr float kGhostMinOpacity = 0.1F;
    constexpr float kRingWidth = 2.0F;
    // Rulebook §11: the selected window's ring stands 2 px off its decorated edge.
    constexpr float kSelectionGap = 2.0F;
    // desktop-deck.html: the card a dragged window would land on.
    constexpr float kDropRingWidth = 3.0F;
    constexpr float kDropHaloWidth = 2.0F;
    constexpr float kDropHaloAlpha = 0.25F;
    constexpr float kHairlineWidth = 0.5F;
    // desktop-deck.html: the current card's ring and the shadow follow the unfold.
    constexpr double kRingUnfoldFrom = 0.5;

    std::array<float, 4> unpacked(std::uint32_t value) {
      const auto channel = [value](int shift) { return static_cast<float>((value >> shift) & 0xFFU) / 255.0F; };
      return {channel(24), channel(16), channel(8), channel(0)};
    }

    wlr_box planeRegion(size_t index, int width, int height) {
      return {
          kPlaneOrigin + static_cast<int>(index % kPlaneColumns) * kPlaneStride,
          kPlaneOrigin + static_cast<int>(index / kPlaneColumns) * kPlaneStride, width, height
      };
    }

    // The card's homography moved from output-local to layout coordinates.
    void toLayout(const std::array<double, 9>& h, const wlr_box& output, float out[9]) {
      for (int column = 0; column < 3; ++column) {
        out[column] = static_cast<float>(h[column] + output.x * h[6 + column]);
        out[3 + column] = static_cast<float>(h[3 + column] + output.y * h[6 + column]);
        out[6 + column] = static_cast<float>(h[6 + column]);
      }
    }

    // A reflow's offset: the card drawn at `shown` instead of `target`, scaled about and moved by the rect's centre.
    struct Slide {
      double scale = 1.0;
      double dx = 0.0;
      double dy = 0.0;
      float opacity = 1.0F;
    };

    // `h` (layout coordinates) followed by the slide: an affine step on the projected point.
    void applySlide(float h[9], const Slide& slide, const ov::Rect& target) {
      const double tx = slide.dx + (1.0 - slide.scale) * (target.x + 0.5 * target.w);
      const double ty = slide.dy + (1.0 - slide.scale) * (target.y + 0.5 * target.h);
      for (int column = 0; column < 3; ++column) {
        h[column] = static_cast<float>(slide.scale * h[column] + tx * h[6 + column]);
        h[3 + column] = static_cast<float>(slide.scale * h[3 + column] + ty * h[6 + column]);
      }
    }

    // The card without its tilt, with the same slide applied as to its drawn quad.
    ov::Rect flatRect(const ov::DeckCard& card, const Slide& slide) {
      const double centerX = card.bounds.x + 0.5 * card.bounds.w;
      const double centerY = card.bounds.y + 0.5 * card.bounds.h;
      const double width = card.width * slide.scale;
      const double height = card.height * slide.scale;
      return {
          centerX + slide.scale * (card.centerX - centerX) + slide.dx - 0.5 * width,
          centerY + slide.scale * (card.centerY - centerY) + slide.dy - 0.5 * height, width, height
      };
    }
  } // namespace

  bool Overview::isDeckOutput(const OutputState& state, const wlr_output* output) {
    return std::ranges::any_of(state.deck, [output](const std::unique_ptr<DeckSlot>& slot) {
      return slot->bake != nullptr && slot->bake->output == output;
    });
  }

  std::optional<Overview::DeckHit> Overview::deckHitAt(const OutputState& state, double lx, double ly) {
    if (!boxContains(state.outputBox, lx, ly)) {
      return std::nullopt;
    }
    for (const DeckPick& pick : state.deckPicks) {
      if (const auto local =
              ov::pickDeckCard(pick.card, state.outputBox.width, state.outputBox.height, pick.radius, lx, ly)) {
        return DeckHit{pick.card.workspace, *local};
      }
    }
    return std::nullopt;
  }

  wlr_buffer* Overview::clearPixel() {
    if (m_clearPixel == nullptr) {
      cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
      m_clearPixel = imageBuffer(surface);
      cairo_surface_destroy(surface);
    }
    return m_clearPixel;
  }

  bool Overview::holdsSecure(const DeckSlot& slot) const {
    const DskSurfaceManager* dsk = m_context.model.protocols.dskSurfaces.get();
    if (dsk == nullptr || slot.tree == nullptr) {
      return false;
    }
    const auto holds = [dsk](const auto& self, wlr_scene_node* node) -> bool {
      if (!node->enabled) {
        return false;
      }
      if (node->type == WLR_SCENE_NODE_BUFFER) {
        return dsk->secureCopy(wlr_scene_buffer_from_node(node)) || wlr_scene_node_capture_excluded(node);
      }
      if (node->type == WLR_SCENE_NODE_TREE) {
        wlr_scene_node* child = nullptr;
        wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) {
          if (self(self, child)) {
            return true;
          }
        }
      }
      return false;
    };
    return holds(holds, &slot.tree->node);
  }

  void Overview::setPictureSecure(const DeckSlot& slot, bool secure) const {
    if (DskSurfaceManager* dsk = m_context.model.protocols.dskSurfaces.get(); dsk != nullptr && slot.face != nullptr) {
      dsk->setSecureCopy(slot.face, secure);
    }
  }

  void Overview::guardDeckPictures() {
    for (const auto& state : m_outputs) {
      for (const auto& slot : state->deck) {
        // Only the next bake clears the mark: until then the picture shows what it was drawn from.
        if (!slot->live && slot->ready && holdsSecure(*slot)) {
          setPictureSecure(*slot, true);
        }
      }
    }
  }

  void Overview::onDeckBaked(DeckSlot* slot, void* data) {
    const auto* event = static_cast<const andromedafx_card_bake_event*>(data);
    if (slot->face == nullptr || event->buffer == nullptr || slot->live) {
      return;
    }
    // The bake renders into one buffer; the same pointer again means its content changed.
    wlr_scene_buffer_set_buffer_with_damage(slot->face, event->buffer, event->damage);
    // The buffer is rounded up to whole pixels; the card is the part the region covers.
    const wlr_fbox source{
        0.0, 0.0, std::min<double>(event->buffer->width, slot->region.width * static_cast<double>(slot->scale)),
        std::min<double>(event->buffer->height, slot->region.height * static_cast<double>(slot->scale))
    };
    wlr_scene_buffer_set_source_box(slot->face, &source);
    slot->ready = true;
    slot->overview->setPictureSecure(*slot, slot->overview->holdsSecure(*slot));
  }

  void Overview::onDeckFrameDue(DeckSlot* slot, void* /*data*/) { slot->owner->output->requestFrame(); }

  void Overview::drawDeckFrame(const Output* output) {
    for (const auto& state : m_outputs) {
      if (state->output != output) {
        continue;
      }
      for (const auto& slot : state->deck) {
        andromedafx_card_bake_frame(slot->bake);
      }
    }
  }

  Overview::DeckSlot* Overview::acquireDeckSlot(OutputState& state, size_t workspace, const void* key) {
    for (const auto& slot : state.deck) {
      if (slot->workspace == DeckSlot::kSpare) {
        slot->workspace = workspace;
        slot->key = key;
        andromedafx_card_bake_set_frozen(slot->bake, false);
        return slot.get();
      }
    }
    if (state.deckTree == nullptr) {
      state.deckTree = wlr_scene_tree_create(m_tree);
      if (state.deckTree == nullptr) {
        return nullptr;
      }
    }
    size_t index = 0;
    while (index < m_deckPlaces.size() && m_deckPlaces[index]) {
      ++index;
    }
    if (index == m_deckPlaces.size()) {
      m_deckPlaces.push_back(false);
    }
    auto slot = std::make_unique<DeckSlot>();
    slot->overview = this;
    slot->owner = &state;
    slot->workspace = workspace;
    slot->key = key;
    slot->index = index;
    slot->tree = wlr_scene_tree_create(state.deckTree);
    slot->bake = andromedafx_card_bake_create(
        m_context.model.layers.scene(), wl_display_get_event_loop(m_context.model.device.display()),
        m_context.model.device.allocator(), m_context.model.device.renderer()
    );
    slot->face = wlr_scene_buffer_create(state.tree, nullptr);
    if (slot->tree == nullptr || slot->bake == nullptr || slot->face == nullptr) {
      if (slot->face != nullptr) {
        wlr_scene_node_destroy(&slot->face->node);
      }
      andromedafx_card_bake_destroy(slot->bake);
      if (slot->tree != nullptr) {
        wlr_scene_node_destroy(&slot->tree->node);
      }
      return nullptr;
    }
    m_deckPlaces[index] = true;
    const wlr_box where = planeRegion(index, 0, 0);
    wlr_scene_node_set_position(&slot->tree->node, where.x, where.y);
    wlr_scene_buffer_set_filter_mode(slot->face, WLR_SCALE_FILTER_BILINEAR);
    slot->face->point_accepts_input = rejectInput;
    wlr_scene_node_set_enabled(&slot->face->node, false);
    slot->baked.connect(&slot->bake->events.baked, slot.get(), onDeckBaked);
    slot->frameDue.connect(&slot->bake->events.frame_due, slot.get(), onDeckFrameDue);
    state.deck.push_back(std::move(slot));
    return state.deck.back().get();
  }

  void Overview::rendererChanged(wlr_allocator* allocator, wlr_renderer* renderer) {
    for (const auto& state : m_outputs) {
      for (const auto& slot : state->deck) {
        if (!andromedafx_card_bake_init_render(slot->bake, allocator, renderer)) {
          kLog.error("could not move a deck card to the new renderer");
        }
      }
    }
  }

  void Overview::detachDeckSlot(OutputState& state, DeckSlot& slot) {
    for (WorkspaceBackground& background : state.workspaceBackgrounds) {
      if (background.tree != nullptr && background.tree->node.parent == slot.tree) {
        wlr_scene_node_reparent(&background.tree->node, state.tree);
        wlr_scene_node_place_above(&background.tree->node, &state.backgroundTint->node);
        wlr_scene_node_set_enabled(&background.tree->node, false);
      }
    }
    for (const auto& card : state.cards) {
      if (card->tree != nullptr && card->tree->node.parent == slot.tree) {
        wlr_scene_node_reparent(&card->tree->node, state.tree);
        card->inDeck = false;
        card->frameOutput = nullptr;
      }
    }
    for (const CloseSnapshotId id : slot.closing) {
      m_context.model.windows.closeSnapshots().drop(id);
    }
    slot.closing.clear();
  }

  void Overview::releaseDeckSlot(OutputState& state, DeckSlot& slot) {
    detachDeckSlot(state, slot);
    slot.workspace = DeckSlot::kSpare;
    slot.key = nullptr;
    slot.ready = false;
    slot.live = false;
    slot.shown = false;
    wlr_scene_node_set_enabled(&slot.face->node, false);
    // The spare keeps its bake's buffers; the face must not hold one of them. It renders nothing until it is used.
    wlr_scene_buffer_set_buffer(slot.face, nullptr);
    setPictureSecure(slot, false);
    andromedafx_card_bake_set_frozen(slot.bake, true);
  }

  void Overview::ghostDeckSlot(OutputState& state, DeckSlot& slot) {
    detachDeckSlot(state, slot);
    andromedafx_card_bake_set_frozen(slot.bake, true);
    slot.workspace = DeckSlot::kGhost;
    startLeaving({.owner = slot.key});
  }

  void Overview::destroyDeckSlot(OutputState& state, DeckSlot& slot) {
    releaseDeckSlot(state, slot);
    slot.baked.disconnect();
    slot.frameDue.disconnect();
    wlr_scene_node_destroy(&slot.face->node);
    andromedafx_card_bake_destroy(slot.bake);
    wlr_scene_node_destroy(&slot.tree->node);
    if (slot.index < m_deckPlaces.size()) {
      m_deckPlaces[slot.index] = false;
    }
    std::erase_if(state.deck, [&slot](const std::unique_ptr<DeckSlot>& candidate) { return candidate.get() == &slot; });
  }

  void Overview::releaseDeck(OutputState& state) {
    while (!state.deck.empty()) {
      destroyDeckSlot(state, *state.deck.back());
    }
    if (state.deckTree != nullptr) {
      wlr_scene_node_destroy(&state.deckTree->node);
      state.deckTree = nullptr;
    }
    bool left = false;
    for (const auto& card : state.cards) {
      left = left || card->deckDrawn || card->deckGated;
      card->inDeck = false;
      card->frameOutput = nullptr;
      card->deckArea.reset();
      card->deckGated = false;
      card->deckDrawn = false;
    }
    if (left) {
      m_context.model.ports.activity->scheduleSuspensionSync();
    }
    state.deckPicks.clear();
    if (state.deckSelection != nullptr) {
      wlr_scene_node_destroy(&state.deckSelection->node);
      state.deckSelection = nullptr;
    }
    state.plusLast.reset();
    state.plusGhost.reset();
  }

  void Overview::driveCardFilter(Card& card) {
    const double filter = m_filter.empty() || cardMatches(card) ? 1.0 : kFilterMissOpacity;
    if (filter != card.filter.target()) {
      drive(card.filter, filter, filter > card.filter.current() ? Tokens::springFade : Tokens::springFadeOut);
    }
  }

  void Overview::layoutDeck(OutputState& state, const View* liveTarget, bool reflowed) {
    ANDROMEDA_ZONE("Overview::layoutDeck");
    const wlr_box& outputBox = state.outputBox;
    const ov::Input& in = state.placedInput;
    const double p = m_progress;
    // Reduced motion (rulebook 7.8) moves nothing: the deck changes place halfway, while the cards are faded out.
    const bool reduceMotion = appearanceSettings().reduceMotion;
    const double unfold = std::clamp(reduceMotion ? (p < 0.5 ? 0.0 : 1.0) : p, 0.0, 1.0);
    const float motionFade = reduceMotion ? static_cast<float>(std::clamp(std::abs(1.0 - 2.0 * p), 0.0, 1.0)) : 1.0F;
    const ov::DeckPlacement deck = ov::placeDeck(in, state.rowScroll.current(), unfold);
    const size_t count = state.workspaceBackgrounds.size();
    const float appear = static_cast<float>(std::clamp(m_appearOpacity.current(), 0.0, 1.0));

    // A structural change (a desktop added or removed) moves each card from where it was drawn on the reflow springs;
    // a card with no earlier place fades in where it belongs.
    const WorkspaceGroup* group = state.output->workspaceGroup();
    const auto& animation = animationSettings();
    const bool animated = m_active && animation.enabled && (reduceMotion || animation.overview.enabled);
    const bool settled = unfold >= kUnfolded;
    // A removed desktop and the + card fade out where they were drawn, once the deck has unfolded.
    const bool ghosting = animated && settled && group != nullptr;
    const auto workspaceKey = [&](size_t index) -> const void* {
      const Workspace* workspace = group != nullptr ? group->workspaceAt(index) : nullptr;
      return workspace != nullptr ? static_cast<const void*>(workspace)
                                  : static_cast<const void*>(&state.workspaceBackgrounds[index]);
    };
    const auto toLocal = [&outputBox](ov::Rect rect) {
      rect.x -= outputBox.x;
      rect.y -= outputBox.y;
      return rect;
    };
    const auto slideOf = [&](const ReflowKey& key, const ov::Rect& bounds, ov::Rect& drawn) {
      ov::Rect target = bounds;
      target.x += outputBox.x;
      target.y += outputBox.y;
      const bool known = m_shownRects.contains(key);
      const ov::Rect shown = reflowRect(key, target, reflowed);
      if (reflowed && !known && animated && !m_reflows.contains(key)) {
        Crossfade& fade = m_reflows[key].emplace<Crossfade>();
        fade.from = target;
        fade.phase = Crossfade::Phase::In;
        fade.opacity.snap(0.0);
        fade.opacity.steerSpring(1.0, motionSpring(Tokens::springFade));
        scheduleFrames();
      }
      drawn = toLocal(shown);
      Slide slide;
      slide.scale = target.w > 0.0 ? shown.w / target.w : 1.0;
      slide.dx = shown.x + 0.5 * shown.w - (target.x + 0.5 * target.w);
      slide.dy = shown.y + 0.5 * shown.h - (target.y + 0.5 * target.h);
      slide.opacity = reflowOpacity(key);
      return slide;
    };

    state.cardsHorizontal = true;
    state.mainBox.reset();
    state.workspaceViews.assign(count, WorkspaceView{});
    state.placement.filter = deck.filter;
    state.placement.plus.reset();
    state.thumbAlpha = appear;
    state.plusCard.reset();
    const ReflowKey plusKey{.owner = &state};
    Slide plusSlide;
    if (deck.plus.has_value()) {
      ov::Rect drawn;
      if (deck.plus->visible) {
        stopLeaving(plusKey);
      }
      plusSlide = slideOf(plusKey, deck.plus->bounds, drawn);
      if (deck.plus->visible) {
        state.placement.plus = drawn;
        state.thumbAlpha = appear * static_cast<float>(deck.plus->opacity) * motionFade * plusSlide.opacity;
      }
    }
    if (state.frame.tree != nullptr) {
      wlr_scene_node_set_enabled(&state.frame.tree->node, false);
    }
    state.frameShadow.hide();

    std::vector<const ov::DeckCard*> visible;
    std::vector<Slide> slides(count);
    for (const ov::DeckCard& dc : deck.cards) {
      if (dc.workspace >= count) {
        continue;
      }
      ov::Rect drawn;
      const Workspace* workspace = group != nullptr ? group->workspaceAt(dc.workspace) : nullptr;
      Slide& slide = slides[dc.workspace];
      if (workspace != nullptr && dc.visible) {
        stopLeaving({.owner = workspace});
      }
      slide = workspace != nullptr ? slideOf({.owner = workspace}, dc.bounds, drawn) : Slide{};
      if (workspace == nullptr) {
        drawn = dc.bounds;
      }
      const wlr_box box = layoutBox(drawn, outputBox);
      state.workspaceViews[dc.workspace] = {
          .box = box,
          .flat = layoutBox(flatRect(dc, slide), outputBox),
          .fit = {dc.scale * slide.scale, static_cast<double>(box.x), static_cast<double>(box.y)},
          .kind = ov::CardKind::Frame,
          .shown = dc.visible,
          .opacity = static_cast<float>(dc.opacity) * motionFade * slide.opacity,
          .placed = dc.bounds,
          .rect = drawn,
      };
      if (dc.visible && dc.opacity > 0.0) {
        visible.push_back(&dc);
      }
    }
    std::ranges::sort(visible, [](const ov::DeckCard* a, const ov::DeckCard* b) {
      return std::abs(a->distance) < std::abs(b->distance);
    });

    // A slot follows its workspace to a new index. A card that scrolls out of the band keeps its live pose and goes
    // spare when its distance opacity reaches 0; only a removed desktop that was showing its image fades as a ghost.
    std::vector<const void*> keys(count);
    for (size_t index = 0; index < count; ++index) {
      keys[index] = workspaceKey(index);
    }
    std::vector<DeckSlot*> slotOf(count, nullptr);

    // Desktops just beyond the cards in view, nearest first. One already holding a slot stays baked, so a glide back
    // finds it ready; while the row glides, one more is baked per layout on the side it travels toward, so the card
    // that enters the view next is ready before it appears. A settled deck bakes nothing ahead.
    std::vector<const ov::DeckCard*> beyond;
    for (const ov::DeckCard& dc : deck.cards) {
      if (dc.workspace < count
          && !(dc.visible && dc.opacity > 0.0)
          && dc.width > 0.0
          && std::abs(dc.distance) <= ov::kDeckVisibleCutoff + kPrewarmReach) {
        beyond.push_back(&dc);
      }
    }
    std::ranges::sort(beyond, [](const ov::DeckCard* a, const ov::DeckCard* b) {
      return std::abs(a->distance) < std::abs(b->distance);
    });
    const auto holdsSlot = [&](const ov::DeckCard* dc) {
      return std::ranges::any_of(state.deck, [&](const std::unique_ptr<DeckSlot>& slot) {
        return slot->workspace != DeckSlot::kSpare
            && slot->workspace != DeckSlot::kGhost
            && slot->key == keys[dc->workspace];
      });
    };
    std::vector<const ov::DeckCard*> warmed;
    for (const ov::DeckCard* dc : beyond) {
      if (warmed.size() < kWarmSlots && holdsSlot(dc)) {
        warmed.push_back(dc);
      }
    }
    if (state.rowScroll.animating() && warmed.size() < kWarmSlots) {
      const double travel = state.rowScroll.target() - state.rowScroll.current();
      const auto next = std::ranges::find_if(beyond, [&](const ov::DeckCard* dc) {
        return (dc->distance > 0.0) == (travel > 0.0) && !holdsSlot(dc);
      });
      if (next != beyond.end()) {
        warmed.push_back(*next);
      }
    }
    std::vector<const ov::DeckCard*> baked = visible;
    baked.insert(baked.end(), warmed.begin(), warmed.end());
    std::vector<bool> warmOf(count, false);
    for (const ov::DeckCard* dc : warmed) {
      warmOf[dc->workspace] = true;
    }
    for (const auto& slot : std::vector<DeckSlot*>(
             state.deck
             | std::views::transform([](const auto& slot) { return slot.get(); })
             | std::ranges::to<std::vector>()
         )) {
      if (slot->workspace == DeckSlot::kSpare) {
        continue;
      }
      if (slot->workspace == DeckSlot::kGhost) {
        if (!leaving({.owner = slot->key})) {
          releaseDeckSlot(state, *slot);
        }
        continue;
      }
      const auto drawn =
          std::ranges::find_if(baked, [&](const ov::DeckCard* dc) { return keys[dc->workspace] == slot->key; });
      if (drawn != baked.end()) {
        slot->workspace = (*drawn)->workspace;
        slotOf[slot->workspace] = slot;
      } else if (
          ghosting
          && !slot->live
          && slot->ready
          && slot->shown
          && slot->poseOpacity >= kGhostMinOpacity
          && std::ranges::find(keys, slot->key) == keys.end()
      ) {
        ghostDeckSlot(state, *slot);
      } else {
        releaseDeckSlot(state, *slot);
      }
    }
    for (const ov::DeckCard* dc : baked) {
      if (slotOf[dc->workspace] == nullptr) {
        slotOf[dc->workspace] = acquireDeckSlot(state, dc->workspace, keys[dc->workspace]);
      }
    }
    // The chosen card zooms between the desktop and the deck: live while it does, so it is never a soft texture, and
    // baked only once the deck has settled.
    std::vector<bool> liveOf(count, false);
    for (const ov::DeckCard* dc : visible) {
      liveOf[dc->workspace] = slotOf[dc->workspace] != nullptr && !settled && std::abs(dc->distance) < kChosenDistance;
    }

    const auto& workspaceFill = colorSettings().overview.workspaceBackground;
    // The card's wallpaper is opaque from the first frame; the unfold moves and fades the card, never its content.
    const std::array<float, 4> fill = tint(workspaceFill, 1.0);
    const double outputScale = std::max(1.0, static_cast<double>(state.output->wlr()->scale));
    const wlr_box origin{};
    const double cornerRadius = static_cast<double>(Tokens::radiusR12) * appearanceSettings().cornerScale * unfold;
    for (size_t index = 0; index < count; ++index) {
      const WorkspaceBackground& background = state.workspaceBackgrounds[index];
      DeckSlot* slot = slotOf[index];
      if (background.tree == nullptr) {
        continue;
      }
      if (slot == nullptr) {
        wlr_scene_node_set_enabled(&background.tree->node, false);
        continue;
      }
      if (liveOf[index]) {
        if (background.tree->node.parent != state.tree) {
          wlr_scene_node_reparent(&background.tree->node, state.tree);
        }
        wlr_scene_node_set_enabled(&background.tree->node, true);
        const WorkspaceView& view = state.workspaceViews[index];
        layoutMirrored(
            state, background, view.box, view.fit.s, static_cast<int>(std::lround(cornerRadius)),
            tint(workspaceFill, view.opacity), view.opacity, false
        );
        continue;
      }
      if (background.tree->node.parent != slot->tree) {
        wlr_scene_node_reparent(&background.tree->node, slot->tree);
      }
      wlr_scene_node_lower_to_bottom(&background.tree->node);
      wlr_scene_node_set_enabled(&background.tree->node, true);
      layoutMirrored(state, background, {0, 0, outputBox.width, outputBox.height}, 1.0, 0, fill, 1.0F, false);
    }

    // Where a window's place on its desktop's card lies on the screen, in layout coordinates: the flat box around the
    // window's corners seen through the card's tilt.
    const auto returnTarget = [&](const Card& card, size_t workspace) -> std::optional<ov::Rect> {
      const ov::DeckCard& dc = deck.cards[workspace];
      const ov::Rect window = localRect(card.view->presentedBox(), outputBox);
      if (!dc.visible || in.width <= 0.0 || in.height <= 0.0) {
        return std::nullopt;
      }
      double left = std::numeric_limits<double>::infinity();
      double top = left;
      double right = -left;
      double bottom = -left;
      for (const auto& [u, v] :
           {std::pair{window.x, window.y},
            {window.x + window.w, window.y},
            {window.x + window.w, window.y + window.h},
            {window.x, window.y + window.h}}) {
        const std::optional<ov::Point> point = ov::projectDeckPoint(dc, u / in.width, v / in.height);
        if (!point.has_value()) {
          return std::nullopt;
        }
        left = std::min(left, point->x);
        top = std::min(top, point->y);
        right = std::max(right, point->x);
        bottom = std::max(bottom, point->y);
      }
      return ov::Rect{left + outputBox.x, top + outputBox.y, right - left, bottom - top};
    };

    std::vector<wlr_scene_node*> liveCards;
    for (size_t k = 0; k < state.cards.size(); ++k) {
      Card& card = *state.cards[k];
      card.deckArea.reset();
      if (card.thumb != nullptr) {
        card.thumb->opacity = 0.0F;
        layoutCard(*card.thumb, liveTarget);
      }
      const ov::WindowPlace* place = k < state.placeOf.size() ? state.placeOf[k] : nullptr;
      const bool gated = &card != dragCard()
          && place != nullptr
          && place->workspace < deck.cards.size()
          && !deck.cards[place->workspace].inBand;
      card.deckGated = gated;
      const ReflowKey returnKey{.owner = card.view};
      std::optional<ov::Rect> flying;
      if (&card != dragCard()
          && place != nullptr
          && place->workspace < deck.cards.size()
          && ((m_return.has_value() && m_return->view.get() == card.view) || m_reflows.contains(returnKey))) {
        if (const auto target = returnTarget(card, place->workspace)) {
          const ov::Rect shown = reflowRect(returnKey, *target, reflowed);
          if (m_reflows.contains(returnKey)) {
            flying = shown;
          }
        }
      }
      if (&card == dragCard() || flying.has_value()) {
        card.inDeck = false;
        card.frameOutput = nullptr;
        if (flying.has_value()) {
          // A released window flies flat over the deck to its place, then joins its card's bake.
          if (card.tree->node.parent != m_tree) {
            wlr_scene_node_reparent(&card.tree->node, m_tree);
          }
          wlr_scene_node_raise_to_top(&card.tree->node);
          const wlr_box& world = card.view->presentedBox();
          card.scale = world.width > 0 ? flying->w / world.width : 1.0;
          card.box = {
              static_cast<int>(std::lround(flying->x)), static_cast<int>(std::lround(flying->y)),
              std::max(1, static_cast<int>(std::lround(flying->w))),
              std::max(1, static_cast<int>(std::lround(flying->h)))
          };
        } else {
          placeDragCard(card);
        }
        driveCardFilter(card);
        card.opacity =
            static_cast<float>(card.filter.current()) * (flying.has_value() ? reflowOpacity(returnKey) : 1.0F);
        card.cut.reset();
        layoutCard(card, liveTarget);
        continue;
      }
      DeckSlot* slot = place != nullptr && place->workspace < count ? slotOf[place->workspace] : nullptr;
      if (slot == nullptr || !laidOut(card.view)) {
        card.inDeck = false;
        card.frameOutput = nullptr;
        card.opacity = 0.0F;
        layoutCard(card, liveTarget);
        continue;
      }
      if (liveOf[place->workspace]) {
        // The desktop's windows on the card, scaled with it and cut to the desktop's edge.
        if (card.tree->node.parent != state.tree) {
          wlr_scene_node_reparent(&card.tree->node, state.tree);
        }
        const WorkspaceView& view = state.workspaceViews[place->workspace];
        const ov::Rect window = localRect(card.view->presentedBox(), outputBox);
        const double s = view.fit.s;
        card.inDeck = true;
        card.frameOutput = nullptr;
        card.box =
            layoutBox({view.rect.x + window.x * s, view.rect.y + window.y * s, window.w * s, window.h * s}, outputBox);
        card.scale = s;
        const ov::Insets cut{
            std::max(0.0, -window.y), std::max(0.0, window.x + window.w - in.width),
            std::max(0.0, window.y + window.h - in.height), std::max(0.0, -window.x)
        };
        card.cut = cut == ov::Insets{} ? std::nullopt : std::optional<ov::Insets>{cut};
        card.deckArea = wlr_box{view.box.x - card.box.x, view.box.y - card.box.y, view.box.width, view.box.height};
        card.deckRadius = static_cast<int>(std::lround(cornerRadius));
        driveCardFilter(card);
        card.opacity = place->opacity > 0.0 ? static_cast<float>(card.filter.current()) * view.opacity : 0.0F;
        layoutCard(card, liveTarget);
        if (card.tree->node.enabled) {
          liveCards.push_back(&card.tree->node);
        }
        continue;
      }
      if (card.tree->node.parent != slot->tree) {
        wlr_scene_node_reparent(&card.tree->node, slot->tree);
      }
      card.inDeck = true;
      card.frameOutput = slot->bake->output;
      // The desktop at its own size: the card's texture is what shrinks it.
      const ov::Rect desk = localRect(card.view->presentedBox(), outputBox);
      card.box = layoutBox(desk, origin);
      card.scale = 1.0;
      card.cut.reset();
      driveCardFilter(card);
      // A warm desktop is placed at no opacity (it is not in view); its window still bakes if it is on the output.
      const bool shownInBake = warmOf[place->workspace] ? !card.view->minimized()
              && desk.x < outputBox.width
              && desk.x + desk.w > 0
              && desk.y < outputBox.height
              && desk.y + desk.h > 0
                                                        : place->opacity > 0.0;
      card.opacity = shownInBake ? static_cast<float>(card.filter.current()) : 0.0F;
      layoutCard(card, liveTarget);
    }
    bool drawnChanged = false;
    for (const auto& card : state.cards) {
      drawnChanged = drawnChanged || card->deckDrawn == card->deckGated;
      card->deckDrawn = !card->deckGated;
    }
    if (drawnChanged) {
      m_context.model.ports.activity->scheduleSuspensionSync();
    }

    // The shadow of the elevation token E3 under every card, one key and one contact.
    const ShadowStyle shadows = shadowStyle(Tokens::elevationE3);
    const bool light = appearanceSettings().scheme == ColorScheme::Light;
    const Tokens::Scheme& scheme = light ? Tokens::schemeLight : Tokens::schemeDark;
    const std::array<float, 4> edge = unpacked(scheme.edge);
    const std::array<float, 4> ink = unpacked(scheme.label1);
    const std::array<float, 4> accent = unpacked(scheme.accent);

    // A card seen through its homography with its slide: lengths are card pixels, a screen length over the card's
    // scale, and `cardWidth` x `cardHeight` its flat size in them.
    const auto perspectiveOf = [&](const ov::DeckCard& dc, const Slide& slide, float cardWidth, float cardHeight,
                                   double ring, float hairline, const std::array<float, 4>& hairlineColor,
                                   bool dropTarget = false) {
      const double drawnScale = dc.scale * slide.scale;
      const auto cardPx = [drawnScale](double screen) { return static_cast<float>(screen / drawnScale); };
      wlr_scene_buffer_perspective persp{};
      toLayout(dc.homography, outputBox, persp.homography);
      ov::Rect layoutBounds = dc.bounds;
      layoutBounds.x += outputBox.x;
      layoutBounds.y += outputBox.y;
      applySlide(persp.homography, slide, layoutBounds);
      persp.card_width = cardWidth;
      persp.card_height = cardHeight;
      std::ranges::fill(persp.corner_radii, cardPx(cornerRadius));
      if (dropTarget) {
        persp.border_width = cardPx(kDropRingWidth);
        premultiplied(persp.border_color, accent, 1.0F);
        persp.halo_width = cardPx(kDropHaloWidth);
        premultiplied(persp.halo_color, accent, kDropHaloAlpha);
      } else if (ring > 0.004) {
        persp.border_width = cardPx(kRingWidth);
        premultiplied(persp.border_color, ink, static_cast<float>(ring));
      }
      persp.hairline_width = cardPx(hairline);
      premultiplied(persp.hairline_color, hairlineColor, 1.0F);
      const auto addShadow = [&](int offsetY, int blur, ShadowOpacity opacity) {
        if (persp.shadow_count >= 2 || (opacity.dark <= 0.0F && opacity.light <= 0.0F)) {
          return;
        }
        wlr_scene_buffer_perspective_shadow& shadow = persp.shadows[persp.shadow_count++];
        shadow.offset_y = cardPx(offsetY);
        // The token's blur is a CSS blur radius; the shader takes the Gaussian's sigma, half of it.
        shadow.blur_sigma = cardPx(0.5 * blur);
        const std::array<float, 4> color = schemeShadowColor(opacity);
        std::ranges::copy(color, shadow.color);
        shadow.color[3] *= static_cast<float>(unfold);
      };
      addShadow(shadows.offsetY, shadows.softness, shadows.opacity);
      addShadow(shadows.contactOffsetY, shadows.contactSoftness, shadows.contactOpacity);
      return persp;
    };

    // The card as drawn, with the slide in its homography, for the pointer to be unprojected through.
    const auto deckPickOf = [](const ov::DeckCard& dc,
                               const wlr_scene_buffer_perspective& persp) -> std::optional<DeckPick> {
      DeckPick pick{.card = dc, .radius = static_cast<double>(persp.corner_radii[0])};
      std::ranges::copy(persp.homography, pick.card.homography.begin());
      const auto inverse = ov::invertHomography(pick.card.homography);
      if (!inverse.has_value()) {
        return std::nullopt;
      }
      pick.card.inverseHomography = *inverse;
      return pick;
    };

    // The window the keyboard selected, while the ring shows: its ring is a quad with no content over the centre card,
    // the card's homography taken to the window's rect, so it follows the card's pose and scale.
    const Card* selected = nullptr;
    size_t selectedWorkspace = 0;
    if (m_focusRing == FocusRing::Shown && interactive() && liveTarget != nullptr) {
      for (size_t k = 0; k < state.cards.size() && selected == nullptr; ++k) {
        const Card& card = *state.cards[k];
        const ov::WindowPlace* place = k < state.placeOf.size() ? state.placeOf[k] : nullptr;
        if (card.view == liveTarget
            && card.role == CardRole::Window
            && place != nullptr
            && laidOut(card.view)
            && cardMatches(card)) {
          selected = &card;
          selectedWorkspace = place->workspace;
        }
      }
    }
    const auto drawSelection = [&](const ov::DeckCard& dc, const Slide& slide, float opacity) -> wlr_scene_node* {
      wlr_buffer* clear = clearPixel();
      if (clear == nullptr) {
        return nullptr;
      }
      if (state.deckSelection == nullptr) {
        state.deckSelection = wlr_scene_buffer_create(state.tree, nullptr);
        if (state.deckSelection == nullptr) {
          return nullptr;
        }
        state.deckSelection->point_accepts_input = rejectInput;
        wlr_scene_buffer_set_filter_mode(state.deckSelection, WLR_SCALE_FILTER_BILINEAR);
        wlr_scene_buffer_set_buffer(state.deckSelection, clear);
      }
      const View* view = selected->view;
      const bool decorated = view->decorated() && !view->currentFullscreen() && !view->maximizedToEdges();
      const ov::Rect window = localRect(view->presentedBox(), outputBox);
      const double border = decorated ? view->decorationBorderWidth() + view->decorationOuterBorderWidth() : 0;
      const double title = view->titleBarHeight();
      const double drawnScale = dc.scale * slide.scale;
      const auto cardPx = [drawnScale](double screen) { return static_cast<float>(screen / drawnScale); };
      const double reach = border + cardPx(kSelectionGap);
      const double x = window.x - reach;
      const double y = window.y - title - reach;
      const double w = window.w + 2.0 * reach;
      const double h = window.h + title + 2.0 * reach;
      wlr_scene_buffer_perspective ring = perspectiveOf(
          dc, slide, static_cast<float>(outputBox.width), static_cast<float>(outputBox.height), 0.0, 0.0F, edge
      );
      ring.shadow_count = 0;
      ring.card_width = static_cast<float>(w);
      ring.card_height = static_cast<float>(h);
      const int windowRadius = decorated ? view->decorationCornerRadius() : 0;
      std::ranges::fill(
          ring.corner_radii, windowRadius > 0 ? static_cast<float>(windowRadius) + cardPx(kSelectionGap) : 0.0F
      );
      ring.border_width = cardPx(kRingWidth);
      premultiplied(ring.border_color, accent, 1.0F);
      ring.hollow = true;
      // The card's unit square to the ring's: the same step the quad's own corners take.
      const double scaleX = w / outputBox.width;
      const double scaleY = h / outputBox.height;
      const double shiftX = x / outputBox.width;
      const double shiftY = y / outputBox.height;
      for (int row = 0; row < 3; ++row) {
        const float a = ring.homography[3 * row];
        const float b = ring.homography[3 * row + 1];
        ring.homography[3 * row] = static_cast<float>(a * scaleX);
        ring.homography[3 * row + 1] = static_cast<float>(b * scaleY);
        ring.homography[3 * row + 2] += static_cast<float>(a * shiftX + b * shiftY);
      }
      wlr_scene_buffer_set_opacity(state.deckSelection, opacity);
      const bool posed = wlr_scene_buffer_set_perspective(state.deckSelection, &ring);
      return posed ? &state.deckSelection->node : nullptr;
    };

    const bool plusDrawn = deck.plus.has_value() && deck.plus->visible && deck.plus->scale > 0.0;
    if (!plusDrawn) {
      if (state.plusLast.has_value()) {
        if (ghosting && state.plusLast->opacity >= kGhostMinOpacity) {
          state.plusGhost = state.plusLast;
          startLeaving(plusKey);
        }
        state.plusLast.reset();
      }
      if (state.plusGhost.has_value()) {
        if (leaving(plusKey)) {
          ov::ChromePlusCard ghost = *state.plusGhost;
          ghost.opacity *= reflowOpacity(plusKey);
          state.plusCard = ghost;
        } else {
          state.plusGhost.reset();
        }
      }
    } else {
      const ov::DeckCard& dc = *deck.plus;
      ov::ChromePlusCard plus;
      plus.card = perspectiveOf(
          dc, plusSlide, static_cast<float>(dc.width / dc.scale), static_cast<float>(dc.height / dc.scale), 0.0, 1.0F,
          unpacked(scheme.stroke)
      );
      plus.width = static_cast<float>(dc.width * plusSlide.scale);
      plus.height = static_cast<float>(dc.height * plusSlide.scale);
      plus.opacity = static_cast<float>(dc.opacity) * motionFade * plusSlide.opacity;
      plus.flat = layoutBox(flatRect(dc, plusSlide), outputBox);
      state.plusCard = plus;
      state.plusLast = plus;
      state.plusGhost.reset();
    }

    // Every card that draws a face, far to near: the visible ones and the ghosts fading out where they were.
    struct Pose {
      double distance;
      DeckSlot* slot;
      const ov::DeckCard* card;
    };
    std::vector<Pose> order;
    for (const ov::DeckCard* card : visible) {
      if (DeckSlot* slot = slotOf[card->workspace]; slot != nullptr) {
        order.push_back({card->distance, slot, card});
      }
    }
    for (const auto& slot : state.deck) {
      if (slot->workspace == DeckSlot::kGhost) {
        order.push_back({slot->poseDistance, slot.get(), nullptr});
      }
    }
    std::ranges::stable_sort(order, [](const Pose& a, const Pose& b) {
      return std::abs(a.distance) < std::abs(b.distance);
    });

    std::vector<wlr_scene_node*> faces;
    bool selectionDrawn = false;
    state.deckPicks.clear();
    for (const Pose& pose : order | std::views::reverse) {
      DeckSlot* slot = pose.slot;
      if (pose.card == nullptr) {
        const float opacity = slot->poseOpacity * static_cast<float>(reflowOpacity({.owner = slot->key}));
        wlr_scene_buffer_set_opacity(slot->face, opacity);
        const bool posed = opacity >= kHiddenOpacity && wlr_scene_buffer_set_perspective(slot->face, &slot->pose);
        wlr_scene_node_set_enabled(&slot->face->node, posed);
        if (posed) {
          faces.push_back(&slot->face->node);
        }
        continue;
      }
      const ov::DeckCard& dc = *pose.card;
      slot->region = planeRegion(slot->index, outputBox.width, outputBox.height);
      if (liveOf[dc.workspace]) {
        // The live desktop is the card's content: the face is its frame, a clear texture with the baked card's shadow,
        // ring and hairline.
        wlr_buffer* clear = clearPixel();
        if (clear == nullptr) {
          wlr_scene_node_set_enabled(&slot->face->node, false);
          slot->shown = false;
          continue;
        }
        if (!slot->live) {
          slot->live = true;
          slot->ready = false;
          andromedafx_card_bake_set_frozen(slot->bake, true);
          wlr_scene_buffer_set_buffer(slot->face, clear);
          setPictureSecure(*slot, false);
          wlr_scene_buffer_set_source_box(slot->face, nullptr);
        }
      } else {
        if (slot->live) {
          slot->live = false;
          wlr_scene_buffer_set_buffer(slot->face, nullptr);
          andromedafx_card_bake_set_frozen(slot->bake, false);
        }
        slot->scale = static_cast<float>(deck.restScale * outputScale);
        andromedafx_card_bake_set_region(slot->bake, &slot->region, slot->scale);
        andromedafx_card_bake_flush(slot->bake);
        if (!slot->ready) {
          wlr_scene_node_set_enabled(&slot->face->node, false);
          slot->shown = false;
          continue;
        }
      }

      const Slide& slide = slides[dc.workspace];
      const double ring = std::abs(dc.distance) < 0.5 ? std::clamp(1.0 - 2.0 * std::abs(dc.distance), 0.0, 1.0)
              * std::clamp((unfold - kRingUnfoldFrom) / (1.0 - kRingUnfoldFrom), 0.0, 1.0)
                                                      : 0.0;
      const bool dropTarget =
          group != nullptr && m_dropThumb != nullptr && group->workspaceAt(dc.workspace) == m_dropThumb.get();
      wlr_scene_buffer_perspective persp = perspectiveOf(
          dc, slide, static_cast<float>(outputBox.width), static_cast<float>(outputBox.height), ring, kHairlineWidth,
          edge, dropTarget
      );
      persp.hollow = slot->live;

      const float opacity = static_cast<float>(dc.opacity) * motionFade * slide.opacity;
      wlr_scene_buffer_set_opacity(slot->face, opacity);
      const bool posed = opacity >= kHiddenOpacity && wlr_scene_buffer_set_perspective(slot->face, &persp);
      if (posed) {
        if (auto pick = deckPickOf(dc, persp)) {
          state.deckPicks.push_back(std::move(*pick));
        }
      }
      wlr_scene_node_set_enabled(&slot->face->node, posed);
      slot->pose = persp;
      slot->poseOpacity = opacity;
      slot->poseDistance = dc.distance;
      slot->shown = posed;
      if (!posed) {
        continue;
      }
      if (slot->live) {
        // The frame draws over the desktop it frames.
        const WorkspaceBackground& background = state.workspaceBackgrounds[dc.workspace];
        if (background.tree != nullptr && background.tree->node.enabled) {
          faces.push_back(&background.tree->node);
        }
        wlr_scene_node* content = nullptr;
        wl_list_for_each(content, &state.tree->children, link) {
          if (std::ranges::find(liveCards, content) != liveCards.end()) {
            faces.push_back(content);
          }
        }
      }
      faces.push_back(&slot->face->node);
      if (selected != nullptr && dc.workspace == selectedWorkspace) {
        if (wlr_scene_node* ring = drawSelection(dc, slide, opacity)) {
          faces.push_back(ring);
          selectionDrawn = true;
        }
      }
    }
    if (state.deckSelection != nullptr) {
      wlr_scene_node_set_enabled(&state.deckSelection->node, selectionDrawn);
    }
    for (const ov::DeckCard* dc : warmed) {
      DeckSlot* slot = slotOf[dc->workspace];
      if (slot == nullptr) {
        continue;
      }
      if (slot->live) {
        slot->live = false;
        wlr_scene_buffer_set_buffer(slot->face, nullptr);
        andromedafx_card_bake_set_frozen(slot->bake, false);
      }
      wlr_scene_node_set_enabled(&slot->face->node, false);
      slot->shown = false;
      slot->region = planeRegion(slot->index, outputBox.width, outputBox.height);
      slot->scale = static_cast<float>(deck.restScale * outputScale);
      andromedafx_card_bake_set_region(slot->bake, &slot->region, slot->scale);
      andromedafx_card_bake_flush(slot->bake);
    }
    // The loop drew far to near; a point belongs to the nearest card that covers it.
    std::ranges::reverse(state.deckPicks);
    // Far cards first, so a near one draws over them; restacked only when the order changed, as a raise damages.
    std::vector<wlr_scene_node*> stacked;
    wlr_scene_node* child = nullptr;
    wl_list_for_each(child, &state.tree->children, link) {
      if (std::ranges::find(faces, child) != faces.end()) {
        stacked.push_back(child);
      }
    }
    if (stacked != faces) {
      for (wlr_scene_node* face : faces) {
        wlr_scene_node_raise_to_top(face);
      }
    }

    size_t spares = 0;
    for (const auto& slot : state.deck) {
      spares += slot->workspace == DeckSlot::kSpare ? 1U : 0U;
    }
    for (size_t at = state.deck.size(); at-- > 0 && spares > kSpareSlots;) {
      if (state.deck[at]->workspace == DeckSlot::kSpare) {
        destroyDeckSlot(state, *state.deck[at]);
        --spares;
      }
    }
  }

} // namespace andromeda
