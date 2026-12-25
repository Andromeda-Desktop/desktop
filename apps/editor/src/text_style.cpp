#include "text_style.h"
#include "syntax.h"

#include "design_tokens.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/label.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>

namespace editor {
  namespace {
    constexpr float kCurrentLineAlpha = 0.08F;
    constexpr float kBracketAlpha = 0.3F;
    constexpr std::size_t kFoundBytes = 1024; // of one match, drawn row by row
    constexpr float kThemedGuideAlpha = 0.2F;
    constexpr float kThemedWhitespaceAlpha = 0.6F;
    constexpr float kAdvanceSample = 16.0F;
    constexpr std::string_view kNoLigatures = "liga 0, calt 0";

    float spacingFactor(LineSpacing spacing) {
      switch (spacing) {
      case LineSpacing::Compact: return 0.9F;
      case LineSpacing::Roomy: return 1.25F;
      case LineSpacing::Normal: break;
      }
      return 0.0F;
    }

    ::ShowWhitespace whitespaceMode(ShowWhitespace mode) {
      switch (mode) {
      case ShowWhitespace::Trailing: return ::ShowWhitespace::Trailing;
      case ShowWhitespace::All: return ::ShowWhitespace::All;
      case ShowWhitespace::None: break;
      }
      return ::ShowWhitespace::None;
    }

    std::uint32_t packed(const Color& color) {
      const auto byte = [](float channel) {
        return static_cast<std::uint32_t>(std::lround(std::clamp(channel, 0.0F, 1.0F) * 255.0F));
      };
      return (byte(color.r) << 24U) | (byte(color.g) << 16U) | (byte(color.b) << 8U) | byte(color.a);
    }

    ColorSpec accentSpec(const TextStyle& style, float alpha) {
      return style.themed ? scaleAlpha(fixedColorSpec(style.palette.accent), alpha)
                          : colorSpecFromRole(ColorRole::Accent, alpha);
    }

    // The match `range` as boxes behind the text, one per row it is on: amber, as in the Viewer and the Terminal, so that
    // the current one, which is the selection, stands out.
    void addFound(std::vector<Input::Underlay>& rects, const desk::text::DocumentInput& field, const Snapshot& text,
                  Selection range, const TextStyle& style) {
      const auto end = std::min(range.end(), range.start() + kFoundBytes);
      std::optional<Input::Underlay> row;
      float step = 0.0F; // the width of the last character
      const auto flush = [&] {
        if (row && row->width > 0.0F) rects.push_back(*row);
        row.reset();
      };
      for (auto at = range.start(); at <= end; ++at) {
        if (!text.boundary(at)) continue;
        const auto stop = field.visibleAt(at);
        if (!stop) {
          flush();
          continue;
        }
        if (row && row->y != stop->y) {
          row->width += step; // the last character ends where its row does
          flush();
        }
        if (!row) {
          row = {.x = stop->x, .y = stop->y, .width = 0.0F, .height = stop->height, .fill = colorSpecFromRole(ColorRole::TermFindHit),
                 .radius = Style::scaledRadius(Tokens::radiusR4, style.scale)};
        }
        const auto left = std::min(row->x, stop->x); // right-to-left text runs the other way
        const auto width = std::max(row->x + row->width, stop->x) - left;
        step = width - row->width;
        row->width = width;
        row->x = left;
      }
      flush();
    }

    ColorSpec guideSpec(const TextStyle& style) {
      return style.themed ? scaleAlpha(fixedColorSpec(style.palette.label2), kThemedGuideAlpha)
                          : colorSpecFromRole(ColorRole::Separator);
    }
  } // namespace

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
    style.scale = scale;
    style.scheme = scheme;
    style.palette = desk::themes::themePalette(scheme);
    style.themed = isThemed(scheme);
    style.whitespaceInk = settings.whitespace == ShowWhitespace::None ? 0U
        : style.themed ? packed(withAlpha(style.palette.label2, kThemedWhitespaceAlpha))
                       : packed(colorForRole(ColorRole::Label3, 1.0F));
    return style;
  }

  void styleField(desk::text::DocumentInput& field, const TextStyle& style, const EditorSettings& settings,
                  const Page& page, std::function<void()> ready) {
    field.setFontFamily(style.family);
    field.setFontSize(style.size);
    field.setHorizontalPadding(Style::spaceMd * style.scale);
    field.setHangWraps(true);
    field.setTabWidth(page.indent.tabWidth);
    field.setLineSpacing(spacingFactor(settings.lineSpacing));
    field.setShowWhitespace(whitespaceMode(settings.whitespace));
    field.setWhitespaceInk(style.whitespaceInk);
    field.setLines(settings.wrap ? Input::Lines::Wrap : Input::Lines::NoWrap);
    field.setFontFeatures(settings.ligatures || style.prose ? std::string{} : std::string{kNoLigatures});
    if (style.themed) field.setSelectionColor(fixedColorSpec(style.palette.selection));
    else field.setSelectionColor(std::nullopt);
    if (style.themed) field.setTextColorOverride(style.palette.label1, style.palette.label2);
    else field.setTextColorOverride(std::nullopt, std::nullopt);
    field.setMarkup(syntax(page.language, !style.prose, std::move(ready), style.scheme));
  }

  float characterAdvance(const TextStyle& style, Renderer& measure) {
    auto sample = ui::label({.text = std::string(static_cast<std::size_t>(kAdvanceSample), '0'),
                             .fontSize = style.size, .fontFamily = style.family, .maxLines = 1});
    sample->measure(measure);
    return sample->width() / kAdvanceSample;
  }

  FieldLayout fieldLayout(const TextStyle& style, const EditorSettings& settings, float advance, float width,
                          float gutterWidth) {
    const float pad = Style::spaceMd * style.scale;
    FieldLayout layout{.spacer = gutterWidth, .padding = pad, .gutterX = 0.0F};
    if (!settings.limitWidth || advance <= 0.0F) return layout;
    // One pixel of slack keeps a line of exactly `column` characters from wrapping on rounding.
    const float column = static_cast<float>(settings.column) * advance + 1.0F;
    const float whole = Input::paddingForTextWidth(width, column);
    if (whole - pad >= gutterWidth) return {.spacer = 0.0F, .padding = whole, .gutterX = whole - pad - gutterWidth};
    const float beside = Input::paddingForTextWidth(width - gutterWidth, column);
    layout.padding = std::max(pad, beside);
    return layout;
  }

  FieldChrome fieldChrome(const TextStyle& style, const EditorSettings& settings, const FieldLayout& layout,
                          float advance, float gutterWidth, float height) {
    auto node = ui::node({.width = gutterWidth, .hitTestVisible = false, .clipChildren = true});
    // Behind the numbers: the current line's band across the gutter when the field starts after it.
    Box* band = nullptr;
    if (settings.lineNumbers && settings.currentLine && layout.spacer > 0.0F) {
      auto box = std::make_unique<Box>();
      box->setHitTestVisible(false);
      box->setFill(accentSpec(style, kCurrentLineAlpha));
      box->setVisible(false);
      band = static_cast<Box*>(node->addChild(std::move(box)));
    }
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
                              .width = gutterWidth,
                              .height = style.size * Tokens::typeMono.line / Tokens::typeMono.size,
                              .maxLines = 1,
                              .textAlign = TextAlign::End,
                              .visible = false});
      labels.push_back(label.get());
      node->addChild(std::move(label));
    }
    return {std::move(node),
            [labels = std::move(labels), band, gutterWidth, height, style, settings, advance,
             color](desk::text::DocumentInput& field, const desk::text::Document& document,
                    std::span<const Selection> found, Renderer& measure) {
              const auto& text = document.text();
              const auto first = text.lineAt(field.firstByte());
              const auto pageEnd = field.firstByte() + field.value().size();
              const auto selection = field.selection();
              const auto current = text.lineAt(selection.caret);
              std::optional<float> origin;
              std::size_t used = 0;
              for (auto line = first; line < text.lines() && line <= first + 160; ++line) {
                const auto offset = text.lineStart(line);
                if (offset > pageEnd) break;
                const auto stop = field.visibleAt(offset);
                if (!stop) continue;
                if (!origin) origin = stop->x;
                if (used >= labels.size()) break;
                auto* label = labels[used++];
                label->setText(std::to_string(line + 1));
                label->setVisible(true);
                label->setLineHeight(stop->height);
                label->measure(measure);
                label->setPosition(std::max(0.0F, gutterWidth - label->width()), stop->y);
                label->setColor(color(line == current));
              }
              for (; used < labels.size(); ++used) labels[used]->setVisible(false);

              std::vector<Input::Underlay> rects;
              const float fieldWidth = field.width();
              bool bandShown = false;
              if (settings.currentLine && selection.start() == selection.end() && field.visibleAt(selection.caret)) {
                const auto start = std::max(text.lineStart(current), field.firstByte());
                auto end = std::min(text.lineStart(current + 1), pageEnd);
                if (end > start && text.read(end - 1, 1) == "\n") --end;
                const auto top = field.visibleAt(start);
                const auto bottom = field.visibleAt(end);
                const float y0 = top ? top->y : -1.0F;
                const float y1 = bottom ? bottom->y + bottom->height : height + 1.0F;
                rects.push_back({.x = 0.0F, .y = y0, .width = fieldWidth, .height = y1 - y0,
                                 .fill = accentSpec(style, kCurrentLineAlpha), .bleeds = true});
                if (band) {
                  band->setPosition(0.0F, y0);
                  band->setFrameSize(gutterWidth, y1 - y0);
                  bandShown = true;
                }
              }
              if (band) band->setVisible(bandShown);

              if (settings.matchingBrackets) {
                if (const auto pair = field.matchingBrackets()) {
                  for (const auto at : {pair->first, pair->second}) {
                    const auto stop = field.visibleAt(at);
                    if (!stop) continue;
                    const auto next = field.visibleAt(at + 1);
                    const bool sameRow = next && next->y == stop->y && next->x > stop->x;
                    rects.push_back({.x = stop->x, .y = stop->y, .width = sameRow ? next->x - stop->x : advance,
                                     .height = stop->height, .fill = accentSpec(style, kBracketAlpha),
                                     .radius = Style::scaledRadius(Tokens::radiusR4, style.scale)});
                  }
                }
              }

              auto match = std::ranges::lower_bound(found, field.firstByte(), {}, &Selection::end);
              for (; match != found.end() && match->start() < pageEnd; ++match) {
                // The current match shows as the selection.
                if (match->start() != selection.start() || match->end() != selection.end())
                  addFound(rects, field, text, *match, style);
              }

              if (settings.guide && origin && advance > 0.0F) {
                rects.push_back({.x = *origin + static_cast<float>(settings.column) * advance, .y = 0.0F,
                                 .width = style.scale, .height = field.height(), .fill = guideSpec(style)});
              }
              field.setUnderlays(std::move(rects));
            }};
  }

} // namespace editor
