#pragma once

#include "scene/effect_selection.h"

#include <string>
#include <string_view>
#include <vector>

namespace andromeda {

  class EffectScreen;
  struct ModelContext;

  // Which preset every effect slot shows. Windows and outputs keep their own slots; the cursor's slot lives here, with
  // the policy state all pools share. Hold counts are walked from the live owners, never stored.
  class EffectSlots {
  public:
    explicit EffectSlots(const ModelContext& model) : m_model(model) {}
    EffectSlots(const EffectSlots&) = delete;
    EffectSlots& operator=(const EffectSlots&) = delete;

    [[nodiscard]] EffectSlot& cursorSlot() { return m_cursor; }
    [[nodiscard]] const EffectSlot& cursorSlot() const { return m_cursor; }
    [[nodiscard]] EffectHoldCounts holdCounts(const EffectPool& pool, const EffectSlot* excluded = nullptr) const;
    [[nodiscard]] std::vector<std::string> runtimeSelectors() const;
    void resolve(EffectSlot& slot, EffectKind kind, bool active = true);
    void resolveOutput(EffectScreen& screen);
    // Takes the cursor's preset from the configuration.
    void resolveCursor();
    // The effect settings changed: prunes every slot, then resolves the outputs and the cursor.
    void reconcile();
    [[nodiscard]] EffectSlotActionResult
    apply(EffectSlot& slot, EffectKind kind, EffectSlotAction action, std::string_view argument);

  private:
    const ModelContext& m_model;
    EffectSelection m_selection;
    EffectSlot m_cursor;
  };

} // namespace andromeda
