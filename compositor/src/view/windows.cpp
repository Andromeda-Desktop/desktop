#include "view/windows.h"

#include "view/close_snapshots.h"
#include "view/view.h"
#include "workspace/scratchpad.h"

#include <algorithm>
#include <string_view>
#include <utility>

namespace andromeda {

  Windows::Windows() = default;

  Windows::~Windows() = default;

  void Windows::refreshScales() {
    for (const auto& view : m_registry.all()) {
      view->notifyOutputScale();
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
