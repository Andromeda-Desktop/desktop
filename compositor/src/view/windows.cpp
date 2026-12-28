#include "view/windows.h"

#include "layer/layer_surface.h"
#include "view/close_snapshots.h"
#include "view/view.h"
#include "workspace/scratchpad.h"

#include <algorithm>
#include <ranges>
#include <string_view>
#include <utility>

namespace andromeda {

  Windows::Windows() = default;

  Windows::~Windows() = default;

  void Windows::addLayerSurface(std::unique_ptr<LayerSurface> surface) {
    m_layerSurfaces.push_back(std::move(surface));
  }

  void Windows::removeLayerSurface(const LayerSurface* surface) {
    std::erase_if(m_layerSurfaces, [surface](const std::unique_ptr<LayerSurface>& entry) {
      return entry.get() == surface;
    });
  }

  void Windows::clearLayerSurfaces() { m_layerSurfaces.clear(); }

  void Windows::raiseStatusSurfaces() {
    LayerSurface::RaisedStack raised;
    for (const auto rank : {LayerSurface::Stacking::Cover, LayerSurface::Stacking::Status}) {
      for (const auto& layer : m_layerSurfaces | std::views::reverse) {
        if (layer->stacking() == rank) {
          layer->raiseUnder(raised);
        }
      }
    }
  }

  void Windows::refreshScales() {
    for (const auto& view : m_registry.all()) {
      view->notifyOutputScale();
    }
    for (const auto& layer : m_layerSurfaces) {
      layer->notifyOutputScale();
    }
  }

  std::vector<View*> Windows::sorted() const {
    std::vector<View*> sorted;
    for (const auto& view : m_registry.all()) {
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

  std::vector<WindowEffectSlots> Windows::effectSlots() const {
    std::vector<WindowEffectSlots> slots;
    for (View* view : sorted()) {
      const char* id = view->extForeignIdentifier();
      slots.push_back({
          .id = id != nullptr ? id : "",
          .border = view->effectSlot(EffectKind::Border),
          .window = view->effectSlot(EffectKind::Window),
      });
    }
    return slots;
  }

  void Windows::attachScratchpads(std::unique_ptr<ScratchpadManager> scratchpads) {
    m_scratchpads = std::move(scratchpads);
  }

  void Windows::dropScratchpads() { m_scratchpads.reset(); }

  void Windows::attachCloseSnapshots(std::unique_ptr<CloseSnapshots> snapshots) {
    m_closeSnapshots = std::move(snapshots);
  }

} // namespace andromeda
