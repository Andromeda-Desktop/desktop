#include "ui/controls/list_editor.h"

#include "i18n/i18n.h"
#include "ui/builders.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <memory>
#include <utility>

namespace {

  constexpr float kLabelCellWidth = 200.0F;
  constexpr float kFreeformInputWidth = 190.0F;
  constexpr const float& kItemRowHeight = Tokens::sizeRow;
  constexpr const float& kSuggestedAddHeight = Tokens::sizeControlM;
  constexpr float kVerticalGap = 2.0F;

  std::unique_ptr<Label> makeListLabel(std::string_view text, float scale) {
    return ui::label({
        .text = std::string(text),
        .fontSize = Style::fontSizeBody * scale,
        .color = colorSpecFromRole(ColorRole::Label1),
    });
  }

} // namespace

ListEditor::ListEditor() {
  setDirection(FlexDirection::Vertical);
  setAlign(FlexAlign::Stretch);
  setGap(kVerticalGap);
}

void ListEditor::setItems(std::vector<std::string> items) {
  m_items = std::move(items);
  rebuildRows();
}

void ListEditor::setSuggestedOptions(std::vector<ListEditorOption> options) {
  m_suggestedOptions = std::move(options);
  rebuildRows();
}

void ListEditor::setAddPlaceholder(std::string_view placeholder) {
  m_addPlaceholder = std::string(placeholder);
  rebuildRows();
}

void ListEditor::setScale(float scale) {
  m_scale = std::max(0.1F, scale);
  m_reorder.setScale(m_scale);
  setGap(kVerticalGap * m_scale);
  rebuildRows();
}

void ListEditor::setMaxItems(std::size_t maxItems) {
  m_maxItems = maxItems;
  rebuildRows();
}

void ListEditor::setOnAddRequested(std::function<void(std::string)> callback) {
  m_onAddRequested = std::move(callback);
}

void ListEditor::setOnRemoveRequested(std::function<void(std::size_t)> callback) {
  m_onRemoveRequested = std::move(callback);
}

void ListEditor::setOnMoveRequested(std::function<void(ReorderDrag::Move)> callback) {
  m_onMoveRequested = std::move(callback);
}

void ListEditor::setReorderTooltip(std::string tooltip) {
  m_reorderTooltip = std::move(tooltip);
  rebuildRows();
}

std::string ListEditor::labelForValue(std::string_view value) const {
  for (const auto& opt : m_suggestedOptions) {
    if (opt.value == value) {
      return opt.label;
    }
  }
  return std::string(value);
}

std::vector<ListEditorOption> ListEditor::remainingOptions() const {
  std::vector<ListEditorOption> remaining;
  remaining.reserve(m_suggestedOptions.size());
  for (const auto& opt : m_suggestedOptions) {
    if (!std::ranges::contains(m_items, opt.value)) {
      remaining.push_back(opt);
    }
  }
  return remaining;
}

void ListEditor::rebuildRows() {
  while (!children().empty()) {
    removeChild(children().back().get());
  }

  const float labelCellWidth = kLabelCellWidth * m_scale;
  const float itemRowHeight = kItemRowHeight * m_scale;
  const float suggestedAddHeight = kSuggestedAddHeight * m_scale;

  std::unique_ptr<Flex> addRow;
  const bool atCapacity = m_maxItems > 0 && m_items.size() >= m_maxItems;
  if (!atCapacity || !m_suggestedOptions.empty()) {
    addRow = ui::row({
        .align = FlexAlign::Center,
        .gap = Style::spaceSm * m_scale,
    });

    if (!m_suggestedOptions.empty()) {
      const auto remaining = remainingOptions();
      if (!remaining.empty()) {
        std::vector<std::string> remainingLabels;
        remainingLabels.reserve(remaining.size());
        for (const auto& opt : remaining) {
          remainingLabels.push_back(opt.label);
        }

        Select* selectPtr = nullptr;
        auto select = ui::select({
            .out = &selectPtr,
            .options = std::move(remainingLabels),
            .placeholder = m_addPlaceholder,
            .fontSize = Style::fontSizeCaption * m_scale,
            .controlHeight = suggestedAddHeight,
            .glyphSize = Style::fontSizeCaption * m_scale,
            .width = labelCellWidth,
            .height = suggestedAddHeight,
        });

        auto addBtn = ui::button({
            .glyph = "add",
            .name = i18n::tr("common.actions.add"),
            .glyphSize = Style::fontSizeCaption * m_scale,
            .enabled = !atCapacity,
            .variant = ButtonVariant::Ghost,
            .minWidth = suggestedAddHeight,
            .minHeight = suggestedAddHeight,
            .padding = Style::spaceXs * m_scale,
            .radius = Style::scaledRadiusSm(m_scale),
            .onClick = [this, selectPtr, remaining] {
              const std::size_t index = selectPtr->selectedIndex();
              if (index < remaining.size() && m_onAddRequested) {
                m_onAddRequested(remaining[index].value);
              }
            },
        });

        addRow->addChild(std::move(select));
        addRow->addChild(std::move(addBtn));
      } else {
        addRow.reset();
      }
    } else if (!atCapacity) {
      Input* addInputPtr = nullptr;
      auto addInput = ui::input({
          .out = &addInputPtr,
          .placeholder = m_addPlaceholder,
          .fontSize = Style::fontSizeBody * m_scale,
          .controlHeight = Style::controlHeight * m_scale,
          .horizontalPadding = Style::spaceSm * m_scale,
          .width = kFreeformInputWidth * m_scale,
          .height = Style::controlHeight * m_scale,
          .onSubmit = [this](const std::string& text) {
            if (!text.empty() && m_onAddRequested) {
              m_onAddRequested(text);
            }
          },
      });

      auto addBtn = ui::button({
          .glyph = "add",
          .name = i18n::tr("common.actions.add"),
          .glyphSize = Style::fontSizeBody * m_scale,
          .variant = ButtonVariant::Ghost,
          .minWidth = Style::controlHeight * m_scale,
          .minHeight = Style::controlHeight * m_scale,
          .padding = Style::spaceSm * m_scale,
          .radius = Style::scaledRadiusMd(m_scale),
          .onClick = [this, addInputPtr] {
            const auto& text = addInputPtr->value();
            if (!text.empty() && m_onAddRequested) {
              m_onAddRequested(text);
            }
          },
      });

      addRow->addChild(std::move(addInput));
      addRow->addChild(std::move(addBtn));
    }
  }

  if (m_maxItems > 0) {
    auto capacityLabel = ui::label({
        .text = std::to_string(m_items.size()) + "/" + std::to_string(m_maxItems),
        .fontSize = Style::fontSizeCaption * m_scale,
        .color = colorSpecFromRole(ColorRole::Label2),
    });
    if (addRow) {
      addRow->addChild(std::move(capacityLabel));
    } else {
      auto wrapper = ui::row({.align = FlexAlign::Center});
      wrapper->addChild(std::move(capacityLabel));
      addRow = std::move(wrapper);
    }
  }

  // Rows: a grab handle (when there is an order to change), the label, then the remove slot at the trailing edge.
  std::vector<Node*> rows;
  std::vector<Node*> separators;
  for (std::size_t i = 0; i < m_items.size(); ++i) {
    if (i > 0) {
      separators.push_back(addChild(ui::separator({.gradientEdges = false})));
    }
    auto itemRow = ui::row({
        .align = FlexAlign::Center,
        .gap = Style::spaceXs * m_scale,
        .minHeight = itemRowHeight,
        .fillWidth = true,
    });
    if (m_items.size() > 1) {
      itemRow->addChild(m_reorder.makeHandle(i, m_reorderTooltip));
    }
    auto label = makeListLabel(labelForValue(m_items[i]), m_scale);
    label->setFlexGrow(1.0F);
    itemRow->addChild(std::move(label));

    addRemoveButton(*itemRow, Tokens::sizeSymbolInline * m_scale, [this, i] {
      if (m_onRemoveRequested) {
        m_onRemoveRequested(i);
      }
    });

    rows.push_back(addChild(std::move(itemRow)));
  }
  m_reorder.attach(*this, std::move(rows), std::move(separators));

  if (addRow) {
    if (!m_items.empty()) {
      addChild(ui::separator({.gradientEdges = false}));
    }
    addChild(std::move(addRow));
  }

  markLayoutDirty();
}

void ListEditor::addRemoveButton(Flex& row, float size, std::function<void()> callback) {
  row.addChild(
      ui::button({
          .glyph = "close",
          .name = i18n::tr("common.actions.remove"),
          .glyphSize = size,
          .variant = ButtonVariant::Ghost,
          .minWidth = Tokens::sizeControlS * m_scale,
          .minHeight = Tokens::sizeControlS * m_scale,
          .padding = 0.0F,
          .radius = Style::scaledRadiusMd(m_scale),
          .onClick = std::move(callback),
      })
  );
}
