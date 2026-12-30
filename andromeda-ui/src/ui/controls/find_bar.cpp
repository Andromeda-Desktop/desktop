#include "ui/controls/find_bar.h"

#include "core/input/key_modifiers.h"
#include "core/input/key_symbols.h"
#include "i18n/i18n.h"
#include "render/scene/input_area.h"
#include "tokens/terminal.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <utility>

namespace ui {
  namespace {
    constexpr std::uint32_t kEscape = 0xff1b;
    constexpr std::size_t kCountSample = 999;
  } // namespace

  std::string findCountText(std::string_view keys, const FindCount& count) {
    const std::string group(keys);
    switch (count.problem) {
    case FindCount::Problem::InvalidPattern: return i18n::tr(group + ".invalid");
    case FindCount::Problem::TooComplex: return i18n::tr(group + ".too-complex");
    case FindCount::Problem::None: break;
    }
    if (count.total == 0) {
      return i18n::tr(group + ".none");
    }
    if (count.more) {
      return i18n::tr(group + ".over", "count", count.total);
    }
    if (count.current) {
      return i18n::tr(group + ".position", "current", *count.current, "total", count.total);
    }
    return count.total == 1 ? i18n::tr(group + ".match") : i18n::tr(group + ".matches", "count", count.total);
  }

  FindBar::FindBar(FindBarProps props)
      : m_keys(std::move(props.keys)), m_options(std::move(props.options)), m_gone(std::move(props.gone)),
        m_scale(props.scale) {
    const float s = m_scale;
    const float size = Tokens::spaceP24 * s;
    setDirection(FlexDirection::Horizontal);
    setAlign(FlexAlign::Center);
    setGap(Tokens::spaceP8 * s);

    const std::string placeholder = i18n::tr(m_keys + ".title");
    auto capsule = searchCapsule({
        .out = &m_field,
        .placeholder = placeholder,
        .scale = s,
        .value = std::move(props.query),
        .flexGrow = 1.0F,
        .onChange = std::move(props.changed),
        .onSubmit = [next = props.next](const std::string& /*query*/) { next(); },
        .onKeyEvent =
            [this, previous = props.previous, close = props.close](std::uint32_t sym, std::uint32_t mods) {
              if (sym == kEscape) {
                close();
                return true;
              }
              if (KeySymbol::isEnter(sym) && (mods & KeyMod::Shift) != 0) {
                previous();
                return true;
              }
              if ((mods & (KeyMod::Ctrl | KeyMod::Shift | KeyMod::Alt | KeyMod::Super)) == KeyMod::Alt) {
                for (std::size_t i = 0; i < m_options.size(); ++i) {
                  if (m_options[i].key != 0 && sym == static_cast<std::uint32_t>(m_options[i].key)) {
                    toggle(i);
                    return true;
                  }
                }
              }
              return false;
            },
    });
    capsule->setMaxWidth(Tokens::componentTerminalFindWidth * s);
    m_field->inputArea()->setTabFocusKey(m_keys + ".query");
    m_capsule = static_cast<Flex*>(addChild(std::move(capsule)));

    auto tools = row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
    const auto round = [&](std::string name, std::string tooltip, std::function<void()> onClick) {
      Button* out = nullptr;
      tools->addChild(button({.out = &out, .glyph = std::move(name), .glyphSize = Tokens::spaceP12 * s,
                              .controlHeight = size, .variant = ButtonVariant::Ghost, .tooltip = std::move(tooltip),
                              .radius = size / 2.0F, .width = size, .height = size, .onClick = std::move(onClick)}));
      m_buttons.push_back(out);
      return out;
    };
    for (std::size_t i = 0; i < m_options.size(); ++i) {
      Button* option = round(m_options[i].glyph, m_options[i].tooltip, [this, i] { toggle(i); });
      option->setSelected(m_options[i].on);
      m_toggles.push_back(option);
    }
    const auto countLabel = [s](Label** out, std::string text) {
      return label({.out = out, .text = std::move(text), .fontSize = Tokens::typeFootnote.size * s,
                    .fontFeatures = std::string("tnum"), .color = colorSpecFromRole(ColorRole::Label2),
                    .maxLines = 1});
    };
    tools->addChild(countLabel(&m_count, {}));
    m_previous = round("chevron-up", i18n::tr(m_keys + ".previous"), std::move(props.previous));
    m_next = round("chevron-down", i18n::tr(m_keys + ".next"), std::move(props.next));
    round("x", i18n::tr(m_keys + ".close"), std::move(props.close));
    m_tools = static_cast<Flex*>(addChild(std::move(tools)));

    Label* sample = nullptr;
    m_countSample = countLabel(&sample, findCountText(m_keys, {.total = kCountSample, .current = kCountSample}));
    m_placeholderSample = label({.text = placeholder, .fontSize = Tokens::typeBody.size * s, .maxLines = 1});
    setCount(std::nullopt);
  }

  FindBar::~FindBar() {
    if (m_gone) {
      m_gone(this);
    }
  }

  void FindBar::setCount(const std::optional<FindCount>& count) {
    const bool empty = m_field->value().empty();
    if (m_count->setText(!count || empty ? std::string() : findCountText(m_keys, *count))) {
      markLayoutDirty();
    }
    const bool steps = !empty && (!count || count->total > 0);
    m_previous->setEnabled(steps);
    m_next->setEnabled(steps);
  }

  float FindBar::lineWidth(Renderer& renderer) {
    const float s = m_scale;
    // The capsule around its placeholder: inset, symbol, gap, words, inset.
    const float field = m_placeholderSample->Node::measure(renderer, {}).width +
                        (Tokens::sizeSymbol + 3.0F * Tokens::spaceP8) * s;
    float tools = m_countSample->Node::measure(renderer, {}).width;
    for (Button* one : m_buttons) {
      tools += one->measure(renderer, {}).width + Tokens::spaceP8 * s;
    }
    return field + Tokens::spaceP8 * s + tools;
  }

  void FindBar::fit(Renderer& renderer, float width) {
    if (width <= 0.0F) {
      return;
    }
    const bool stacked = width < lineWidth(renderer);
    const float toolGap = (stacked ? Tokens::spaceP4 : Tokens::spaceP8) * m_scale;
    // On two lines the tools wrap where even they do not fit (a very narrow pane).
    m_count->setMaxWidth(stacked ? width : 0.0F);
    if (stacked == (direction() == FlexDirection::Vertical)) {
      return;
    }
    setDirection(stacked ? FlexDirection::Vertical : FlexDirection::Horizontal);
    setAlign(stacked ? FlexAlign::Stretch : FlexAlign::Center);
    m_capsule->setFlexGrow(stacked ? 0.0F : 1.0F);
    m_tools->setWrap(stacked);
    m_tools->setGap(toolGap);
    m_tools->setJustify(stacked ? FlexJustify::End : FlexJustify::Start);
  }

  void FindBar::doLayout(Renderer& renderer) {
    fit(renderer, width());
    Flex::doLayout(renderer);
  }

  LayoutSize FindBar::doMeasure(Renderer& renderer, const LayoutConstraints& constraints) {
    if (constraints.hasMaxWidth) {
      fit(renderer, constraints.maxWidth);
    }
    return Flex::doMeasure(renderer, constraints);
  }

  void FindBar::doArrange(Renderer& renderer, const LayoutRect& rect) {
    fit(renderer, rect.width);
    Flex::doArrange(renderer, rect);
  }

  void FindBar::toggle(std::size_t index) {
    FindOption& option = m_options[index];
    option.on = !option.on;
    m_toggles[index]->setSelected(option.on);
    if (option.toggled) {
      option.toggled();
    }
  }

} // namespace ui
