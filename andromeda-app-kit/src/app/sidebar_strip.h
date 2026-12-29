#pragma once

#include "ui/controls/flex.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class SelectionList;
class StatusRow;

// What a narrow window keeps of a sidebar made of sections: a symbol for each, one under the other (rulebook §8).
struct SidebarSections {
  struct Section {
    std::string symbol;
    std::string name;
    bool operator==(const Section&) const = default;
  };
  std::vector<Section> sections;
  std::size_t selected = 0;
};

class SidebarStrip final : public Flex {
public:
  SidebarStrip(float scale, std::function<void(std::size_t)> onClick);

  // Returns the rows it dropped, for the input that may still point at them.
  std::unique_ptr<Node> show(const SidebarSections& what);
  // The section whose symbol is at that height; in the gap under one, still that one.
  [[nodiscard]] std::optional<std::size_t> at(float sceneX, float sceneY) const;

private:
  float m_scale;
  std::function<void(std::size_t)> m_onClick;
  std::vector<SidebarSections::Section> m_sections;
  SelectionList* m_list = nullptr;
  std::vector<StatusRow*> m_rows;
};
