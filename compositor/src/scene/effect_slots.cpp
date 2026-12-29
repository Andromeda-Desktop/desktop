#include "scene/effect_slots.h"

#include "config/config.h"
#include "config/resolve.h"
#include "core/animation_loop.h"
#include "core/log.h"
#include "model/model_context.h"
#include "model/window_effects_port.h"
#include "scene/effect_screens.h"
#include "settings/identity.h"
#include "wlr.h"

#include <algorithm>
#include <cassert>

namespace andromeda {
  namespace {
    constexpr Logger kLog("effects");
  } // namespace

  EffectHoldCounts EffectSlots::holdCounts(const EffectPool& pool, const EffectSlot* excluded) const {
    assert(!m_model.animation.handlingOutputFrame());
    std::vector<const EffectSlot*> slots;
    if (pool.kind == EffectKind::Border || pool.kind == EffectKind::Window) {
      for (const WindowEffectSlots& window : m_model.ports.windowEffects->effectSlots()) {
        slots.push_back(pool.kind == EffectKind::Border ? &window.border : &window.window);
      }
    } else if (pool.kind == EffectKind::Screen) {
      const EffectScreens& screens = *m_model.ports.effectScreens;
      for (size_t index = 0; index < screens.effectScreenCount(); ++index) {
        slots.push_back(&screens.effectScreen(index).screenEffectSlot());
      }
    } else if (pool.kind == EffectKind::Cursor) {
      slots.push_back(&m_cursor);
    }
    return effectPoolHoldCounts(pool, slots, excluded);
  }

  std::vector<std::string> EffectSlots::runtimeSelectors() const {
    std::vector<std::string> selectors;
    const auto add = [&](const EffectSlot& slot) {
      if (slot.runtimeSelector) {
        selectors.push_back(*slot.runtimeSelector);
      }
    };
    for (const WindowEffectSlots& window : m_model.ports.windowEffects->effectSlots()) {
      add(window.border);
      add(window.window);
    }
    const EffectScreens& screens = *m_model.ports.effectScreens;
    for (size_t index = 0; index < screens.effectScreenCount(); ++index) {
      add(screens.effectScreen(index).screenEffectSlot());
    }
    add(m_cursor);
    return selectors;
  }

  void EffectSlots::resolve(EffectSlot& slot, EffectKind kind, bool active) {
    const Effects& settings = config().effects;
    EffectHoldCounts counts;
    // Restoring a cached member never needs a walk of other owners.
    if (const EffectPool* pool = findEffectPool(settings, slot.selector());
        active && pool != nullptr && pool->kind == kind && !pool->members.empty()) {
      const auto remembered = slot.history.find(pool->name);
      const bool rememberedValid =
          remembered != slot.history.end() && std::ranges::contains(pool->members, remembered->second);
      if (!std::ranges::contains(pool->members, slot.name) && !rememberedValid) {
        counts = holdCounts(*pool, &slot);
      }
    }
    m_selection.resolve(slot, settings, kind, counts, active);
  }

  void EffectSlots::resolveOutput(EffectScreen& screen) {
    EffectSlot& slot = screen.screenEffectSlot();
    const OutputRule* rule = findOutputRule(config(), screen.identity());
    const bool overridden = rule != nullptr && rule->screenEffect.has_value();
    slot.configuredSelector = overridden ? *rule->screenEffect : config().effects.screen;
    slot.configuredSource = overridden ? EffectSelectorSource::Rule : EffectSelectorSource::Default;
    resolve(slot, EffectKind::Screen);
  }

  void EffectSlots::resolveCursor() {
    m_cursor.configuredSelector = config().effects.cursor;
    resolve(m_cursor, EffectKind::Cursor);
  }

  void EffectSlots::reconcile() {
    const Effects& settings = config().effects;
    m_selection.reconcile(settings);
    const auto prune = [&](EffectSlot& slot, EffectKind kind, std::string_view owner) {
      if (const auto dropped = m_selection.prune(slot, settings, kind)) {
        kLog.warn("{}: dropping invalid {} effect override '{}'", owner, effectKindName(kind), *dropped);
      }
    };
    for (const WindowEffectSlots& window : m_model.ports.windowEffects->effectSlots()) {
      const std::string owner = "window " + std::string(!window.id.empty() ? window.id : "<unidentified>");
      prune(window.border, EffectKind::Border, owner);
      prune(window.window, EffectKind::Window, owner);
    }
    std::vector<EffectScreen*> sorted;
    const EffectScreens& screens = *m_model.ports.effectScreens;
    for (size_t index = 0; index < screens.effectScreenCount(); ++index) {
      EffectScreen& screen = screens.effectScreen(index);
      prune(screen.screenEffectSlot(), EffectKind::Screen, "output " + std::string(screen.identity().connector));
      sorted.push_back(&screen);
    }
    std::ranges::sort(sorted, {}, [](const EffectScreen* screen) { return screen->identity().connector; });
    prune(m_cursor, EffectKind::Cursor, "cursor");
    for (EffectScreen* screen : sorted) {
      resolveOutput(*screen);
    }
    resolveCursor();
  }

  EffectSlotActionResult
  EffectSlots::apply(EffectSlot& slot, EffectKind kind, EffectSlotAction action, std::string_view argument) {
    std::string_view selector = argument;
    if (action == EffectSlotAction::Reset) {
      selector = slot.configuredSelector;
    } else if (argument.empty()) {
      selector = slot.selector();
    }
    const EffectPool* pool = findEffectPool(config().effects, selector);
    const EffectHoldCounts counts = pool != nullptr ? holdCounts(*pool, &slot) : EffectHoldCounts{};
    return m_selection.apply(slot, config().effects, kind, action, argument, counts);
  }
} // namespace andromeda
