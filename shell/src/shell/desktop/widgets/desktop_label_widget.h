#pragma once

#include "shell/desktop/desktop_widget.h"
#include "ui/palette.h"

#include <string>

class Label;

class DesktopLabelWidget : public DesktopWidget {
public:
  struct Options {
    std::string title = "Title";
    std::string description;
    ColorSpec color = colorSpecFromRole(ColorRole::Label1);
    float opacity = 1.0F;
    bool shadow = true;
  };

  explicit DesktopLabelWidget(Options options);

  void create() override;
  void layout(Renderer& renderer) override;
  // On the desktop the text wraps at its box and is as large as fits there.
  void setGridBox(float width, float height) override;
  bool applySetting(
      const std::string& key, const WidgetSettingValue& value,
      const std::unordered_map<std::string, WidgetSettingValue>& allSettings, Renderer& renderer
  ) override;

private:
  void doLayout(Renderer& renderer) override;
  // How much larger than its own size the text can be before its longest word leaves a line `width` wide.
  [[nodiscard]] float wordFit(Renderer& renderer, float width) const;
  void onFontFamilyChanged(const std::string& family, Renderer& renderer) override;
  void applyLabelColors();
  void applyShadow();

  std::string m_title;
  std::string m_description;
  ColorSpec m_color;
  float m_opacity = 1.0F;
  bool m_shadow;
  // The width the text wraps at in a grid box; 0: it has its own.
  float m_wrapWidth = 0.0F;
  bool m_onGrid = false;
  Label* m_titleLabel = nullptr;
  Label* m_descriptionLabel = nullptr;
};
