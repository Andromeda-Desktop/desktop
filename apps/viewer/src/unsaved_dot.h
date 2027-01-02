#pragma once

#include "ui/controls/box.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace viewer {

  // On the row or tab of a document with changes that are in no file yet. It leaves the list with its row.
  class UnsavedDot final : public Box {
  public:
    UnsavedDot(const std::shared_ptr<std::vector<UnsavedDot*>>& all, std::uint64_t of) : document(of), m_all(all) { all->push_back(this); }
    ~UnsavedDot() override {
      if (const auto all = m_all.lock()) {
        std::erase(*all, this);
      }
    }
    const std::uint64_t document;

  private:
    std::weak_ptr<std::vector<UnsavedDot*>> m_all;
  };

} // namespace viewer
