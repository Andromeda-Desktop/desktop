#pragma once

#include "core/signal.h"
#include "ui/controls/color_swatch_preview.h"
#include "ui/controls/flex.h"
#include "ui/style.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class Box;
class InputArea;
class Glyph;
class Label;
class ColorSwatchPreviewStrip;
class RectNode;

class Select : public Flex {
public:
  Select();
  ~Select() override;

  void setOptions(std::vector<std::string> options);
  void setSelectedIndex(std::size_t index);
  void setSelectedIndexSilently(std::size_t index);
  void clearSelection();
  void setEnabled(bool enabled);
  void setSurfaceOpacity(float opacity);
  void setPlaceholder(std::string_view placeholder);
  void setFontSize(float size);
  void setControlHeight(float height);
  void setHorizontalPadding(float padding);
  void setGlyphSize(float size);
  // The corners of the field, for one that stands beside round buttons.
  void setFieldRadius(float radius);
  // A value in a row: its own width, label_2 text, no chevron, and a field only under the pointer or focus.
  void setPlain();
  void setOptionIndicators(std::vector<ColorSpec> colors);
  void setColorSwatchPreviews(std::vector<ColorSwatchPreview> previews);
  void setNotifyOnReselect(bool enabled);
  void setOptionSubtitles(std::vector<std::string> subtitles);
  void setSeparatorBefore(std::size_t index);
  // Accent rows after the options ("Add Printer…"); picking one runs onAction and keeps the selection.
  void setActions(std::vector<std::string> labels, std::function<void(std::size_t)> onAction);
  void setOnSelectionChanged(std::function<void(std::size_t, std::string_view)> callback);

  [[nodiscard]] std::size_t selectedIndex() const noexcept { return m_selectedIndex; }
  [[nodiscard]] std::string_view selectedText() const noexcept;
  [[nodiscard]] bool enabled() const noexcept { return m_enabled; }
  [[nodiscard]] bool open() const noexcept { return m_open; }
  // Opens or closes the menu as a click on the field would; does nothing while disabled.
  void toggleOpen();

private:
  static constexpr std::size_t npos = static_cast<std::size_t>(-1);

  void doLayout(Renderer& renderer) override;
  LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override;
  void doArrange(Renderer& renderer, const LayoutRect& rect) override;
  void syncTriggerText();
  void applyVisualState();
  void onPaletteToneChanged() override { applyVisualState(); }
  void animateCaret(bool open);
  void setSelectedIndexInternal(std::size_t index, bool notify);
  void handleKey(std::uint32_t sym, std::uint32_t utf32, std::uint32_t modifiers, bool pressed);
  void closeMenu();
  void openPopupDropdown();

  RectNode* m_triggerBackground = nullptr;
  Box* m_triggerIndicator = nullptr;
  ColorSwatchPreviewStrip* m_triggerPreview = nullptr;
  Label* m_triggerLabel = nullptr;
  Glyph* m_triggerGlyph = nullptr;
  InputArea* m_triggerArea = nullptr;

  std::vector<std::string> m_options;
  std::size_t m_selectedIndex = npos;
  std::string m_placeholder;
  float m_surfaceOpacity = 1.0F;
  bool m_enabled = true;
  bool m_plain = false;
  bool m_open = false;
  float m_caretProgress = 0.0F;
  std::uint32_t m_caretAnimId = 0;
  float m_fixedWidth = 0.0F;
  float m_fontSize = Style::scaledDefault(Style::fontSizeBody);
  float m_controlHeight = Style::scaledDefault(Style::controlHeight);
  float m_horizontalPadding = Style::scaledDefault(Style::spaceMd);
  float m_glyphSize = Style::scaledDefault(14.0F);
  std::optional<float> m_fieldRadius;
  std::vector<ColorSpec> m_indicatorColors;
  std::vector<ColorSwatchPreview> m_optionSwatchPreviews;
  bool m_notifyOnReselect = false;
  std::vector<std::string> m_optionSubtitles;
  std::size_t m_separatorBefore = npos;
  std::vector<std::string> m_actions;
  std::function<void(std::size_t)> m_onAction;
  Signal<>::ScopedConnection m_paletteConn;
  Signal<>::ScopedConnection m_inputBordersConn;

  std::function<void(std::size_t, std::string_view)> m_onSelectionChanged;
  // The dropdown answers after its fade, which may outlive this select (a rebuild while it fades).
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
