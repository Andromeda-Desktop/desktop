#pragma once

#include <memory>
#include <span>
#include <vector>

namespace andromeda {

  class LayerSurface;

  // Every layer surface that exists.
  class LayerSurfaces {
  public:
    LayerSurfaces();
    ~LayerSurfaces();
    LayerSurfaces(const LayerSurfaces&) = delete;
    LayerSurfaces& operator=(const LayerSurfaces&) = delete;

    [[nodiscard]] std::span<const std::unique_ptr<LayerSurface>> all() const { return m_surfaces; }
    void add(std::unique_ptr<LayerSurface> surface);
    void remove(const LayerSurface* surface);
    void clear();
    // Puts every status surface back on top of its layer, and every cover above them (LayerSurface::Stacking).
    void raiseStatus();
    // Puts every surface of the bottom layer into its tree, in the order they were made (LayerSurface::homeTree).
    void restackBottom();
    // True while a surface that covers the desktop to arrange it is mapped.
    [[nodiscard]] bool arrangesDesktop() const;
    // Re-send every layer surface's output scale; Windows::refreshScales does it for the windows.
    void refreshScales();

  private:
    std::vector<std::unique_ptr<LayerSurface>> m_surfaces;
  };

} // namespace andromeda
