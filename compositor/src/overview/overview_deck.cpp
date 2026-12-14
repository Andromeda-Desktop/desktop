#include "overview/overview_internal.h"
#include "scene/surface_shadow.h"
#include "server/dsk_surface.h"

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
    constexpr double kUnfolded = 0.999;
    // The chosen card, the one that zooms in and out of the desktop: its pose is flat and unrotated.
    constexpr double kChosenDistance = 1e-6;
    // A card that left the view fades out as a ghost only when its fade is visible, not at a fraction of one level.
    constexpr float kGhostMinOpacity = 0.1F;
    constexpr float kRingWidth = 2.0F;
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

  wlr_buffer* Overview::clearPixel() {
    if (m_clearPixel == nullptr) {
      cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
      m_clearPixel = imageBuffer(surface);
      cairo_surface_destroy(surface);
    }
    return m_clearPixel;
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
        m_server->scene(), wl_display_get_event_loop(m_server->display()), m_server->allocator(), m_server->renderer()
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
    state.deck.push_back(std::move(slot));
    return state.deck.back().get();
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
      m_server->dropCloseSnapshot(id);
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
    for (const auto& card : state.cards) {
      card->inDeck = false;
      card->frameOutput = nullptr;
      card->deckArea.reset();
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
    const bool reduceMotion = config().appearance.reduceMotion;
    const double unfold = std::clamp(reduceMotion ? (p < 0.5 ? 0.0 : 1.0) : p, 0.0, 1.0);
    const float motionFade = reduceMotion ? static_cast<float>(std::clamp(std::abs(1.0 - 2.0 * p), 0.0, 1.0)) : 1.0F;
    const ov::DeckPlacement deck = ov::placeDeck(in, state.rowScroll.current(), unfold);
    const size_t count = state.workspaceBackgrounds.size();
    const float appear = static_cast<float>(std::clamp(m_appearOpacity.current(), 0.0, 1.0));

    // A structural change (a desktop added or removed) moves each card from where it was drawn on the reflow springs;
    // a card with no earlier place fades in where it belongs.
    const WorkspaceGroup* group = state.output->workspaceGroup();
    const auto& animation = config().animation;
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
          std::ranges::find_if(visible, [&](const ov::DeckCard* dc) { return keys[dc->workspace] == slot->key; });
      if (drawn != visible.end()) {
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
    for (const ov::DeckCard* dc : visible) {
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

    const auto& workspaceFill = config().colors.overview.workspaceBackground;
    // The card's wallpaper is opaque from the first frame; the unfold moves and fades the card, never its content.
    const std::array<float, 4> fill = tint(workspaceFill, 1.0);
    const double outputScale = std::max(1.0, static_cast<double>(state.output->wlr()->scale));
    const wlr_box origin{};
    const double cornerRadius = static_cast<double>(Tokens::radiusR12) * config().appearance.cornerScale * unfold;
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

    std::vector<wlr_scene_node*> liveCards;
    for (size_t k = 0; k < state.cards.size(); ++k) {
      Card& card = *state.cards[k];
      card.deckArea.reset();
      if (card.thumb != nullptr) {
        card.thumb->opacity = 0.0F;
        layoutCard(*card.thumb, liveTarget);
      }
      const ov::WindowPlace* place = k < state.placeOf.size() ? state.placeOf[k] : nullptr;
      if (&card == dragCard()) {
        card.inDeck = false;
        card.frameOutput = nullptr;
        placeDragCard(card);
        driveCardFilter(card);
        card.opacity = static_cast<float>(card.filter.current());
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
      card.box = layoutBox(localRect(card.view->presentedBox(), outputBox), origin);
      card.scale = 1.0;
      card.cut.reset();
      driveCardFilter(card);
      card.opacity = place->opacity > 0.0 ? static_cast<float>(card.filter.current()) : 0.0F;
      layoutCard(card, liveTarget);
    }

    // The shadow of the elevation token E3 under every card, one key and one contact.
    const ShadowStyle shadows = shadowStyle(Tokens::elevationE3);
    const bool light = config().appearance.scheme == ColorScheme::Light;
    const Tokens::Scheme& scheme = light ? Tokens::schemeLight : Tokens::schemeDark;
    const std::array<float, 4> edge = unpacked(scheme.edge);
    const std::array<float, 4> ink = unpacked(scheme.label1);

    // A card seen through its homography with its slide: lengths are card pixels, a screen length over the card's
    // scale, and `cardWidth` x `cardHeight` its flat size in them.
    const auto perspectiveOf = [&](const ov::DeckCard& dc, const Slide& slide, float cardWidth, float cardHeight,
                                   double ring, float hairline, const std::array<float, 4>& hairlineColor) {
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
      if (ring > 0.004) {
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
      const wlr_scene_buffer_perspective persp = perspectiveOf(
          dc, slide, static_cast<float>(outputBox.width), static_cast<float>(outputBox.height), ring, kHairlineWidth,
          edge
      );

      const float opacity = static_cast<float>(dc.opacity) * motionFade * slide.opacity;
      wlr_scene_buffer_set_opacity(slot->face, opacity);
      const bool posed = opacity >= kHiddenOpacity && wlr_scene_buffer_set_perspective(slot->face, &persp);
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
    }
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
