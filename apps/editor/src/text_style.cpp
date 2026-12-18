#include "text_style.h"
#include "syntax.h"

#include "design_tokens.h"
#include "ui/builders.h"
#include "ui/controls/label.h"
#include "ui/style.h"

#include <algorithm>

namespace editor {

  std::string monoFamily(const EditorSettings& settings) {
    return settings.font.empty() ? std::string(Tokens::fontMono) : settings.font;
  }

  bool isThemed(const desk::themes::ThemeSpec& scheme) {
    const auto* builtin = std::get_if<desk::themes::Theme>(&scheme);
    return builtin == nullptr || *builtin != desk::themes::Theme::System;
  }

  TextStyle textStyle(const EditorSettings& settings, const desk::themes::ThemeSpec& scheme, const Page& page, float scale) {
    TextStyle style;
    style.prose = page.language == "Markdown" && page.proseFont.value_or(settings.markdownInterfaceFont);
    style.family = style.prose ? std::string{} : monoFamily(settings);
    style.size = static_cast<float>(settings.size) * scale;
    style.scheme = scheme;
    style.palette = desk::themes::themePalette(scheme);
    style.themed = isThemed(scheme);
    return style;
  }

  void styleField(desk::text::DocumentInput& field, const TextStyle& style, const EditorSettings& settings,
                  const Page& page, std::function<void()> ready) {
    field.setFontFamily(style.family);
    field.setFontSize(style.size);
    field.setHangWraps(true);
    field.setTabWidth(page.indent.tabWidth);
    field.setLines(settings.wrap ? Input::Lines::Wrap : Input::Lines::NoWrap);
    if (style.themed) field.setTextColorOverride(style.palette.label1, style.palette.label2);
    else field.setTextColorOverride(std::nullopt, std::nullopt);
    field.setMarkup(syntax(page.language, !style.prose, std::move(ready), style.scheme));
  }

  Gutter lineNumbers(const TextStyle& style, const EditorSettings& settings, float width, float height) {
    auto node = ui::node({.width = width, .hitTestVisible = false, .clipChildren = true});
    std::vector<Label*> labels;
    const auto count =
        settings.lineNumbers ? static_cast<std::size_t>(std::min(160.0F, std::max(1.0F, height / style.size + 2))) : 0;
    const auto color = [style](bool current) {
      return style.themed ? fixedColorSpec(current ? style.palette.accent : style.palette.label2)
                          : colorSpecFromRole(current ? ColorRole::AccentText : ColorRole::Label2);
    };
    for (std::size_t i = 0; i < count; ++i) {
      auto label = ui::label({.fontSize = style.size,
                              .fontFamily = monoFamily(settings),
                              .color = color(false),
                              .width = width,
                              .height = style.size * Tokens::typeMono.line / Tokens::typeMono.size,
                              .maxLines = 1,
                              .textAlign = TextAlign::End,
                              .visible = false});
      labels.push_back(label.get());
      node->addChild(std::move(label));
    }
    return {std::move(node),
            [labels = std::move(labels), width, color](desk::text::DocumentInput& field,
                                                       const desk::text::Document& document, Renderer& measure) {
              const auto& text = document.text();
              const auto first = text.lineAt(field.firstByte());
              const auto end = field.firstByte() + field.value().size();
              const auto current = text.lineAt(field.selection().caret);
              std::size_t used = 0;
              for (auto line = first; line < text.lines() && line <= first + 160 && used < labels.size(); ++line) {
                const auto offset = text.lineStart(line);
                if (offset > end) break;
                const auto stop = field.visibleAt(offset);
                if (!stop) continue;
                auto* label = labels[used++];
                label->setText(std::to_string(line + 1));
                label->setVisible(true);
                label->setLineHeight(stop->height);
                label->measure(measure);
                label->setPosition(std::max(0.0F, width - label->width()), stop->y);
                label->setColor(color(line == current));
              }
              for (; used < labels.size(); ++used) labels[used]->setVisible(false);
            }};
  }

} // namespace editor
