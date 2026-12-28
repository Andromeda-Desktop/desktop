#include "scene/effect_slots.h"

#include "config/config.h"
#include "config/resolve.h"
#include "core/animation_loop.h"
#include "core/log.h"
#include "model/model_context.h"
#include "output/identity.h"
#include "output/output.h"
#include "output/screens.h"
#include "view/view.h"
#include "view/windows.h"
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
      for (const auto& view : m_model.windows.all()) {
        if (view->mapped()) {
          slots.push_back(&view->effectSlot(pool.kind));
        }
      }
    } else if (pool.kind == EffectKind::Screen) {
      for (const auto& output : m_model.screens.all()) {
        slots.push_back(&output->screenEffectSlot());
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
    for (const auto& view : m_model.windows.all()) {
      if (view->mapped()) {
        add(view->effectSlot(EffectKind::Border));
        add(view->effectSlot(EffectKind::Window));
      }
    }
    for (const auto& output : m_model.screens.all()) {
      add(output->screenEffectSlot());
    }
    add(m_cursor);
    return selectors;
  }

  std::vector<View*> EffectSlots::sortedViews() const {
    std::vector<View*> sorted;
    for (const auto& view : m_model.windows.all()) {
      if (view->mapped()) {
        sorted.push_back(view.get());
      }
    }
    std::ranges::stable_sort(sorted, [](const View* lhs, const View* rhs) {
      const char* left = lhs->extForeignIdentifier();
      const char* right = rhs->extForeignIdentifier();
      if (left == nullptr || right == nullptr) {
        return left != nullptr && right == nullptr;
      }
      return std::string_view(left) < std::string_view(right);
    });
    return sorted;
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

  void EffectSlots::resolveOutput(Output& output) {
    EffectSlot& slot = output.screenEffectSlot();
    const OutputRule* rule = findOutputRule(config(), output.identity());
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
    for (View* view : sortedViews()) {
      const char* id = view->extForeignIdentifier();
      const std::string owner = "window " + std::string(id != nullptr ? id : "<unidentified>");
      prune(view->effectSlot(EffectKind::Border), EffectKind::Border, owner);
      prune(view->effectSlot(EffectKind::Window), EffectKind::Window, owner);
    }
    std::vector<Output*> sorted;
    for (const auto& output : m_model.screens.all()) {
      prune(output->screenEffectSlot(), EffectKind::Screen, "output " + std::string(output->identity().connector));
      sorted.push_back(output.get());
    }
    std::ranges::sort(sorted, {}, [](const Output* output) { return output->identity().connector; });
    prune(m_cursor, EffectKind::Cursor, "cursor");
    for (Output* output : sorted) {
      resolveOutput(*output);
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
