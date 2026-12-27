#pragma once

#include "store_parts.h"

#include "ui/controls/virtual_list_view.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// New releases, or every app of a place: rows of apps in columns. Only the rows in view are built, and the next part of
// the list is asked for before its end is reached. It takes each part in place, so the scroll stays where it is.
class StoreList final : public VirtualListView, private VirtualListAdapter {
public:
  // `rows`: how many apps the visit asked for; it grows with each part and outlives the list.
  StoreList(StoreParts& parts, std::string place, std::string order, std::uint32_t& rows, std::size_t columns,
            float columnGap);

  // Takes what the store has of the list now, and waits for the next answer.
  void take();
  // Asks for the next part when the end is near.
  void more();
  // Runs with the number of apps in the whole list, at each part.
  void setOnTotal(std::function<void(std::uint32_t total)> callback) { m_onTotal = std::move(callback); }

private:
  [[nodiscard]] std::size_t itemCount() const override;
  [[nodiscard]] std::uint64_t itemRevision(std::size_t index) const override;
  [[nodiscard]] bool itemsShareHeight() const override { return true; }
  [[nodiscard]] float measureItem(Renderer& renderer, std::size_t index, float width) override;
  [[nodiscard]] std::unique_ptr<Node> createItem() override;
  void bindItem(Renderer& renderer, Node& item, std::size_t index, float width, bool hovered) override;

  StoreParts& m_parts;
  std::string m_place;
  std::string m_order;
  std::uint32_t& m_rows;
  std::size_t m_columns;
  float m_columnGap;
  std::vector<StoreApp> m_apps;
  std::function<void(std::uint32_t)> m_onTotal;
};
