#pragma once

#include "render/scene/node.h"
#include "ui/controls/check_motion.h"
#include "ui/controls/focus_ring.h"
#include "ui/style.h"

#include <functional>

class Box;
class InputArea;

class RadioButton : public Node {
public:
  RadioButton();

  void setChecked(bool checked);
  void setEnabled(bool enabled);
  void setOnChange(std::function<void(bool)> callback);
  void setScale(float scale);

  [[nodiscard]] bool checked() const noexcept { return m_checked; }
  [[nodiscard]] bool enabled() const noexcept { return m_enabled; }
  [[nodiscard]] bool hovered() const noexcept;
  [[nodiscard]] bool pressed() const noexcept;

private:
  void doLayout(Renderer& renderer) override;
  void selectFromInput();
  void applyState();
  void applyMark();
  void syncFocusRing();

  Box* m_outer = nullptr;
  Box* m_checkedOuter = nullptr;
  Box* m_dot = nullptr;
  InputArea* m_inputArea = nullptr;
  std::function<void(bool)> m_onChange;
  CheckMotion m_mark;
  FocusRing m_focusRing;
  bool m_checked = false;
  bool m_enabled = true;
  float m_scale = Style::interfaceScale();
};
