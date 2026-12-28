#pragma once

#include "model/window_effects_port.h"
#include "view/registry.h"

#include <memory>
#include <span>
#include <vector>

namespace andromeda {

  class CloseSnapshots;
  class ScratchpadManager;

  // Every window, the scratchpads that hold some of them, and the pictures closed ones leave behind.
  class Windows final : public WindowEffectsPort {
  public:
    Windows();
    ~Windows();
    Windows(const Windows&) = delete;
    Windows& operator=(const Windows&) = delete;

    [[nodiscard]] ViewRegistry& registry() { return m_registry; }
    [[nodiscard]] const ViewRegistry& registry() const { return m_registry; }
    [[nodiscard]] std::span<const std::unique_ptr<View>> all() const { return m_registry.all(); }
    // Mapped windows in stable foreign-identifier order, those without one last.
    [[nodiscard]] std::vector<View*> sorted() const;
    [[nodiscard]] std::vector<WindowEffectSlots> effectSlots() const override;

    // Re-send every window's output scale, popups included. Run after anything that changes an output's
    // scale or moves surfaces between outputs outside setWorkspace; the notifies dedup, so extra calls are cheap.
    void refreshScales();

    // Both come after the scene exists. Scratchpads are null before that and once teardown dropped them.
    void attachScratchpads(std::unique_ptr<ScratchpadManager> scratchpads);
    void dropScratchpads();
    [[nodiscard]] ScratchpadManager* scratchpads() const { return m_scratchpads.get(); }
    void attachCloseSnapshots(std::unique_ptr<CloseSnapshots> snapshots);
    [[nodiscard]] CloseSnapshots& closeSnapshots() const { return *m_closeSnapshots; }

  private:
    ViewRegistry m_registry;
    std::unique_ptr<CloseSnapshots> m_closeSnapshots;
    std::unique_ptr<ScratchpadManager> m_scratchpads;
  };

} // namespace andromeda
