#include "shell/row_clicks.h"

#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/checkbox.h"
#include "ui/controls/color_picker.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph_picker.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/radio_button.h"
#include "ui/controls/search_picker.h"
#include "ui/controls/segmented.h"
#include "ui/controls/select.h"
#include "ui/controls/slider.h"
#include "ui/controls/stepper.h"
#include "ui/controls/toggle.h"

namespace row_clicks {

  namespace {

    struct RowScan {
      int controls = 0;
      bool hasLabel = false;
      Node* control = nullptr;
      Node* holder = nullptr; // the row's direct child that holds the control
    };

    void scanRow(Node& node, Node* holder, RowScan& scan) {
      for (const auto& child : node.children()) {
        Node* top = holder != nullptr ? holder : child.get();
        if (isRowControl(child.get())) {
          ++scan.controls;
          scan.control = child.get();
          scan.holder = top;
        } else {
          scan.hasLabel = scan.hasLabel || dynamic_cast<Label*>(child.get()) != nullptr;
          scanRow(*child, top, scan);
        }
      }
    }

  } // namespace

  bool isRowControl(Node* node) {
    if (dynamic_cast<Label*>(node) != nullptr) {
      return false;
    }
    return dynamic_cast<Toggle*>(node) != nullptr || dynamic_cast<Select*>(node) != nullptr
        || dynamic_cast<Button*>(node) != nullptr || dynamic_cast<Input*>(node) != nullptr
        || dynamic_cast<Slider*>(node) != nullptr || dynamic_cast<Segmented*>(node) != nullptr
        || dynamic_cast<Stepper*>(node) != nullptr
        || dynamic_cast<Checkbox*>(node) != nullptr || dynamic_cast<RadioButton*>(node) != nullptr
        || dynamic_cast<ColorPicker*>(node) != nullptr || dynamic_cast<SearchPicker*>(node) != nullptr
        || dynamic_cast<GlyphPicker*>(node) != nullptr || dynamic_cast<InputArea*>(node) != nullptr;
  }

  std::function<void()> rowActivation(Node* control) {
    if (auto* toggle = dynamic_cast<Toggle*>(control)) {
      return [toggle] { toggle->activate(); };
    }
    if (auto* select = dynamic_cast<Select*>(control)) {
      return [select] { select->toggleOpen(); };
    }
    return {};
  }

  void bindRowClicks(Node& root, const std::function<bool(Node&)>& own) {
    if (isRowControl(&root) || (own && own(root))) {
      return;
    }
    auto* row = dynamic_cast<Flex*>(&root);
    if (row != nullptr && row->direction() == FlexDirection::Horizontal) {
      if (row->hasCover()) {
        return;
      }
      RowScan scan;
      scanRow(*row, nullptr, scan);
      if (scan.controls == 1 && scan.hasLabel) {
        if (std::function<void()> click = rowActivation(scan.control)) {
          scan.holder->setZIndex(2);
          row->setCover(ui::inputArea({.onClick = [click](const InputArea::PointerData&) { click(); }}));
          return;
        }
      }
    }
    for (const auto& child : root.children()) {
      bindRowClicks(*child, own);
    }
  }

} // namespace row_clicks
