#pragma once

#include "render/scene/node.h"
#include "ui/controls/check_motion.h"
#include "ui/controls/focus_ring.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <functional>
#include <optional>

class Box;
class Glyph;
class InputArea;

class Checkbox : public Node {
public:
  Checkbox();

  void setChecked(bool checked);
  void setEnabled(bool enabled);
  void setOnChange(std::function<void(bool)> callback);
  void setScale(float scale);
  void setCheckedColors(std::optional<ColorSpec> fill, std::optional<ColorSpec> border, std::optional<ColorSpec> glyph);

  [[nodiscard]] bool checked() const noexcept { return m_checked; }
  [[nodiscard]] bool enabled() const noexcept { return m_enabled; }
  [[nodiscard]] bool hovered() const noexcept;
  [[nodiscard]] bool pressed() const noexcept;
  [[nodiscard]] InputArea* focusArea() const noexcept { return m_inputArea; }

  using Motion = CheckMotion::Motion;
  [[nodiscard]] Motion motion() const { return m_mark.motion(*this); }
  void continueFrom(const Motion& motion) {
    m_mark.continueFrom(*this, motion, m_checked, [this] { applyMark(); });
  }

private:
  void doLayout(Renderer& renderer) override;
  void toggleFromInput();
  void applyState();
  void applyMark();
  void syncFocusRing();

  Box* m_box = nullptr;
  Box* m_checkedBox = nullptr;
  Glyph* m_checkGlyph = nullptr;
  InputArea* m_inputArea = nullptr;
  std::function<void(bool)> m_onChange;
  std::optional<ColorSpec> m_checkedFill;
  std::optional<ColorSpec> m_checkedBorder;
  std::optional<ColorSpec> m_checkedGlyph;
  CheckMotion m_mark;
  FocusRing m_focusRing;
  bool m_checked = false;
  bool m_enabled = true;
  float m_scale = Style::interfaceScale();
};
