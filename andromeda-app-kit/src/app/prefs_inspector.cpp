#include "app/prefs_inspector.h"

#include "app/app_window.h"
#include "core/deferred_call.h"
#include "core/input/cursor_shape.h"
#include "core/input/key_chord.h"
#include "core/input/key_modifiers.h"
#include "design_tokens.h"
#include "platform/input_events.h"
#include "render/animation/animation_manager.h"
#include "render/animation/motion_service.h"
#include "tokens/prefs.h"
#include "tokens/terminal.h"
#include "tokens/window.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/pinned.h"
#include "ui/controls/selection_list.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <fontconfig/fontconfig.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <vector>

// A clipped slot whose children sit at their layout place plus a slide offset; a child out of the layout keeps the
// place it had in it. An outgoing page stays in the slot out of the layout until its spring ends.
class SlideSlot final : public Flex {
public:
  void setSlide(Node* child, float x, float y) {
    m_slide[child] = {x, y};
    place();
    markPaintDirty();
  }
  void forget(Node* child) {
    m_slide.erase(child);
    m_base.erase(child);
  }

protected:
  void doLayout(Renderer& renderer) override {
    Flex::doLayout(renderer);
    takeBase();
  }
  void doArrange(Renderer& renderer, const LayoutRect& rect) override {
    Flex::doArrange(renderer, rect);
    takeBase();
  }

private:
  void takeBase() {
    for (const auto& child : children()) {
      if (child->participatesInLayout()) {
        m_base[child.get()] = {child->x(), child->y()};
      }
    }
    place();
  }
  void place() {
    for (const auto& [child, slide] : m_slide) {
      const auto base = m_base.find(child);
      const auto [bx, by] = base != m_base.end() ? base->second : std::pair{0.0F, 0.0F};
      child->setPosition(bx + slide.first, by + slide.second);
    }
  }
  std::map<Node*, std::pair<float, float>> m_slide;
  std::map<Node*, std::pair<float, float>> m_base;
};

namespace {

  std::unique_ptr<SlideSlot> slideSlot(float width, float height) {
    auto slot = std::make_unique<SlideSlot>();
    slot->setDirection(FlexDirection::Vertical);
    slot->setAlign(FlexAlign::Stretch);
    slot->setClipChildren(true);
    slot->setMinWidth(width);
    slot->setMaxWidth(width);
    slot->setMinHeight(height);
    slot->setMaxHeight(height);
    return slot;
  }

  std::string lower(std::string_view text) {
    std::string out(text);
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
  }

  // A row of a hover list: an InputArea behind its content gives the plain parts of the row a hover of their own.
  class HoverRow final : public Flex {
  public:
    explicit HoverRow(std::unique_ptr<Node> content) {
      setDirection(FlexDirection::Vertical);
      setAlign(FlexAlign::Stretch);
      auto area = std::make_unique<InputArea>();
      area->setParticipatesInLayout(false);
      area->setZIndex(-1);
      m_area = static_cast<InputArea*>(addChild(std::move(area)));
      addChild(std::move(content));
    }

  protected:
    void doLayout(Renderer& renderer) override {
      Flex::doLayout(renderer);
      fitArea();
    }
    void doArrange(Renderer& renderer, const LayoutRect& rect) override {
      Flex::doArrange(renderer, rect);
      fitArea();
    }

  private:
    void fitArea() {
      m_area->setPosition(0.0F, 0.0F);
      m_area->setSize(width(), height());
    }

    InputArea* m_area = nullptr;
  };

  void escapeInto(std::string& out, std::string_view text) {
    for (const char c : text) {
      switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        default: out += c;
      }
    }
  }

  std::string spanOpen(std::string_view attribute, const Color& c) {
    const auto byte = [](float v) { return static_cast<unsigned>(std::lround(std::clamp(v, 0.0F, 1.0F) * 255.0F)); };
    return std::format("{}=\"#{:02x}{:02x}{:02x}\"", attribute, byte(c.r), byte(c.g), byte(c.b));
  }

  // Pango markup with every occurrence of `query` (ASCII case-insensitive) on the search-hit mark: accent at 24 % behind
  // label_1 text (rulebook 9.7). Empty when `text` has no hit. The colours are read now, so a refill follows a scheme change.
  std::string hitMarkup(std::string_view text, std::string_view query) {
    if (query.empty()) {
      return {};
    }
    const std::string haystack = lower(text);
    const std::string needle = lower(query);
    if (!haystack.contains(needle)) {
      return {};
    }
    const std::string open = std::format("<span {} bgalpha=\"24%\" {}>", spanOpen("background", colorForRole(ColorRole::Accent)),
                                         spanOpen("foreground", colorForRole(ColorRole::Label1)));
    std::string out;
    std::size_t from = 0;
    for (std::size_t at = haystack.find(needle); at != std::string::npos; at = haystack.find(needle, from)) {
      escapeInto(out, text.substr(from, at - from));
      out += open;
      escapeInto(out, text.substr(at, needle.size()));
      out += "</span>";
      from = at + needle.size();
    }
    escapeInto(out, text.substr(from));
    return out;
  }

  // A row's text: plain, or with the search hits marked.
  std::unique_ptr<Label> rowText(const std::string& text, std::string_view query, float fontSize, ColorRole role,
                                 std::optional<float> flexGrow = std::nullopt) {
    const std::string markup = hitMarkup(text, query);
    return ui::label({.text = markup.empty() ? text : markup,
                      .fontSize = fontSize,
                      .color = colorSpecFromRole(role),
                      .flexGrow = flexGrow,
                      .configure = [markup = !markup.empty()](Label& label) { label.setUseMarkup(markup); }});
  }

} // namespace

std::vector<std::string> PrefsInspector::monoFamilies() {
  std::set<std::string> seen;
  FcPattern* pattern = FcPatternBuild(nullptr, FC_SPACING, FcTypeInteger, FC_MONO, nullptr);
  FcObjectSet* objects = FcObjectSetBuild(FC_FAMILY, nullptr);
  if (FcFontSet* fonts = FcFontList(nullptr, pattern, objects); fonts != nullptr) {
    for (int i = 0; i < fonts->nfont; ++i) {
      FcChar8* family = nullptr;
      if (FcPatternGetString(fonts->fonts[i], FC_FAMILY, 0, &family) == FcResultMatch) {
        seen.insert(reinterpret_cast<const char*>(family));
      }
    }
    FcFontSetDestroy(fonts);
  }
  FcObjectSetDestroy(objects);
  FcPatternDestroy(pattern);
  std::vector<std::string> out(seen.begin(), seen.end());
  std::ranges::sort(out, [](const std::string& a, const std::string& b) { return lower(a) < lower(b); });
  return out;
}

PrefsInspector::PrefsInspector(AppWindow& window, Config config) : m_window(window), m_config(std::move(config)) {
  m_window.setContentFollowsSize(true); // the column and the preview are laid out at fixed widths
  if (m_config.previewInset > 0.0F) {
    m_window.setTitleInset(Tokens::componentWindowCardGap + m_config.previewInset);
  }
  m_window.setFirstKeyHandler([this](const KeyboardEvent& event) {
    if (m_config.firstKey && m_config.firstKey(event)) {
      return true;
    }
    if (!event.pressed || m_search == nullptr) {
      return false;
    }
    const auto mods = event.modifiers & (KeyMod::Ctrl | KeyMod::Shift | KeyMod::Alt | KeyMod::Super);
    if (mods == KeyMod::Ctrl && (event.unshifted == 'f' || event.unshifted == 'F')) {
      m_window.input().setKeyboardFocus(m_search->inputArea());
      return true;
    }
    const auto* focused = m_window.input().focusedArea();
    if ((focused == nullptr ||
         (!focused->capturesAllKeys() && !focused->handlesKeys() && focused->textInputClient() == nullptr)) &&
        isPlainPrintableKey(event.utf32, event.modifiers, event.preedit)) {
      m_window.input().setKeyboardFocus(m_search->inputArea());
    }
    return false; // AppWindow dispatches the same key to the newly focused field.
  });
  m_window.setContentBuilder([this](Renderer& renderer, float width, float height) -> std::unique_ptr<Node> {
    const float s = m_window.uiScale();
    const float gap = Tokens::componentWindowCardGap * s;
    const float columnW =
        std::round((width / s >= Tokens::componentPrefsWideFrom ? Tokens::componentPrefsColumnWide : Tokens::componentPrefsColumn) * s);
    auto body = ui::row({.align = FlexAlign::Start, .width = width, .height = height});
    m_previewWidth = std::max(0.0F, width - columnW - gap);
    m_previewHeight = std::max(0.0F, height - gap);
    auto previewSlot = slideSlot(m_previewWidth, m_previewHeight);
    previewSlot->setPadding(0.0F, 0.0F, 0.0F, gap);
    m_previewWidth -= gap;
    m_previewSlot = previewSlot.get();
    m_previewKey = m_config.previewKey();
    previewSlot->addChild(m_config.preview(renderer, s, m_previewWidth, m_previewHeight));

    const float padH = Tokens::spaceP16 * s;
    auto column = ui::column({.align = FlexAlign::Stretch, .width = columnW, .height = height});
    auto search = ui::searchCapsule({
        .out = &m_search,
        .placeholder = m_config.searchPlaceholder,
        .scale = s,
        .value = m_query,
        .clearButton = true,
        .focusRing = true,
        .onChange = [this](const std::string& text) { setQuery(text); },
    });
    auto searchRow = ui::column({.align = FlexAlign::Stretch, .paddingH = padH}, std::move(search));
    const float ringRoom = Style::focusRingGap + Style::focusRingWidth;
    searchRow->setPadding(ringRoom, padH, Tokens::spaceP8 * s, padH);
    column->addChild(std::move(searchRow));
    m_slotWidth = columnW;
    m_slotHeight = std::max(0.0F, height - (Tokens::sizeControlM + Tokens::spaceP8) * s - ringRoom);
    auto slot = slideSlot(m_slotWidth, m_slotHeight);
    m_slot = slot.get();
    slot->addChild(buildColumn(m_slotWidth, m_slotHeight));
    column->addChild(std::move(slot));

    body->addChild(std::move(previewSlot));
    body->addChild(std::move(column));
    return body;
  });
}

PrefsInspector::~PrefsInspector() = default;

void PrefsInspector::scheduleRefill() {
  if (m_refillQueued) {
    return;
  }
  m_refillQueued = true;
  DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive)] {
    if (!alive.expired()) {
      m_refillQueued = false;
      refill();
    }
  });
}

void PrefsInspector::showPane(std::string pane) {
  if (!m_query.empty()) {
    m_query.clear();
    if (m_search != nullptr) {
      m_search->setValue("");
    }
  }
  m_pane = std::move(pane);
  if (m_config.paneChanged) {
    m_config.paneChanged();
  }
  m_scroll = {};
  // Called from a control in the column: rebuild after its callback returns, not under it.
  DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive)] {
    if (!alive.expired()) {
      refill(m_pane == kMain ? Transition::Back : Transition::Forward);
    }
  });
}

void PrefsInspector::setQuery(std::string query) {
  m_query = std::move(query);
  m_pane = kMain;
  m_scroll = {};
  refill(Transition::Fade);
}

void PrefsInspector::refill(Transition transition) {
  if (m_slot == nullptr) {
    return;
  }
  m_window.updateInPlace([this, transition](Renderer& renderer) {
    const bool reduced = MotionService::instance().reduced();
    const bool previewChanged = m_config.previewKey() != m_previewKey;
    m_previewKey = m_config.previewKey();
    // Takes every child out of the slot but the current one when it is to animate out.
    std::vector<std::unique_ptr<Node>> removed;
    const auto clear = [&](SlideSlot* slot, bool keepLast) {
      std::unique_ptr<Node> kept;
      while (!slot->children().empty()) {
        Node* child = slot->children().back().get();
        slot->forget(child);
        auto node = slot->removeChild(child);
        if (keepLast && !kept && node->participatesInLayout()) {
          kept = std::move(node);
        } else {
          removed.push_back(std::move(node));
        }
      }
      return kept;
    };
    auto oldPreview = clear(m_previewSlot, previewChanged);
    auto oldColumn = clear(m_slot, transition == Transition::Forward || transition == Transition::Back);
    m_window.input().forgetDetached(); // while the removed areas still live
    removed.clear();

    // Removes an outgoing node when its spring ends; the node's end cancels the spring first.
    const auto retire = [this](SlideSlot* slot, Node* node) {
      return [this, slot, node] {
        slot->forget(node);
        auto gone = slot->removeChild(node);
        m_window.input().forgetDetached();
        m_window.invalidate();
      };
    };
    AnimationManager& animations = m_window.animations();

    m_previewSlot->addChild(m_config.preview(renderer, m_window.uiScale(), m_previewWidth, m_previewHeight));
    m_previewSlot->markLayoutDirty();
    if (oldPreview) {
      // P14-style crossfade: the old preview fades out over the new one.
      Node* old = oldPreview.get();
      old->setParticipatesInLayout(false);
      m_previewSlot->addChild(std::move(oldPreview));
      animations.drive(0, 1.0F, 0.0F, Style::spring(Tokens::springFade), [old](float v) { old->setOpacity(v); },
                       retire(m_previewSlot, old), old);
    }

    auto fresh = buildColumn(m_slotWidth, m_slotHeight);
    Node* now = fresh.get();
    m_slot->addChild(std::move(fresh));
    m_slot->markLayoutDirty();
    if (transition == Transition::Fade || (oldColumn && reduced)) {
      // P13 content fade (and the reduced-motion form of a page change): the new content rises from 35 %.
      oldColumn.reset();
      m_window.input().forgetDetached();
      now->setOpacity(0.35F);
      animations.drive(0, 0.35F, 1.0F, Style::spring(Tokens::springFade), [now](float v) { now->setOpacity(v); }, {}, now);
    } else if (oldColumn) {
      // P12 page slide: the deeper page comes in from the trailing edge with a 32 gap; the shallower page moves 30 %
      // and dims 10 %. Back reverses it, with the outgoing deeper page on top.
      const bool forward = transition == Transition::Forward;
      const float travel = m_slotWidth + Tokens::spaceP32 * m_window.uiScale();
      const float parallax = m_slotWidth * 0.3F;
      Node* old = oldColumn.get();
      old->setParticipatesInLayout(false);
      if (forward) {
        m_slot->insertChildAt(0, std::move(oldColumn));
      } else {
        m_slot->addChild(std::move(oldColumn));
      }
      SlideSlot* slot = m_slot;
      const auto step = [slot, now, old, forward, travel, parallax](float t) {
        const float deepOff = forward ? 1.0F - t : t;    // the deeper page's way in: 0 = in place, 1 = off
        const float shallow = forward ? t : 1.0F - t;    // the shallower page's way out: 0 = in place, 1 = 30 % back
        Node* deeper = forward ? now : old;
        Node* main = forward ? old : now;
        slot->setSlide(deeper, travel * deepOff, 0.0F);
        slot->setSlide(main, -parallax * shallow, 0.0F);
        main->setOpacity(1.0F - 0.1F * shallow);
      };
      step(0.0F);
      animations.drive(0, 0.0F, 1.0F, Style::spring(Tokens::springPage),
                       [this, step](float t) {
                         step(t);
                         m_window.invalidate();
                       },
                       [slot, old, now, retire] {
                         slot->forget(now);
                         now->setOpacity(1.0F);
                         retire(slot, old)();
                       },
                       old);
    }
  });
}

PrefsInspector::Control PrefsInspector::toggle(bool value, std::function<void(bool)> onChange, bool enabled) {
  return [value, onChange = std::move(onChange), enabled](float s, float) -> std::unique_ptr<Node> {
    return ui::toggle({.checked = value, .enabled = enabled, .scale = s, .onChange = onChange});
  };
}

PrefsInspector::Control PrefsInspector::stepper(int value, int min, int max, std::string suffix,
                                                std::function<void(int)> onChange, bool enabled) {
  return [value, min, max, suffix = std::move(suffix), onChange = std::move(onChange),
          enabled](float s, float) -> std::unique_ptr<Node> {
    return ui::stepper({.minValue = min,
                        .maxValue = max,
                        .step = 1,
                        .value = value,
                        .enabled = enabled,
                        .scale = s,
                        .valueSuffix = suffix,
                        .onValueChanged = onChange});
  };
}

PrefsInspector::Control PrefsInspector::segmented(std::vector<std::string> labels, std::size_t selected,
                                                  std::function<void(std::size_t)> onChange) {
  return [labels = std::move(labels), selected, onChange = std::move(onChange)](float s, float) -> std::unique_ptr<Node> {
    std::vector<ui::SegmentedOption> options;
    for (const auto& label : labels) {
      options.push_back({.label = label});
    }
    return ui::segmented({.options = std::move(options), .selectedIndex = selected, .scale = s, .onChange = onChange});
  };
}

PrefsInspector::Control PrefsInspector::select(std::vector<std::string> options, std::size_t selected,
                                               std::function<void(std::size_t)> onChange) {
  return [options = std::move(options), selected, onChange = std::move(onChange)](float, float) -> std::unique_ptr<Node> {
    return ui::select({.options = options,
                       .selectedIndex = selected,
                       .onSelectionChanged = [onChange](std::size_t i, std::string_view) { onChange(i); }});
  };
}

std::unique_ptr<Flex> PrefsInspector::card(const Group& group, float s, float width, std::string_view query) {
  const float padH = Tokens::spaceP12 * s;
  auto box = ui::column({.align = FlexAlign::Stretch, .width = width});
  box->setCardStyle(s);

  // A card with a reveal row slides one hover pane between its rows (the design system's SelectionList), over the
  // card's inner width; its rows then need an InputArea to be hovered at all.
  const bool hover = std::ranges::any_of(group.rows, [](const Row& row) { return static_cast<bool>(row.reveal.onClick); });
  Flex* rows = box.get();
  struct Reveal {
    Node* row = nullptr;
    Button* button = nullptr;
    bool focused = false;
    AnimationManager::Id anim = 0;
  };
  auto reveals = std::make_shared<std::vector<Reveal>>();
  auto hovered = std::make_shared<Node*>(nullptr);
  const auto showReveal = [reveals, hovered](std::size_t index) {
    Reveal& reveal = (*reveals)[index];
    const float target = reveal.focused || *hovered == reveal.row ? 1.0F : 0.0F;
    Button* button = reveal.button;
    AnimationManager* animations = button->animationManager();
    if (animations == nullptr) {
      button->setOpacity(target);
      return;
    }
    reveal.anim = animations->drive(reveal.anim, button->opacity(), target,
                                    Style::spring(target > 0.0F ? Tokens::springFade : Tokens::springFadeOut),
                                    [button](float v) { button->setOpacity(v); }, {}, button);
  };
  if (hover) {
    auto list = std::make_unique<SelectionList>(s);
    list->setOnHoverRow([reveals, hovered, showReveal](Node* row) {
      *hovered = row;
      for (std::size_t i = 0; i < reveals->size(); ++i) {
        showReveal(i);
      }
    });
    rows = list.get();
    box->addChild(std::move(list));
  }

  for (std::size_t i = 0; i < group.rows.size(); ++i) {
    const Row& row = group.rows[i];
    if (i > 0) {
      rows->addChild(ui::separator({.color = colorSpecFromRole(ColorRole::Separator)}));
    }
    const float inner = width - (padH + Style::cardPadding * s) * 2.0F;
    if (row.wide) {
      rows->addChild(ui::column({.align = FlexAlign::Start, .paddingV = padH, .paddingH = padH}, row.control(s, inner)));
      continue;
    }
    auto text = ui::column({.align = FlexAlign::Start, .gap = Tokens::spaceP2 * s, .flexGrow = 1.0F});
    text->addChild(rowText(row.label, query, Tokens::typeBody.size * s, ColorRole::Label1));
    if (!row.detail.empty() && row.detailTone == Row::Tone::Plain) {
      text->addChild(rowText(row.detail, query, Tokens::typeFootnote.size * s, ColorRole::Label2));
    } else if (!row.detail.empty()) {
      const bool warning = row.detailTone == Row::Tone::Warning;
      // Fill takes the text column's width, so the growing label wraps beside the row's controls.
      text->addChild(ui::row({.align = FlexAlign::Start, .gap = Tokens::spaceP4 * s, .widthPolicy = FlexSizePolicy::Fill},
                             ui::glyph({.glyph = warning ? "alert-triangle" : "alert-circle",
                                        .glyphSize = Tokens::sizeSymbolInline * s,
                                        .color = colorSpecFromRole(warning ? ColorRole::Warning : ColorRole::DangerText)}),
                             rowText(row.detail, query, Tokens::typeFootnote.size * s, ColorRole::Label2, 1.0F)));
    }
    // An InputArea does not stretch its child: a clickable row gets the card's inner width itself.
    const float rowW = width - Style::cardPadding * s * 2.0F;
    auto end = row.control(s, inner);
    if (row.reveal.onClick) {
      const std::size_t index = reveals->size();
      Button* button = nullptr;
      const float size = Tokens::sizeControlS * s;
      auto cross = ui::button({.out = &button,
                               .glyph = row.reveal.glyph,
                               .glyphSize = Tokens::sizeSymbolInline * s,
                               .variant = ButtonVariant::Ghost,
                               .tooltip = row.reveal.tooltip,
                               .minWidth = size,
                               .minHeight = size,
                               .padding = 0.0F,
                               .radius = size / 2.0F,
                               .opacity = 0.0F,
                               .onClick = row.reveal.onClick});
      reveals->push_back({.button = button});
      button->setOnFocusChange([reveals, showReveal, index](bool focused) {
        (*reveals)[index].focused = focused;
        showReveal(index);
      });
      end = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s}, std::move(end), std::move(cross));
    }
    auto line = ui::row({.align = FlexAlign::Center,
                         .gap = Tokens::spaceP12 * s,
                         .paddingV = Tokens::spaceP8 * s,
                         .paddingH = padH,
                         .minHeight = Tokens::sizeRow * s,
                         .width = row.onClick ? std::optional(rowW) : std::nullopt},
                        std::move(text), std::move(end));
    if (!row.onClick && !hover) {
      rows->addChild(std::move(line));
      continue;
    }
    Node* wrapper = nullptr;
    if (row.onClick) {
      wrapper = rows->addChild(ui::inputArea({.cursorShape = ::CursorShape::Pointer,
                                              .width = rowW,
                                              .height = Tokens::sizeRow * s,
                                              .onClick = [click = row.onClick](const InputArea::PointerData&) { click(); }},
                                             std::move(line)));
    } else {
      wrapper = rows->addChild(std::make_unique<HoverRow>(std::move(line)));
    }
    if (row.reveal.onClick) {
      reveals->back().row = wrapper;
    }
  }
  return box;
}

std::unique_ptr<Node> PrefsInspector::buildColumn(float width, float height) {
  const float s = m_window.uiScale();
  const float padH = Tokens::spaceP16 * s;
  const float cardWidth = std::max(0.0F, width - padH * 2.0F);
  auto scroll = ui::scrollView({.state = &m_scroll,
                                .contentScale = s,
                                .viewportPaddingH = padH,
                                .viewportPaddingV = Tokens::spaceP8 * s,
                                .width = width,
                                .height = height});
  // Opaque, so the page under it does not show through during a page slide.
  scroll->setFill(colorSpecFromRole(ColorRole::SolidRegular));
  Flex* content = scroll->content();
  content->setGap(Tokens::spaceP8 * s);
  // A section heading: caption 600 label_2 on the card's text inset, 16 more above it than the card gap.
  const auto heading = [&](std::string text, bool first) {
    auto box = ui::column({.align = FlexAlign::Start});
    box->setPadding(first ? 0.0F : Tokens::spaceP16 * s, 0.0F, 0.0F, Tokens::spaceP16 * s);
    box->addChild(ui::label({.text = std::move(text),
                             .fontSize = Tokens::typeFootnote.size * s,
                             .fontWeight = FontWeight::SemiBold,
                             .color = colorSpecFromRole(ColorRole::Label2)}));
    content->addChild(std::move(box));
  };
  const auto errorCard = [&](Notice notice) {
    const float pad = Tokens::spaceP12 * s;
    const bool hasAction = static_cast<bool>(notice.onAction);
    auto text = ui::column({.align = FlexAlign::Start, .gap = Tokens::spaceP2 * s, .flexGrow = 1.0F});
    text->addChild(ui::label({.text = std::move(notice.title),
                              .fontSize = Tokens::typeBody.size * s,
                              .color = colorSpecFromRole(ColorRole::Label1)}));
    text->addChild(ui::label({.text = std::move(notice.detail),
                              .fontSize = Tokens::typeFootnote.size * s,
                              .color = colorSpecFromRole(ColorRole::Label2),
                              .maxWidth = cardWidth - Tokens::sizeSymbol * s - pad * 3.0F
                                          - (hasAction ? (Tokens::spaceP64 + Tokens::spaceP8) * s : 0.0F)}));
    auto row = ui::row({.align = FlexAlign::Start, .gap = Tokens::spaceP8 * s, .padding = pad, .width = cardWidth},
                       ui::glyph({.glyph = "alert-triangle",
                                  .glyphSize = Tokens::sizeSymbol * s,
                                  .color = colorSpecFromRole(ColorRole::DangerText)}),
                       std::move(text));
    if (hasAction) {
      row->addChild(ui::button({.text = std::move(notice.action),
                                .fontSize = Tokens::typeFootnote.size * s,
                                .variant = ButtonVariant::Ghost,
                                .radius = Style::scaledRadiusSm(s),
                                .height = Tokens::sizeControlS * s,
                                .onClick = std::move(notice.onAction)}));
    }
    row->setCardStyle(s);
    content->addChild(std::move(row));
  };

  if (m_config.notices) {
    for (Notice& notice : m_config.notices()) {
      errorCard(std::move(notice));
    }
  }

  const std::vector<Group> all = m_config.groups();
  const std::vector<Page> pages = m_config.pages ? m_config.pages() : std::vector<Page>{};
  const auto pageOf = [&](const std::string& id) -> const Page* {
    const auto it = std::ranges::find(pages, id, &Page::id);
    return it == pages.end() ? nullptr : &*it;
  };
  const auto addGroup = [&](const Group& group, bool first) {
    if (!group.title.empty()) {
      heading(group.title, first);
    }
    if (group.bare) {
      for (const Row& row : group.rows) {
        content->addChild(row.control(s, cardWidth));
      }
    } else {
      content->addChild(card(group, s, cardWidth, m_query));
    }
    for (const Notice& notice : group.notices) {
      errorCard(notice);
    }
    if (!group.footer.empty()) {
      auto footer = ui::column({.align = FlexAlign::Start, .paddingH = Tokens::spaceP12 * s});
      footer->addChild(ui::label({.text = group.footer,
                                  .fontSize = Tokens::typeFootnote.size * s,
                                  .color = colorSpecFromRole(ColorRole::Label2),
                                  .maxWidth = cardWidth - Tokens::spaceP12 * s * 2.0F}));
      content->addChild(std::move(footer));
    }
  };

  const Page* page = pageOf(m_pane);
  if (!m_query.empty()) {
    const std::string q = lower(m_query);
    bool any = false;
    std::vector<Group> found;
    for (const Group& group : all) {
      const bool titleHit = !group.title.empty() && lower(group.title).contains(q);
      Group hits{.pane = group.pane,
                 .title = group.title,
                 .rows = {},
                 .bare = group.bare,
                 .notices = {},
                 .footer = titleHit ? group.footer : std::string()};
      for (const Row& row : group.rows) {
        if (titleHit || lower(row.label).contains(q) || lower(row.detail).contains(q) || lower(row.keywords).contains(q)) {
          hits.rows.push_back(row);
        }
      }
      if (const Page* own = pageOf(group.pane); own != nullptr && !hits.rows.empty()) {
        hits.title = own->title;
        // One heading per sub-page: its groups' hits share a card.
        if (!found.empty() && found.back().pane == group.pane) {
          std::ranges::move(hits.rows, std::back_inserter(found.back().rows));
          continue;
        }
      }
      if (!hits.rows.empty()) found.push_back(std::move(hits));
    }
    for (const Group& hits : found) {
      addGroup(hits, !any);
      any = true;
    }
    if (!any) {
      auto empty = ui::column({.align = FlexAlign::Center, .paddingV = Tokens::spaceP48 * s, .width = cardWidth});
      empty->addChild(ui::label({.text = m_config.noResults(m_query),
                                 .fontSize = Tokens::typeHeadline.size * s,
                                 .fontWeight = FontWeight::SemiBold,
                                 .color = colorSpecFromRole(ColorRole::Label1)}));
      content->addChild(std::move(empty));
    }
  } else if (page != nullptr) {
    auto back = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s, .width = cardWidth, .height = Tokens::sizeRow * s});
    back->addChild(ui::glyph({.glyph = "chevron-left",
                              .glyphSize = Tokens::sizeSymbolInline * s,
                              .color = colorSpecFromRole(ColorRole::AccentText)}));
    back->addChild(ui::label({.text = m_config.title,
                              .fontSize = Tokens::typeBody.size * s,
                              .fontWeight = FontWeight::Medium,
                              .color = colorSpecFromRole(ColorRole::AccentText)}));
    content->addChild(ui::inputArea({.cursorShape = ::CursorShape::Pointer,
                                     .width = cardWidth,
                                     .height = Tokens::sizeRow * s,
                                     .onClick = [this](const InputArea::PointerData&) { showPane(kMain); }},
                                    std::move(back)));
    auto title = ui::column({.align = FlexAlign::Start, .paddingH = Tokens::spaceP12 * s});
    title->addChild(ui::label({.text = page->title,
                               .fontSize = Tokens::typeTitle3.size * s,
                               .fontWeight = FontWeight::SemiBold,
                               .color = colorSpecFromRole(ColorRole::Label1)}));
    content->addChild(std::move(title));
    if (!page->hint.empty()) {
      auto hint = ui::column({.align = FlexAlign::Start, .paddingH = Tokens::spaceP12 * s});
      hint->addChild(ui::label({.text = page->hint,
                                .fontSize = Tokens::typeFootnote.size * s,
                                .color = colorSpecFromRole(ColorRole::Label2),
                                .maxWidth = cardWidth - Tokens::spaceP12 * s * 2.0F}));
      content->addChild(std::move(hint));
    }
    for (const Group& group : all) {
      if (group.pane == m_pane) addGroup(group, false);
    }
  } else {
    bool first = true;
    for (const Group& group : all) {
      if (group.pane == kMain) {
        addGroup(group, first);
        first = false;
      }
    }
  }
  return scroll;
}

std::unique_ptr<Node> PrefsInspector::checked(std::unique_ptr<Node> swatch, bool on, float s) {
  if (!on) {
    return swatch;
  }
  const float d = Tokens::sizeSymbolL * s;
  auto pinned = std::make_unique<Pinned>(Tokens::spaceP4 * s);
  pinned->addChild(std::move(swatch));
  pinned->addChild(ui::column({.align = FlexAlign::Center,
                               .justify = FlexJustify::Center,
                               .fill = colorSpecFromRole(ColorRole::Accent),
                               .radius = d / 2.0F,
                               .width = d,
                               .height = d},
                              ui::glyph({.glyph = std::string("check"),
                                         .glyphSize = Tokens::sizeSymbolInline * s,
                                         .color = colorSpecFromRole(ColorRole::OnAccent)})));
  return pinned;
}

std::unique_ptr<Node> PrefsInspector::tile(std::unique_ptr<Flex> swatch, std::string_view name, bool on, float s,
                                           float tileW, float tileH, bool ownRing,
                                           std::function<void(const InputArea::PointerData&)> pick) {
  const bool ring = on && ownRing;
  swatch->setBorder(colorSpecFromRole(ring ? ColorRole::Label1 : ColorRole::Separator),
                    (ring ? Style::focusRingWidth : Style::borderWidth) * s);
  auto column = ui::column({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .width = tileW});
  column->addChild(checked(std::move(swatch), on, s));
  column->addChild(ui::label({.text = std::string(name),
                              .fontSize = Tokens::typeFootnote.size * s,
                              .fontWeight = on ? FontWeight::SemiBold : FontWeight::Normal,
                              .color = colorSpecFromRole(on ? ColorRole::Label1 : ColorRole::Label2),
                              .maxWidth = tileW,
                              .maxLines = 1}));
  return ui::inputArea({.cursorShape = ::CursorShape::Pointer,
                        .width = tileW,
                        .height = tileH + Tokens::spaceP8 * s + Tokens::typeFootnote.line * s,
                        .onClick = [pick = std::move(pick)](const InputArea::PointerData& data) { pick(data); }},
                       std::move(column));
}

std::unique_ptr<Node> PrefsInspector::addTile(std::string_view name, float s, float tileW, float tileH,
                                              std::function<void(const InputArea::PointerData&)> pick) {
  auto add = ui::column({.align = FlexAlign::Center,
                         .justify = FlexJustify::Center,
                         .fill = colorSpecFromRole(ColorRole::Fill1),
                         .radius = Style::scaledRadiusSm(s),
                         .width = tileW,
                         .height = tileH},
                        ui::glyph({.glyph = std::string("plus"),
                                   .glyphSize = Tokens::sizeSymbolInline * s,
                                   .color = colorSpecFromRole(ColorRole::Label2)}));
  return tile(std::move(add), name, false, s, tileW, tileH, false, std::move(pick));
}

std::unique_ptr<Node> PrefsInspector::themeGrid(const ThemeGrid& themes, float s, float width) {
  const std::size_t perRow = width / s >= Tokens::componentPrefsColumnWide - Tokens::spaceP32 ? 4 : 3;
  const float gap = Tokens::spaceP8 * s;
  const float tileW = std::floor((width - gap * static_cast<float>(perRow - 1)) / static_cast<float>(perRow));
  const float tileH = std::round(tileW * Tokens::componentTerminalThemeTileAspect);
  auto grid = ui::column({.align = FlexAlign::Start, .gap = Tokens::spaceP12 * s, .width = width});
  auto row = ui::row({.gap = gap, .width = width});
  std::optional<std::size_t> selected;
  for (std::size_t i = 0; i < themes.choices.size(); ++i) {
    if (i > 0 && i % perRow == 0) {
      grid->addChild(std::exchange(row, ui::row({.gap = gap, .width = width})));
    }
    const desk::themes::ThemeChoice& choice = themes.choices[i];
    const bool on = choice.id == themes.selected;
    if (on) {
      selected = i;
    }
    const ThemePalette colors = desk::themes::themePalette(choice.spec);
    auto swatch = ui::column({.align = FlexAlign::Start,
                              .gap = Tokens::spaceP2 * s,
                              .padding = Tokens::spaceP8 * s,
                              .fill = fixedColorSpec(colors.view),
                              .radius = Style::scaledRadiusSm(s),
                              .width = tileW,
                              .height = tileH});
    themes.draw(*swatch, colors, tileW - 2.0F * Tokens::spaceP8 * s, tileH - 2.0F * Tokens::spaceP8 * s);
    row->addChild(tile(std::move(swatch), choice.name, on, s, tileW, tileH, false,
                       [pick = themes.pick, id = choice.id](const InputArea::PointerData&) { pick(id); }));
  }
  if (row->children().size() == perRow) {
    grid->addChild(std::exchange(row, ui::row({.gap = gap, .width = width})));
  }
  row->addChild(addTile(themes.addName, s, tileW, tileH, themes.add));
  grid->addChild(std::move(row));
  return withSelectionRing(std::move(grid),
                           {.width = width,
                            .tileW = tileW,
                            .tileH = tileH,
                            .perRow = perRow,
                            .rows = (themes.choices.size() + perRow) / perRow, // the Add tile included
                            .gap = gap,
                            .rowGap = Tokens::spaceP12 * s},
                           selected, s);
}

std::unique_ptr<Node> PrefsInspector::withSelectionRing(std::unique_ptr<Node> grid, const TileGrid& layout,
                                                        std::optional<std::size_t> selected, float s) {
  if (!selected) {
    m_ringAt.reset();
    return grid;
  }
  const float cellH = layout.tileH + Tokens::spaceP8 * s + Tokens::typeFootnote.line * s;
  const std::pair to{static_cast<float>(*selected % layout.perRow) * (layout.tileW + layout.gap),
                     static_cast<float>(*selected / layout.perRow) * (cellH + layout.rowGap)};
  auto layers = slideSlot(layout.width, static_cast<float>(layout.rows) * cellH +
                                            static_cast<float>(layout.rows - 1) * layout.rowGap);
  layers->setClipChildren(false);
  layers->addChild(std::move(grid));
  auto ring = ui::column({.radius = Style::scaledRadiusSm(s),
                          .border = colorSpecFromRole(ColorRole::Label1),
                          .borderWidth = Style::focusRingWidth * s,
                          .width = layout.tileW,
                          .height = layout.tileH});
  ring->setParticipatesInLayout(false);
  Node* ringNode = layers->addChild(std::move(ring));
  SlideSlot* slot = layers.get();
  const std::pair from = m_ringAt.value_or(to);
  m_ringAt = to;
  slot->setSlide(ringNode, from.first, from.second);
  if (from != to && !MotionService::instance().reduced()) {
    m_window.animations().drive(0, 0.0F, 1.0F, Style::spring(Tokens::springSnap),
                                [this, slot, ringNode, from, to](float t) {
                                  slot->setSlide(ringNode, std::lerp(from.first, to.first, t), std::lerp(from.second, to.second, t));
                                  m_window.invalidate();
                                },
                                {}, ringNode);
  } else {
    slot->setSlide(ringNode, to.first, to.second);
  }
  return layers;
}
