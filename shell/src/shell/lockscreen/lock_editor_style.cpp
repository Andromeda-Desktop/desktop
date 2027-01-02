// The settings of a picked widget in the lock screen editor: the panel the desktop has, where the clock's card goes.
#include "config/config_service.h"
#include "shell/desktop/clock_model.h"
#include "shell/desktop/widget_catalogue.h"
#include "shell/editor/widget_style.h"
#include "shell/editor/widget_style_panel.h"
#include "shell/lockscreen/lock_editor.h"
#include "ui/controls/select_dropdown_popup.h"

#include <algorithm>
#include <utility>

LockEditorFree::Item* LockEditor::styledItem() {
  const int index = m_freeState.selected;
  // A tab has its own tools for what is picked.
  if (m_tab.has_value() || m_allFonts || index < 0 || index >= static_cast<int>(m_draft.placed.size())) {
    return nullptr;
  }
  return &m_draft.placed[static_cast<std::size_t>(index)];
}

void LockEditor::layoutStyle(Renderer& renderer) {
  const LockEditorFree::Item* item = styledItem();
  if (item != nullptr && (!m_styleSpecs || m_styleSpecs->item != *item)) {
    m_styleSpecs = StyleSpecs{
        .item = *item,
        .specs = desktop_edit::lockStyleSpecs(item->saved(m_connector, m_width, m_height, m_scale), m_config->config()),
    };
  }
  const bool wanted = item != nullptr && !m_styleSpecs->specs.empty();
  if (m_style != nullptr && (!wanted || m_style->id() != item->id)) {
    m_selects->closeSelectDropdown();
    m_style.reset();
  }
  if (!wanted) {
    return;
  }
  if (m_style == nullptr) {
    m_style = std::make_unique<WidgetStylePanel>(
        *m_styleGroup, m_dispatcher,
        WidgetStylePanel::Actions{
            .change = [this](const std::string& key, WidgetSettingValue value) { changeStyle(key, std::move(value)); },
            .settle = [this](const std::string&) { settled(); },
        }
    );
  }
  std::vector<settings::WidgetSettingSpec> specs = m_styleSpecs->specs;
  if (const auto depth = std::ranges::find(specs, "behind", [](const auto& spec) { return spec.schema.key; });
      depth != specs.end()) {
    depth->note = depthNoteOf(*item);
  }
  m_styleGroup->setVisible(!m_free.dragging());
  const AuthRect right = m_chrome->cardRoom(false);
  const AuthRect left = m_chrome->cardRoom(true);
  m_style->sync(
      renderer,
      {
          .id = item->id,
          .title = desktop_edit::widgetName(item->type),
          .specs = std::move(specs),
          .settings = item->settings,
          .width = right.w,
          .scale = m_scale,
      }
  );
  if (!m_dispatcher.pointerCaptured()) {
    const auto hidden = [&](const AuthRect& room) {
      return std::max(0.0F, std::min(room.right(), item->box.right()) - std::max(room.x, item->box.x));
    };
    m_styleLeft = hidden(left) < hidden(right);
  }
  const AuthRect& room = m_styleLeft ? left : right;
  m_style->place(renderer, {room.x, room.y, room.w, std::min(m_style->fullHeight(), room.h)});
}

bool LockEditor::styleCovers(float x, float y) const {
  return m_style != nullptr && m_styleGroup->visible() && m_style->box().has_value()
      && AuthRect{m_style->box()->x, m_style->box()->y, m_style->box()->width, m_style->box()->height}.contains(x, y);
}

void LockEditor::changeStyle(const std::string& key, WidgetSettingValue value) {
  LockEditorFree::Item* item = styledItem();
  if (item == nullptr) {
    return;
  }
  change("style " + item->id + " " + key);
  item->settings = desktop_edit::withSetting(item->type, std::move(item->settings), key, std::move(value));
  if (desktop_clock::drawn(item->type, item->settings)) {
    fitText(*item);
  }
}
