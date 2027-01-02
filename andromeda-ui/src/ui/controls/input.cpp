#include <utility>
#include "ui/controls/input.h"
#include "core/input/pointer_axis.h"

#include "core/deferred_call.h"
#include "core/input/key_chord.h"
#include "core/input/key_modifiers.h"
#include "core/input/key_symbols.h"
#include "core/sys/secure_wipe.h"
#include "core/text_clipboard.h"
#include "core/input/cursor_shape.h"
#include "render/animation/animation.h"
#include "render/animation/animation_manager.h"
#include "render/core/color.h"
#include "render/text/cairo_text_renderer.h"
#include "render/core/render_styles.h"
#include "render/core/renderer.h"
#include "render/scene/glyph_node.h"
#include "render/scene/input_area.h"
#include "render/scene/rect_node.h"
#include "render/text/glyph_registry.h"
#include "ui/controls/box.h"
#include "ui/controls/label.h"
#include "ui/controls/scrollbar.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/string_utils.h"
#include "render/scene/text_input_service.h"
#include "render/scene/accessible.h"
#include "tokens/field.h"
#include "tokens/terminal.h"

#include "core/input/input_codes.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <functional>
#include <glib.h>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <string>

namespace {

  TextClipboard* g_clipboard = nullptr;
  Input::PasswordMaskStyle g_passwordMaskStyle = Input::PasswordMaskStyle::CircleFilled;
  bool g_readlineShortcuts = false;
  std::function<bool(std::uint32_t, std::uint32_t)> g_validateKeyMatcher;
  std::function<void(Input&, float, float)> g_contextMenu;

  constexpr float kMinWidth = 48.0F;
  constexpr float kCursorWidth = 1.25F;
  constexpr float kCursorPadV = 4.0F;
  constexpr float kCursorMinHeight = 14.0F;
  constexpr float kCursorHeightRatio = 0.50F;
  constexpr float kCursorRevealPadding = 2.0F;
  constexpr float kClearGlyphScale = 0.85F;
  constexpr auto kCursorBlinkResumeDelay = std::chrono::milliseconds(650);
  constexpr float kTextInnerInset = 3.0F;
  constexpr float kPlaceholderAlpha = 0.68F;
  constexpr float kPrimaryPlaceholderAlpha = 0.50F;
  constexpr float kPasswordGlyphScale = 0.82F;
  constexpr std::size_t kUndoStackLimit = 100;
  // Keep in sync with cairo_text_renderer single-texture width clip (GL_MAX_TEXTURE_SIZE).
  constexpr float kMaxLabelRasterWidth = 8192.0F - 64.0F;
  constexpr auto kTypingUndoCoalesceWindow = std::chrono::milliseconds(1000);
  // Multiline mode: vertical text inset, wheel step in lines, and the stub
  // highlight width (in em) marking a selected line break.
  TOKENS_LIVE(kMultilinePadV, Style::spaceSm);
  constexpr int kWheelScrollLines = 3;
  constexpr float kSelectionLineBreakStubEm = 0.4F;
  constexpr float kLineYEpsilon = 0.5F;

  bool sameLineY(float a, float b) noexcept { return std::abs(a - b) < kLineYEpsilon; }

  float chromeScaleForControlHeight(float controlHeight) noexcept {
    return std::max(0.1F, controlHeight / Style::controlHeight);
  }

  bool isWordCodepoint(const std::string& text, std::size_t bytePos) {
    if (bytePos >= text.size()) {
      return false;
    }

    const auto lead = static_cast<unsigned char>(text[bytePos]);
    if ((lead & 0x80U) != 0) {
      return true;
    }
    return std::isalnum(lead) != 0 || lead == '_';
  }

  char32_t passwordMaskCodepointForIndex(std::size_t index) {
    if (g_passwordMaskStyle == Input::PasswordMaskStyle::CircleFilled) {
      return GlyphRegistry::lookup("circle-filled");
    }
    static const std::array<char32_t, 7> randomCodepoints = {
        GlyphRegistry::lookup("circle-filled"),        GlyphRegistry::lookup("pentagon-filled"),
        GlyphRegistry::lookup("michelin-star-filled"), GlyphRegistry::lookup("square-rounded-filled"),
        GlyphRegistry::lookup("guitar-pick-filled"),   GlyphRegistry::lookup("blob-filled"),
        GlyphRegistry::lookup("triangle-filled"),
    };
    return randomCodepoints[index % randomCodepoints.size()];
  }

  void layoutPasswordMaskGlyph(
      Renderer& renderer, GlyphNode& glyph, char32_t codepoint, float glyphSize, float cellX, float cellSize,
      float inputHeight
  ) {
    glyph.setCodepoint(codepoint);
    glyph.setFontSize(glyphSize);
    glyph.setHitTestVisible(false);
    const auto metrics = renderer.measureGlyph(codepoint, glyphSize);
    // Shared horizontal em grid; per-glyph ink center on a common row line.
    const float cellCenterX = cellX + cellSize * 0.5F;
    const float emCenterX = glyphSize * 0.5F;
    const float inkCenterY = (metrics.top + metrics.bottom) * 0.5F;
    const float rowCenterY = inputHeight * 0.5F;
    glyph.setPosition(cellCenterX - emCenterX, rowCenterY - inkCenterY);
    // The node origin is the glyph baseline, so the ink center is the pivot animated scale/rotation must use.
    glyph.setTransformOrigin((metrics.left + metrics.right) * 0.5F, inkCenterY);
  }

  Color resolved(const Node* node, ColorRole role, float alpha = 1.0F) { return colorForRole(role, alpha, node); }

  // Whether text cut before `at` would tear a letter from its marks: a vowel sign, or a consonant joined to the one
  // before it, as in Nepali.
  bool insideLetter(std::string_view text, std::size_t at) {
    constexpr int kVirama = 9; // the canonical combining class of the sign that joins two consonants
    if (at == 0 || at >= text.size()) {
      return false;
    }
    const char* from = text.data() + at;
    const gunichar next = g_utf8_get_char(from);
    const gunichar previous = g_utf8_get_char(g_utf8_prev_char(from));
    constexpr gunichar kJoiner = 0x200D;
    return g_unichar_ismark(next) || next == kJoiner || previous == kJoiner || g_unichar_combining_class(previous) == kVirama;
  }

  bool isUtf8ContinuationByte(unsigned char value) noexcept { return (value & 0xC0U) == 0x80U; }

  std::size_t clampToUtf8Start(const std::string& text, std::size_t pos) {
    pos = std::min(pos, text.size());
    while (pos > 0 && pos < text.size() && isUtf8ContinuationByte(static_cast<unsigned char>(text[pos]))) {
      --pos;
    }
    return pos;
  }

  std::size_t clampToUtf8End(const std::string& text, std::size_t pos) {
    pos = std::min(pos, text.size());
    while (pos < text.size() && isUtf8ContinuationByte(static_cast<unsigned char>(text[pos]))) {
      ++pos;
    }
    return pos;
  }

  std::int32_t byteOffsetToProtocolInt(std::size_t value) {
    return static_cast<std::int32_t>(
        std::min<std::size_t>(value, static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max()))
    );
  }

} // namespace

Input::Input()
    : m_scrollX(*this, [this](bool /*moved*/) { scrollShown(); }),
      m_scrollY(*this, [this](bool /*moved*/) { scrollShown(); }) {
  setAccessible({.role = AccessibleRole::TextField, .text = std::string()});
  accessibleState().offsetAtPoint = [this](float x, float y) {
    float areaX = 0.0F;
    float areaY = 0.0F;
    // Outside the area the nearest character answers, as a press does.
    (void)Node::mapFromScene(m_inputArea, x, y, areaX, areaY);
    const std::size_t byte = std::min(byteOffsetAt(areaX, areaY), m_value.size());
    return accessibleCharCount(std::string_view(m_value).substr(0, byte));
  };
  // 0: background
  auto bg = std::make_unique<RectNode>();
  m_background = static_cast<RectNode*>(addChild(std::move(bg)));

  // 1: text viewport clip layer
  auto textViewport = std::make_unique<Node>();
  textViewport->setClipChildren(true);
  textViewport->setHitTestVisible(false);
  m_textViewport = addChild(std::move(textViewport));

  // Text-layer children:
  // 0: selection highlight (rendered behind text)
  auto sel = std::make_unique<RectNode>();
  sel->setStyle(
      RoundedRectStyle{
          .fill = resolved(this, ColorRole::Accent),
          .fillMode = FillMode::Solid,
          .radius = 2.0F,
      }
  );
  sel->setOpacity(0.3F);
  sel->setVisible(false);
  m_selectionRect = static_cast<RectNode*>(m_textViewport->addChild(std::move(sel)));

  // 1: text
  auto label = std::make_unique<Label>();
  label->setFontSize(m_fontSize);
  label->setMaxLines(1);
  label->setColor(colorSpecFromRole(ColorRole::Label1));
  m_label = static_cast<Label*>(m_textViewport->addChild(std::move(label)));

  // 2: cursor
  auto cursor = std::make_unique<RectNode>();
  cursor->setStyle(
      RoundedRectStyle{
          .fill = resolved(this, ColorRole::Accent),
          .fillMode = FillMode::Solid,
          .radius = 1.0F,
      }
  );
  cursor->setVisible(false);
  m_cursor = static_cast<RectNode*>(m_textViewport->addChild(std::move(cursor)));

  // Full-field input area.
  auto area = std::make_unique<InputArea>();
  area->setFocusable(true);
  area->setTextInputClient(this);
  area->setCursorShape(CursorShape::Text);
  area->setOnEnter([this](const InputArea::PointerData& /*data*/) { applyVisualState(); });
  area->setOnLeave([this] { applyVisualState(); });
  area->setOnFocusGain([this] {
    revealCursor();
    startCursorBlink();
    applyVisualState();
    markLayoutDirty();
    // Focus gain is delivered before pointer press in the same dispatch pass.
    // Defer scroll-to-caret so click placement sees the blurred scroll offset (0).
    const std::weak_ptr<int> alive = m_aliveToken;
    DeferredCall::callLater([this, alive] {
      if (alive.expired() || m_inputArea == nullptr || !m_inputArea->focused()) {
        return;
      }
      requestCaretUpdate();
    });
    if (m_onFocusGain) {
      m_onFocusGain();
    }
  });
  area->setOnWindowActive([this](bool active) {
    if (active == m_windowActive) {
      return;
    }
    m_windowActive = active;
    if (active) {
      restartCursorBlink();
      return;
    }
    stopCursorBlink();
    updateCursorVisibility();
    markPaintDirty();
  });
  area->setOnFocusLoss([this] {
    const bool removedPreedit = removePreeditText();
    stopCursorBlink();
    updateCursorVisibility();
    m_followCaret = false;
    if (!multiline()) {
      m_scrollOffset = 0.0F;
    }
    applyVisualState();
    markLayoutDirty();
    if (removedPreedit) {
      updateDisplayText();
      markTextContentChanged();
    }
    if (m_submitOnFocusLoss && m_onSubmit) {
      m_onSubmit(m_value);
    }
    if (m_onFocusLoss) {
      m_onFocusLoss();
    }
  });
  // Right press only with a menu host (desk apps); elsewhere it reaches the parent's own context menu.
  area->setAcceptedButtons(g_contextMenu ? InputArea::buttonMask({BTN_LEFT, BTN_MIDDLE, BTN_RIGHT})
                                         : InputArea::buttonMask({BTN_LEFT, BTN_MIDDLE}));
  area->setOnPress([this](const InputArea::PointerData& data) {
    if (data.button == BTN_RIGHT) {
      // Cut / Copy / Paste / Select All, as every toolkit's text field (the host opens the menu).
      if (data.pressed && g_contextMenu) {
        g_contextMenu(*this, data.sceneX, data.sceneY);
      }
      return;
    }
    if (!data.pressed && data.button == BTN_LEFT) {
      publishPrimary(); // a drag, double or triple click selected: select to copy
    }
    if (data.pressed) {
      pointerSelectionStarted();
      resetUndoCoalescing();
      m_goalCaretX = -1.0F;
      const std::size_t offset = byteOffsetAt(data.localX, data.localY);
      if (data.button == BTN_MIDDLE) {
        pastePrimaryAt(offset);
        return;
      }
      const int clicks = m_clicks.press(data.time, data.localX, data.localY);
      if (clicks == 2) {
        m_pointerSelectGranularity = PointerSelectGranularity::Word;
        selectWordAtByteOffset(offset);
        m_pointerSelectPivotStart = selectionStart();
        m_pointerSelectPivotEnd = selectionEnd();
      } else if (clicks == 3) {
        m_pointerSelectGranularity = PointerSelectGranularity::Line;
        selectLineAtByteOffset(offset);
        m_pointerSelectPivotStart = selectionStart();
        m_pointerSelectPivotEnd = selectionEnd();
      } else {
        m_pointerSelectGranularity = PointerSelectGranularity::Character;
        m_pointerSelectPivotStart = offset;
        m_pointerSelectPivotEnd = offset;
        m_cursorPos = offset;
        m_selectionAnchor = offset;
      }
      requestCaretUpdate();
      revealCursor();
      notifyTextInputStateChanged(TextInputChangeCause::Other);
    }
  });
  area->setOnMotion([this](const InputArea::PointerData& data) {
    if (m_inputArea != nullptr && m_inputArea->pressed()) {
      resetUndoCoalescing();
      m_goalCaretX = -1.0F;
      const float textStartX = m_horizontalPadding + kTextInnerInset;
      if (multiline()) {
        // Drag near the top/bottom edge pans the viewport a line per motion event.
        const float heightPx = height() > 0.0F ? height() : m_controlHeight;
        const float edgePx = 12.0F;
        if (data.localY <= edgePx) {
          placeScrollY(m_scrollOffsetY - currentLineHeight());
        } else if (data.localY >= heightPx - edgePx) {
          placeScrollY(m_scrollOffsetY + currentLineHeight());
        }
        const std::size_t offset =
            pointToByteOffset(data.localX - textStartX + m_scrollOffset, data.localY - kMultilinePadV + m_scrollOffsetY);
        extendPointerSelectionToByteOffset(offset);
        if (m_lines == Lines::NoWrap) {
          ensureCursorVisible();
        }
        if ((offset==0 && data.localY<=edgePx && extendPastPage(false)) ||
            (offset==m_value.size() && data.localY>=heightPx-edgePx && extendPastPage(true))) return;
        updateInteractiveGeometry();
        updateCursorVisibility();
        markPaintDirty();
        revealCursor();
        notifyTextInputStateChanged(TextInputChangeCause::Other);
        return;
      }
      const float widthPx = width() > 0.0F ? width() : kMinWidth;
      const float edgePx = std::max(12.0F, m_horizontalPadding);
      const float scrollNudge = std::max(4.0F, textViewportWidth() * 0.02F);
      bool handledByEdgeScroll = false;
      std::size_t offset = m_cursorPos;
      if (data.localX <= edgePx) {
        m_scrollOffset -= scrollNudge;
        offset = prevCharPos(m_value, m_cursorPos);
        handledByEdgeScroll = true;
      } else if (data.localX >= widthPx - edgePx) {
        m_scrollOffset += scrollNudge;
        offset = nextCharPos(m_value, m_cursorPos);
        handledByEdgeScroll = true;
      }
      clampScrollOffset();
      if (!handledByEdgeScroll) {
        offset = xToByteOffset(data.localX - textStartX + m_scrollOffset - m_contentLeadSlack);
      }
      extendPointerSelectionToByteOffset(offset);
      requestCaretUpdate();
      revealCursor();
      notifyTextInputStateChanged(TextInputChangeCause::Other);
    }
  });
  area->setOnAxisHandler([this](const InputArea::PointerData& data) {
    const bool vertical = data.axis == PointerAxis::Vertical;
    if (multiline()) {
      if (!vertical && m_lines != Lines::NoWrap) {
        return false;
      }
      ScrollMotion& scroll = vertical ? m_scrollY : m_scrollX;
      if (scroll.last() <= scroll.first()) {
        return false;
      }
      const float distance = data.scrollDelta(currentLineHeight() * static_cast<float>(kWheelScrollLines));
      if (data.axisSource == AxisSource::Finger) {
        scroll.fingerMove(distance);
      } else {
        scroll.step(distance, data.axisLines);
      }
      return true;
    }
    if (!vertical || m_inputArea == nullptr || !m_inputArea->focused()) {
      return false;
    }
    const float delta = data.scrollSteps();
    if (delta == 0.0F) {
      return false;
    }
    resetUndoCoalescing();
    // Wheel should move caret through text, not pan viewport directly.
    constexpr int kWheelCaretStep = 1;
    if (delta > 0.0F) {
      for (int i = 0; i < kWheelCaretStep; ++i) {
        m_cursorPos = prevCharPos(m_value, m_cursorPos);
      }
    } else {
      for (int i = 0; i < kWheelCaretStep; ++i) {
        m_cursorPos = nextCharPos(m_value, m_cursorPos);
      }
    }
    m_selectionAnchor = m_cursorPos;
    requestCaretUpdate();
    revealCursor();
    notifyTextInputStateChanged(TextInputChangeCause::Other);
    return true;
  });
  area->setOnAxisStop([this](std::uint32_t axis) {
    return multiline() && (axis == PointerAxis::Vertical ? m_scrollY : m_scrollX).fingerUp();
  });
  area->setOnKeyDown([this](const InputArea::KeyData& k) { handleKey(k.sym, k.utf32, k.modifiers, k.preedit); });
  m_inputArea = static_cast<InputArea*>(addChild(std::move(area)));

  // Optional clear button, kept above the full-field input area for hit-testing.
  auto clearButtonArea = std::make_unique<InputArea>();
  clearButtonArea->setOnEnter([this](const InputArea::PointerData& /*data*/) { applyVisualState(); });
  clearButtonArea->setOnLeave([this] { applyVisualState(); });
  clearButtonArea->setOnClick([this](const InputArea::PointerData& data) {
    if (data.button == BTN_LEFT) {
      clearFromButton();
    }
  });
  clearButtonArea->setVisible(false);
  m_clearButtonArea = static_cast<InputArea*>(addChild(std::move(clearButtonArea)));

  auto clearGlyph = std::make_unique<GlyphNode>();
  clearGlyph->setCodepoint(GlyphRegistry::lookup("close"));
  clearGlyph->setHitTestVisible(false);
  m_clearButtonGlyph = static_cast<GlyphNode*>(m_clearButtonArea->addChild(std::move(clearGlyph)));

  applyVisualState();
  m_paletteConn = paletteChanged().connect([this] {
    updateDisplayText();
    applyVisualState();
  });
  m_inputBordersConn = Style::inputBordersChanged().connect([this] { applyVisualState(); });
}

Input::~Input() {
  if (m_passwordMode) {
    util::secureWipe(m_value);
    if (auto& text = accessibleState().text) {
      util::secureWipe(*text);
    }
    util::secureWipe(m_labelVisibleSlice);
  }
  if (m_textInputService != nullptr) {
    m_textInputService->clearFocusedClient(this);
  }
}

void Input::setValue(std::string_view value) {
  if (m_passwordMode) {
    util::secureWipe(m_value);
  }
  resetPreedit();
  showDropCaret(std::nullopt);
  m_value = std::string(value);
  m_cursorPos = m_value.size();
  m_selectionAnchor = m_cursorPos;
  m_goalCaretX = -1.0F;
  clearEditHistory();
  updateDisplayText();
  notifyTextInputStateChanged(TextInputChangeCause::Other);
  markTextContentChanged();
}

void Input::setPlaceholder(std::string_view placeholder) {
  // The placeholder names a field that has no label of its own.
  auto& accessible = accessibleState();
  if (accessible.name.empty() || accessible.name == accessible.description) {
    accessible.name = std::string(placeholder);
  }
  accessible.description = std::string(placeholder);
  m_placeholder = std::string(placeholder);
  if (m_value.empty()) {
    updateDisplayText();
    markLayoutDirty();
  }
}

void Input::setCaption(std::string_view caption) {
  if (caption.empty()) {
    if (m_caption != nullptr) {
      m_caption->setVisible(false);
      accessibleState().name = m_placeholder;
    }
  } else {
    if (m_caption == nullptr) {
      auto label = std::make_unique<Label>();
      label->setMaxLines(1);
      label->setHitTestVisible(false);
      label->setFontWeight(FontWeight::Medium);
      label->setColor(colorSpecFromRole(ColorRole::Label2));
      m_caption = static_cast<Label*>(addChild(std::move(label)));
    }
    m_caption->setText(caption);
    m_caption->setVisible(true);
    accessibleState().name = std::string(caption);
  }
  markLayoutDirty();
}

std::pair<float, float> Input::valueBand(float height) const noexcept {
  if (m_caption == nullptr || !m_caption->visible() || multiline()) {
    return {0.0F, height};
  }
  const float k = m_fontSize / Style::fontSizeBody;
  const float captionLine = Tokens::typeCaption.line * k;
  const float valueLine = Tokens::typeBody.line * k;
  const float gap = Tokens::spaceP4 * k;
  const float captionY = std::round((height - captionLine - gap - valueLine) * 0.5F);
  return {captionY + captionLine + gap - kCursorPadV, valueLine + 2.0F * kCursorPadV};
}

void Input::setFontSize(float size) {
  m_fontSize = std::max(1.0F, size);
  if (m_label != nullptr) {
    m_label->setFontSize(m_fontSize);
  }
  markTextContentChanged();
}

void Input::setControlHeight(float height) {
  m_controlHeight = std::max(1.0F, height);
  markLayoutDirty();
}

void Input::setHorizontalPadding(float padding) {
  m_horizontalPadding = std::max(0.0F, padding);
  markLayoutDirty();
}

void Input::setTextWidthLimit(float width) {
  width = std::max(0.0F, width);
  if (m_textWidthLimit == width) {
    return;
  }
  m_textWidthLimit = width;
  markLayoutDirty();
}

void Input::setClearButtonEnabled(bool enabled) {
  if (m_clearButtonEnabled == enabled) {
    return;
  }
  m_clearButtonEnabled = enabled;
  markLayoutDirty();
}

void Input::setPasswordMode(bool enabled) {
  // Mutually exclusive with multiline; multiline wins.
  if (enabled && multiline()) {
    return;
  }
  if (m_passwordMode == enabled) {
    return;
  }
  if (!enabled) {
    rewrapValue();
  }
  m_passwordMode = enabled;
  m_passwordRevealed = false;
  accessibleState().role = enabled ? AccessibleRole::PasswordField : AccessibleRole::TextField;
  m_label->setSensitive(enabled);
  // The value was drawn unmasked before, so a text cache may hold it.
  if (enabled && !m_value.empty()) {
    CairoTextRenderer::forgetAllText();
  }
  if (m_passwordMode) {
    clearEditHistory();
  } else {
    syncPasswordGlyphNodes(0);
  }
  updateDisplayText();
  notifyTextInputStateChanged(TextInputChangeCause::Other);
  markTextContentChanged();
}

void Input::setPasswordRevealed(bool revealed) {
  if (!m_passwordMode || m_passwordRevealed == revealed) {
    return;
  }
  m_passwordRevealed = revealed;
  if (m_passwordRevealed) {
    syncPasswordGlyphNodes(0);
  }
  updateDisplayText();
  notifyTextInputStateChanged(TextInputChangeCause::Other);
  markTextContentChanged();
}

void Input::setMultiline(bool enabled) { setLines(enabled ? Lines::Wrap : Lines::Single); }

void Input::setLines(Lines lines) {
  if (m_lines == lines) {
    return;
  }
  m_lines = lines;
  const bool enabled = lines != Lines::Single;
  if (enabled && m_passwordMode) {
    rewrapValue();
    m_passwordMode = false;
    m_passwordRevealed = false;
    accessibleState().role = AccessibleRole::TextField;
    syncPasswordGlyphNodes(0);
  }
  if (m_label != nullptr) {
    m_label->setMaxLines(enabled ? 0 : 1);
    if (!enabled) {
      m_label->setMaxWidth(0.0F);
    }
  }
  if (!enabled) {
    syncSelectionLineRects(0);
    if (m_selectionRect != nullptr) {
      m_selectionRect->setVisible(false);
    }
  }
  if (enabled && m_scrollbar == nullptr) {
    auto scrollbar = std::make_unique<Scrollbar>();
    scrollbar->setOnScrollChanged([this](float offset) { scrollTo(offset); });
    m_scrollbar = static_cast<Scrollbar*>(addChild(std::move(scrollbar)));
  }
  if (m_scrollbar != nullptr) {
    m_scrollbar->setVisible(enabled);
  }
  m_scrollX.setRange(0.0F, 0.0F);
  m_scrollX.place(0.0F);
  m_scrollOffset = 0.0F;
  m_textTop = 0.0F;
  placeScrollY(0.0F);
  m_goalCaretX = -1.0F;
  m_stopsBuiltForWidth = -1.0F;
  updateDisplayText();
  notifyTextInputStateChanged(TextInputChangeCause::Other);
  markTextContentChanged();
}

void Input::setInvalid(bool invalid) {
  if (m_invalid == invalid) {
    return;
  }
  m_invalid = invalid;
  applyVisualState();
  markPaintDirty();
}

void Input::setCapsule(bool capsule) {
  if (m_capsule == capsule) {
    return;
  }
  m_capsule = capsule;
  applyVisualState();
}

void Input::setFrameVisible(bool visible) {
  if (m_frameVisible == visible) {
    return;
  }
  m_frameVisible = visible;
  applyVisualState();
  markPaintDirty();
}

void Input::setEmbeddedOnSolidPrimary(bool embedded) {
  if (m_embeddedOnSolidPrimary == embedded) {
    return;
  }
  m_embeddedOnSolidPrimary = embedded;
  applyVisualState();
  markPaintDirty();
}

void Input::setFontWeight(FontWeight fontWeight) {
  if (m_label != nullptr) {
    m_label->setFontWeight(fontWeight);
  }
  markTextContentChanged();
}

void Input::setFontFamily(std::string family) {
  if (m_label != nullptr) {
    m_label->setFontFamily(std::move(family));
  }
  markTextContentChanged();
}

void Input::setHangWraps(bool hang) {
  if (m_label == nullptr || m_label->font().hangWraps == hang) {
    return;
  }
  m_label->setHangWraps(hang);
  markTextContentChanged();
}

void Input::setTabWidth(int columns) {
  columns = std::max(0, columns);
  if (m_label == nullptr || m_label->font().tabWidth == columns) {
    return;
  }
  m_label->setTabWidth(columns);
  markTextContentChanged();
}

void Input::setLineSpacing(float factor) {
  factor = std::max(0.0F, factor);
  if (m_label == nullptr || m_label->font().lineSpacing == factor) {
    return;
  }
  m_label->setLineSpacing(factor);
  markTextContentChanged();
}

float Input::paddingForTextWidth(float fieldWidth, float textWidth) noexcept {
  return std::max(0.0F, (fieldWidth - textWidth) * 0.5F - kTextInnerInset);
}

void Input::setUnderlays(std::vector<Underlay> rects) {
  const float fieldWidth = width();
  const float fieldHeight = height();
  std::erase_if(rects, [&](Underlay& rect) {
    const float left = std::max(rect.x, 0.0F);
    const float top = std::max(rect.y, 0.0F);
    const float right = rect.bleeds ? 2.0F * fieldWidth : std::min(rect.x + rect.width, fieldWidth);
    const float bottom = std::min(rect.y + rect.height, fieldHeight);
    rect.x = left;
    rect.y = top;
    rect.width = right - left;
    rect.height = bottom - top;
    return rect.width <= 0.0F || rect.height <= 0.0F;
  });
  if (rects.empty() && m_underlays.empty()) {
    return;
  }
  while (m_underlays.size() > rects.size()) {
    (void)removeChild(m_underlays.back());
    m_underlays.pop_back();
  }
  while (m_underlays.size() < rects.size()) {
    auto box = std::make_unique<Box>();
    box->setHitTestVisible(false);
    m_underlays.push_back(static_cast<Box*>(insertChildAt(1, std::move(box))));
  }
  for (std::size_t i = 0; i < rects.size(); ++i) {
    const Underlay& rect = rects[i];
    Box* box = m_underlays[i];
    box->setPosition(rect.x, rect.y);
    box->setFrameSize(rect.width, rect.height);
    box->setRadius(rect.radius);
    box->setFill(rect.fill);
  }
  markPaintDirty();
}

void Input::setFontFeatures(std::string features) {
  if (m_label == nullptr || m_label->font().features == features) {
    return;
  }
  m_label->setFontFeatures(std::move(features));
  markTextContentChanged();
}

void Input::setSelectionColor(std::optional<ColorSpec> color) {
  if (m_selectionColor == color) {
    return;
  }
  m_selectionColor = std::move(color);
  applyVisualState();
}

void Input::setShowWhitespace(ShowWhitespace mode) {
  if (m_label == nullptr || m_label->font().showWhitespace == mode) {
    return;
  }
  m_label->setShowWhitespace(mode);
  markTextContentChanged();
}

void Input::setWhitespaceInk(std::uint32_t rgba) {
  if (m_label == nullptr || m_label->font().whitespaceInk == rgba) {
    return;
  }
  m_label->setWhitespaceInk(rgba);
  markTextContentChanged();
}

void Input::setMinLayoutWidth(float width) {
  const float next = std::max(0.0F, width);
  if (m_minLayoutWidth == next) {
    return;
  }
  m_minLayoutWidth = next;
  markLayoutDirty();
}

void Input::setTextAlign(TextAlign align) {
  if (m_textAlign == align) {
    return;
  }
  m_textAlign = align;
  markLayoutDirty();
}

void Input::setOnChange(std::function<void(const std::string&)> callback) { m_onChange = std::move(callback); }

void Input::setOnSubmit(std::function<void(const std::string&)> callback) { m_onSubmit = std::move(callback); }

void Input::setOnKeyEvent(std::function<bool(std::uint32_t, std::uint32_t)> callback) {
  m_onKeyEvent = std::move(callback);
}

void Input::setOnFocusLoss(std::function<void()> callback) { m_onFocusLoss = std::move(callback); }

void Input::setOnFocusGain(std::function<void()> callback) { m_onFocusGain = std::move(callback); }

void Input::setSubmitOnFocusLoss(bool enabled) { m_submitOnFocusLoss = enabled; }

void Input::setSubmitOnEnter(bool enabled) { m_submitOnEnter = enabled; }

void Input::setSurfaceOpacity(float opacity) {
  const float clamped = std::clamp(opacity, 0.0F, 1.0F);
  if (m_surfaceOpacity == clamped) {
    return;
  }
  m_surfaceOpacity = clamped;
  applyVisualState();
}

void Input::setSurfaceRole(ColorRole role) {
  if (m_surfaceRole == role) {
    return;
  }
  m_surfaceRole = role;
  applyVisualState();
}

void Input::setTextColorOverride(std::optional<Color> text, std::optional<Color> placeholder) {
  if (m_textOverride == text && m_placeholderOverride == placeholder) {
    return;
  }
  m_textOverride = text;
  m_placeholderOverride = placeholder;
  applyVisualState();
}

void Input::setFrameRadius(float radius) {
  const float clamped = std::max(0.0F, radius);
  if (m_frameRadius == clamped) {
    return;
  }
  m_frameRadius = clamped;
  applyVisualState();
}

void Input::setEnabled(bool enabled) {
  accessibleState().disabled = !enabled;
  if (m_enabled == enabled) {
    return;
  }
  m_enabled = enabled;
  if (m_inputArea != nullptr) {
    m_inputArea->setEnabled(enabled);
  }
  if (m_clearButtonArea != nullptr) {
    m_clearButtonArea->setEnabled(enabled);
  }
  setOpacity(Style::enabledOpacity(enabled));
  applyVisualState();
}

void Input::setTextClipboard(TextClipboard* clipboard) noexcept { g_clipboard = clipboard; }

void Input::publishPrimary() {
  if (g_clipboard != nullptr && hasSelection() && !m_passwordMode) {
    g_clipboard->setPrimaryText(selectedText());
  }
}

bool Input::insertPaste(const std::optional<std::string>& text) {
  if (!text.has_value()) {
    return false;
  }
  pushUndoSnapshot(EditCoalesceKind::Discrete);
  if (hasSelection()) {
    deleteSelection();
  }
  insertValue(m_cursorPos, *text);
  m_cursorPos += text->size();
  m_selectionAnchor = m_cursorPos;
  return true;
}

void Input::applyLateEdit() {
  updateDisplayText();
  markTextContentChanged();
  revealCursor();
  notifyTextInputStateChanged(TextInputChangeCause::Other);
  if (m_onChange) {
    m_onChange(m_value);
  }
}

void Input::pastePrimaryAt(std::size_t offset) {
  if (g_clipboard == nullptr || !m_enabled || isReadOnlyVisual()) {
    return;
  }
  g_clipboard->requestPrimaryText([this, offset, alive = std::weak_ptr<int>(m_aliveToken)](std::optional<std::string> text) {
    if (alive.expired() || !text.has_value() || text->empty()) {
      return;
    }
    // As in GTK and Qt: the text goes where the middle click is, not over the selection.
    std::size_t at = std::min(offset, m_value.size());
    while (at > 0 && at < m_value.size() && (static_cast<unsigned char>(m_value[at]) & 0xC0U) == 0x80U) {
      --at; // the value may have changed since the click: never split a UTF-8 sequence
    }
    // Text an input method still composes goes first, as for Ctrl+V: its next event would cut at the old place.
    const std::size_t composed = m_preeditStart;
    const std::size_t composedEnd = m_preeditStart + m_preeditLen;
    const std::size_t replaced = m_preeditSelection.size();
    if (removePreeditText() && at > composed) {
      at = at >= composedEnd ? at - (composedEnd - composed) + replaced : composed;
      at = std::min(at, m_value.size());
    }
    pushUndoSnapshot(EditCoalesceKind::Discrete);
    insertValue(at, *text);
    m_cursorPos = at + text->size();
    m_selectionAnchor = m_cursorPos;
    applyLateEdit();
  });
}

void Input::setContextMenuHandler(std::function<void(Input&, float sceneX, float sceneY)> handler) noexcept {
  g_contextMenu = std::move(handler);
}

TextClipboard* Input::textClipboard() noexcept { return g_clipboard; }

void Input::setValidateKeyMatcher(std::function<bool(std::uint32_t, std::uint32_t)> matcher) noexcept {
  g_validateKeyMatcher = std::move(matcher);
}

void Input::setPasswordMaskStyle(PasswordMaskStyle style) noexcept { g_passwordMaskStyle = style; }

void Input::setReadlineShortcutsEnabled(bool enabled) noexcept { g_readlineShortcuts = enabled; }

void Input::selectAll() {
  resetUndoCoalescing();
  m_selectionAnchor = 0;
  m_cursorPos = m_value.size();
  updateInteractiveGeometry();
  notifyTextInputStateChanged(TextInputChangeCause::Other);
  markPaintDirty();
}

void Input::selectRange(std::size_t start, std::size_t end) {
  resetUndoCoalescing();
  m_selectionAnchor = std::min(start, m_value.size());
  m_cursorPos = std::min(end, m_value.size());
  syncAccessibleText();
  updateInteractiveGeometry();
  notifyTextInputStateChanged(TextInputChangeCause::Other);
  markPaintDirty();
}

void Input::moveCaretLeft(bool shift) {
  resetUndoCoalescing();
  if (!shift && hasSelection()) {
    m_cursorPos = selectionStart();
    m_selectionAnchor = m_cursorPos;
  } else {
    m_cursorPos = stepBack(m_cursorPos);
    if (!shift) {
      m_selectionAnchor = m_cursorPos;
    }
  }
  requestCaretUpdate();
  revealCursor();
  notifyTextInputStateChanged(TextInputChangeCause::Other);
}

void Input::moveCaretRight(bool shift) {
  resetUndoCoalescing();
  if (!shift && hasSelection()) {
    m_cursorPos = selectionEnd();
    m_selectionAnchor = m_cursorPos;
  } else {
    m_cursorPos = stepForward(m_cursorPos);
    if (!shift) {
      m_selectionAnchor = m_cursorPos;
    }
  }
  requestCaretUpdate();
  revealCursor();
  notifyTextInputStateChanged(TextInputChangeCause::Other);
}

void Input::clearSelection() {
  resetUndoCoalescing();
  m_selectionAnchor = m_cursorPos;
  updateInteractiveGeometry();
  notifyTextInputStateChanged(TextInputChangeCause::Other);
  markPaintDirty();
}

TextInputState Input::textInputState() const {
  std::string surrounding = m_value;
  std::size_t cursor = clampToUtf8End(m_value, m_cursorPos);
  std::size_t anchor = clampToUtf8End(m_value, m_selectionAnchor);
  if (m_preeditLen > 0 && m_preeditStart <= surrounding.size()) {
    const std::size_t preeditStart = clampToUtf8End(surrounding, m_preeditStart);
    const std::size_t preeditLen = std::min(m_preeditLen, surrounding.size() - preeditStart);
    const std::size_t preeditEnd = preeditStart + preeditLen;
    surrounding.replace(preeditStart, preeditLen, m_preeditSelection);
    const auto adjustOffset = [preeditStart, preeditEnd](std::size_t pos) {
      if (pos <= preeditStart) {
        return pos;
      }
      if (pos <= preeditEnd) {
        return preeditStart;
      }
      return pos - (preeditEnd - preeditStart);
    };
    cursor = adjustOffset(cursor);
    anchor = adjustOffset(anchor);
    if (!m_preeditSelection.empty()) {
      cursor = preeditStart + (m_preeditBackward ? 0 : m_preeditSelection.size());
      anchor = preeditStart + (m_preeditBackward ? m_preeditSelection.size() : 0);
    }
  }

  float cursorSceneX = 0.0F;
  float cursorSceneY = 0.0F;
  if (m_textViewport != nullptr) {
    Node::absolutePosition(m_textViewport, cursorSceneX, cursorSceneY);
  }
  if (m_cursor != nullptr) {
    cursorSceneX += m_cursor->x();
    cursorSceneY += m_cursor->y();
  }

  const bool password = m_passwordMode;
  if (password) {
    util::secureWipe(surrounding);
  }
  const float cursorWidth = m_cursor != nullptr ? m_cursor->width() : 1.0F;
  const float cursorHeight = m_cursor != nullptr ? m_cursor->height() : m_controlHeight;
  return TextInputState{
      .surroundingText = password ? std::string{} : std::move(surrounding),
      .cursor = byteOffsetToProtocolInt(cursor),
      .anchor = byteOffsetToProtocolInt(anchor),
      .cursorRectX = static_cast<std::int32_t>(std::round(cursorSceneX)),
      .cursorRectY = static_cast<std::int32_t>(std::round(cursorSceneY)),
      .cursorRectWidth = static_cast<std::int32_t>(std::max(1.0F, std::round(cursorWidth))),
      .cursorRectHeight = static_cast<std::int32_t>(std::max(1.0F, std::round(cursorHeight))),
      .purpose = password ? TextInputPurpose::Password : TextInputPurpose::Normal,
      .sendSurroundingText = !password,
      .sensitiveData = password,
      .hiddenText = passwordMasked(),
      .preeditVisible = !password,
  };
}

void Input::textInputApplyEdit(const TextInputEdit& edit) {
  clampEditState();

  bool displayChanged = removePreeditText();
  const bool permanentEdit = edit.hasDelete || edit.hasCommitText;
  if (permanentEdit) {
    pushUndoSnapshot(EditCoalesceKind::Discrete);
  }

  bool permanentChanged = false;
  std::optional<std::string> permanentValue;

  if (edit.hasDelete) {
    permanentChanged = deleteSurroundingText(edit.deleteBeforeLength, edit.deleteAfterLength) || permanentChanged;
    displayChanged = displayChanged || permanentChanged;
  }

  if (edit.hasCommitText) {
    if (hasSelection()) {
      deleteSelection();
      permanentChanged = true;
      displayChanged = true;
    }
    if (!edit.commitText.empty()) {
      insertValue(m_cursorPos, edit.commitText);
      m_cursorPos += edit.commitText.size();
      m_selectionAnchor = m_cursorPos;
      permanentChanged = true;
      displayChanged = true;
    }
  }

  if (permanentChanged) {
    noteTypingEditEnd();
    permanentValue = m_value;
  }

  if (edit.hasPreedit) {
    if (!edit.preeditText.empty()) {
      std::string replaced;
      bool replacedBackward = false;
      if (hasSelection()) {
        if (multiline() && !m_passwordMode) {
          replaced = m_value.substr(selectionStart(), selectionEnd() - selectionStart());
          replacedBackward = m_cursorPos < m_selectionAnchor;
        }
        deleteSelection();
      }
      m_preeditSelection = std::move(replaced);
      m_preeditBackward = replacedBackward;
      m_preeditStart = m_cursorPos;
      m_preeditLen = edit.preeditText.size();
      insertValue(m_cursorPos, edit.preeditText);
      const std::size_t preeditEnd = m_preeditStart + m_preeditLen;
      auto cursorOffset =
          edit.preeditCursorBegin < 0 ? m_preeditLen : static_cast<std::size_t>(edit.preeditCursorBegin);
      auto anchorOffset = edit.preeditCursorEnd < 0 ? cursorOffset : static_cast<std::size_t>(edit.preeditCursorEnd);
      cursorOffset = clampToUtf8End(edit.preeditText, std::min(cursorOffset, m_preeditLen));
      anchorOffset = clampToUtf8End(edit.preeditText, std::min(anchorOffset, m_preeditLen));
      m_cursorPos = std::min(preeditEnd, m_preeditStart + cursorOffset);
      m_selectionAnchor = std::min(preeditEnd, m_preeditStart + anchorOffset);
      displayChanged = true;
    } else {
      resetPreedit();
    }
  }

  if (displayChanged || edit.submit) {
    updateDisplayText();
    markTextContentChanged();
    updateInteractiveGeometry();
    revealCursor();
    markPaintDirty();
  }

  std::optional<std::string> submitValue = edit.submit ? std::optional<std::string>{m_value} : std::nullopt;
  const auto onChange = m_onChange;
  const auto onSubmit = m_onSubmit;
  if (permanentValue.has_value() && onChange) {
    onChange(*permanentValue);
  }
  if (submitValue.has_value() && onSubmit) {
    onSubmit(*submitValue);
  }
  if (m_passwordMode) {
    if (permanentValue.has_value()) {
      util::secureWipe(*permanentValue);
    }
    if (submitValue.has_value()) {
      util::secureWipe(*submitValue);
    }
  }
}

void Input::textInputResetPreedit() {
  if (!removePreeditText()) {
    return;
  }
  updateDisplayText();
  markTextContentChanged();
  updateInteractiveGeometry();
  revealCursor();
  markPaintDirty();
}

void Input::textInputActivated(TextInputService& service) { m_textInputService = &service; }

void Input::textInputDeactivated(TextInputService& service) {
  if (m_textInputService == &service) {
    m_textInputService = nullptr;
  }
}

void Input::markTextContentChanged() {
  m_textMetricsDirty = true;
  markLayoutDirty();
}

void Input::rebuildCursorStopsFull(Renderer& renderer) {
  const bool showPasswordGlyphs = passwordMasked() && !m_value.empty();

  m_stopByte.clear();
  m_stopX.clear();
  m_stopRect.clear();
  m_charSpans.clear();
  m_stopByte.push_back(0);
  m_stopX.push_back(0.0F);
  m_stopsInLogicalOrder = true;
  m_stopsBuiltForWidth = wrapWidth();
  m_multilineLabelX = 0.0F;

  if (m_value.empty()) {
    if (multiline()) {
      float height = renderer.fontRowExtent(m_fontSize, m_label->font());
      // Spans give an empty text's row its height as they would the first line typed.
      if (const auto& spans = m_label->font().spans; spans && !spans->empty() && spans->front().lineHeight > 0.0F) {
        height = spans->front().lineHeight * renderer.textScale();
      }
      m_stopRect.push_back(TextCursorStop{0.0F, 0.0F, height});
    }
    return;
  }

  const float passwordCellSize = showPasswordGlyphs ? std::round(m_fontSize * kPasswordGlyphScale) : 0.0F;
  std::size_t pos = 0;
  float maskX = 0.0F;
  while (pos < m_value.size()) {
    pos = nextCharPos(m_value, pos);
    m_stopByte.push_back(pos);
    if (showPasswordGlyphs) {
      maskX += passwordCellSize;
      m_stopX.push_back(maskX);
    }
  }
  if (multiline()) {
    // The stops are in layout coordinates, but the label draws from its leftmost line: when every line is
    // right-aligned (RTL paragraphs in an LTR UI) that line starts inside the viewport.
    // Measured first: the stops then take its layout.
    m_multilineLabelX = renderer.measureText(m_value, m_fontSize, m_label->font(), m_stopsBuiltForWidth).alignOffsetX;
    renderer.measureTextCursorStopsWrapped(
        m_value, m_fontSize, m_stopByte, m_stopsBuiltForWidth, m_stopRect, m_label->font()
    );
    if (m_stopRect.size() != m_stopByte.size()) {
      m_stopRect.assign(m_stopByte.size(), TextCursorStop{0.0F, 0.0F, m_fontSize});
    }
    m_stopX.resize(m_stopRect.size());
    for (std::size_t i = 0; i < m_stopRect.size(); ++i) {
      m_stopX[i] = m_stopRect[i].x;
    }
  } else if (!showPasswordGlyphs) {
    renderer.measureTextCursorStops(m_value, m_fontSize, m_stopByte, m_stopX, m_label->font());
    if (m_stopX.size() != m_stopByte.size()) {
      m_stopX.assign(m_stopByte.size(), 0.0F);
    }
    m_stopsInLogicalOrder = std::ranges::is_sorted(m_stopX);
    if (!m_stopsInLogicalOrder) {
      renderer.measureTextCharSpans(m_value, m_fontSize, m_stopByte, m_charSpans, m_label->font());
    }
  }
}

void Input::rebuildCursorStops(Renderer& renderer) {
  if (!m_textMetricsDirty) {
    return;
  }
  rebuildCursorStopsFull(renderer);
  m_textMetricsDirty = false;
}

void Input::recomputeContentLeadSlack(Renderer& renderer, float width, bool showClearButton) {
  m_contentLeadSlack = 0.0F;
  const bool alignRight = m_textAlign == TextAlign::End ? !Style::rtl() : Style::rtl() || valueLaidOutRtl();
  if (multiline() || (m_textAlign != TextAlign::Center && !alignRight)) {
    return;
  }

  const float textInset = m_horizontalPadding + kTextInnerInset;
  const float rightInset = showClearButton ? clearButtonTextReserveWidth() : textInset;
  const float viewportWidth = std::max(0.0F, width - textInset - rightInset);
  float textExtent = 0.0F;
  const bool showPasswordGlyphs = passwordMasked() && !m_value.empty();
  if (showPasswordGlyphs) {
    const std::size_t charCount = !m_stopByte.empty() ? m_stopByte.size() - 1 : 0;
    const float passwordCellSize = std::round(m_fontSize * kPasswordGlyphScale);
    textExtent = static_cast<float>(charCount) * passwordCellSize;
  } else if (!m_value.empty() && !m_stopX.empty()) {
    textExtent = *std::ranges::max_element(m_stopX);
  } else if (m_value.empty() && !m_placeholder.empty()) {
    textExtent = renderer.measureText(m_placeholder, m_fontSize, m_label->font()).width;
  }
  if (viewportWidth > 0.0F && textExtent > 0.0F && textExtent + 0.5F < viewportWidth) {
    m_contentLeadSlack = m_textAlign == TextAlign::Center ? std::round((viewportWidth - textExtent) * 0.5F)
                                                          : std::max(0.0F, viewportWidth - textExtent - kCursorWidth);
  }
}

std::size_t Input::visibleLabelStartByte() const {
  if (m_stopX.empty()) {
    return 0;
  }
  const float viewStart = m_scrollOffset;
  std::size_t startByte = 0;
  for (std::size_t i = 0; i < m_stopByte.size(); ++i) {
    if (m_stopX[i] <= viewStart + 0.5F) {
      startByte = m_stopByte[i];
    } else {
      break;
    }
  }
  while (insideLetter(m_value, startByte)) {
    startByte = prevCharPos(m_value, startByte);
  }
  return startByte;
}

std::size_t Input::visibleLabelEndByte(float contentWidth, std::size_t startByte) const {
  if (m_stopX.empty()) {
    return m_value.size();
  }
  const float originX = stopXForByte(startByte);
  const float endX = originX + contentWidth;
  for (std::size_t i = 1; i < m_stopByte.size(); ++i) {
    if (m_stopX[i] >= endX - 0.5F && !insideLetter(m_value, m_stopByte[i])) {
      return m_stopByte[i];
    }
  }
  return m_value.size();
}

void Input::updateLabelVisibleSlice(Renderer& renderer) {
  if (m_label == nullptr || m_value.empty() || passwordMasked()) {
    return;
  }

  const bool sliced = labelSlicingEnabled();
  std::size_t sliceStart = 0;
  std::size_t sliceEnd = m_value.size();
  if (sliced) {
    const float viewportW = textViewportWidth();
    const float pad = std::max(viewportW, m_fontSize * 4.0F);
    const float sliceContentW = std::min(kMaxLabelRasterWidth, viewportW + pad * 2.0F);
    sliceStart = visibleLabelStartByte();
    if (sliceStart > 0) {
      sliceStart = prevCharPos(m_value, sliceStart + 1);
    }
    sliceEnd = visibleLabelEndByte(sliceContentW, sliceStart);
  }
  if (sliceEnd <= sliceStart) {
    return;
  }

  std::string slice = m_value.substr(sliceStart, sliceEnd - sliceStart);
  m_labelSliceOriginX = sliced ? stopXForByte(sliceStart) : 0.0F;
  m_labelVisibleStartByte = sliceStart;
  if (slice != m_labelVisibleSlice) {
    if (m_passwordMode) {
      util::secureWipe(m_labelVisibleSlice);
    }
    m_labelVisibleSlice = slice;
    m_label->setText(m_labelVisibleSlice);
    m_label->measure(renderer);
    const float h = valueBand(m_controlHeight).second;
    m_cachedLabelY = std::round((h - m_label->height()) * 0.5F);
  }
  if (m_passwordMode) {
    util::secureWipe(slice);
  }
}

void Input::syncLabelScrollPosition() {
  if (m_label == nullptr || (passwordMasked() && !m_value.empty())) {
    return;
  }
  if (multiline()) {
    m_label->setPosition(m_multilineLabelX - m_scrollOffset, m_cachedLabelY - m_scrollOffsetY);
    // Until then the rows are those of the text before: the layout to come tells it.
    if (!m_textMetricsDirty && !m_keptRow) viewportChanged();
    return;
  }
  if (m_value.empty()) {
    m_label->setPosition(-m_scrollOffset + m_contentLeadSlack, m_cachedLabelY);
    return;
  }
  m_label->setPosition(m_labelSliceOriginX - m_scrollOffset + m_contentLeadSlack, m_cachedLabelY);
}

void Input::doLayout(Renderer& renderer) {
  const float minFromHint = m_minLayoutWidth > 0.0F ? m_minLayoutWidth : 0.0F;
  const float wBase = width() > 0.0F ? width() : (minFromHint > 0.0F ? minFromHint : kMinWidth);
  const float w = std::max(wBase, minFromHint);
  // Multiline keeps whatever height layout assigned (explicit or flex-grown)
  // instead of forcing the single-line control height.
  const float h = multiline() && height() > 0.0F ? height() : m_controlHeight;
  setSize(w, h);
  const auto [bandTop, bandHeight] = valueBand(h);
  const bool showClearButton = clearButtonVisible();

  const bool showPasswordGlyphs = passwordMasked() && !m_value.empty();
  m_label->setVisible(!showPasswordGlyphs);

  // Wrapped stops depend on the viewport width, not just the text.
  if (multiline() && m_stopsBuiltForWidth != wrapWidth()) {
    if (const auto rows = visibleRows()) {
      keepRow(rows->first, rows->y);
    }
    m_textMetricsDirty = true;
  }
  rebuildCursorStops(renderer);
  recomputeContentLeadSlack(renderer, w, showClearButton);

  if (multiline()) {
    m_pixelScale = std::max(renderer.renderScale(), 1.0F);
    const auto kept = std::exchange(m_keptRow, std::nullopt);
    if (const auto restored = std::exchange(m_restoreScroll, std::nullopt)) {
      placeScrollY(*restored);
      m_followCaret = false;
    } else if (kept) {
      m_textTop = kept->second - m_stopRect[stopIndexForByte(kept->first)].y;
    }
    clampScrollOffsetY();
    if (m_lines == Lines::NoWrap) {
      clampScrollOffset();
    }
    // Waits for a view with a height.
    if (m_revealAt && textViewportHeight() > 0.0F) {
      placeScrollY(m_stopRect[stopIndexForByte(m_cursorPos)].y - textViewportHeight() * *std::exchange(m_revealAt, {}));
      m_followCaret = false;
    }
    if (m_followCaret) {
      ensureCaretVisible();
    }
  } else if (m_inputArea != nullptr && m_inputArea->focused()) {
    ensureCursorVisible();
  } else {
    m_scrollOffset = restingScrollOffset();
  }

  if (multiline()) {
    m_label->setMaxWidth(wrapWidth());
    m_label->measure(renderer);
    m_cachedLabelY = kMultilinePadV;
  } else if (!showPasswordGlyphs) {
    if (m_value.empty() && !m_placeholder.empty()) {
      m_label->measure(renderer);
      m_cachedLabelY = std::round((bandHeight - m_label->height()) * 0.5F);
    } else if (!m_value.empty()) {
      updateLabelVisibleSlice(renderer);
    }
  }

  std::size_t charCount = 0;
  if (showPasswordGlyphs) {
    charCount = !m_stopByte.empty() ? m_stopByte.size() - 1 : 0;
  }
  float passwordGlyphSize = 0.0F;
  const float passwordCellSize = showPasswordGlyphs ? std::round(m_fontSize * kPasswordGlyphScale) : 0.0F;
  if (showPasswordGlyphs) {
    passwordGlyphSize = m_fontSize * kPasswordGlyphScale;
  }

  if (showPasswordGlyphs) {
    syncPasswordGlyphNodes(charCount);
    float gx = m_contentLeadSlack - m_scrollOffset;
    for (std::size_t i = 0; i < m_passwordGlyphs.size(); ++i) {
      auto* glyph = m_passwordGlyphs[i];
      layoutPasswordMaskGlyph(
          renderer, *glyph, passwordMaskCodepointForIndex(i), passwordGlyphSize, gx, passwordCellSize, bandHeight
      );
      glyph->setVisible(true);
      gx += passwordCellSize;
    }
  } else {
    syncPasswordGlyphNodes(0);
    syncLabelScrollPosition();
  }

  m_background->setPosition(0.0F, 0.0F);
  m_background->setFrameSize(w, h);

  if (m_textViewport != nullptr) {
    const float textInset = m_horizontalPadding + kTextInnerInset;
    const float rightInset = showClearButton ? clearButtonTextReserveWidth() : textInset;
    const float viewportW = std::max(0.0F, w - textInset - rightInset);
    m_textViewport->setPosition(textInset, bandTop);
    m_textViewport->setSize(viewportW, bandHeight);
    if (m_caption != nullptr && m_caption->visible()) {
      const float k = m_fontSize / Style::fontSizeBody;
      m_caption->setFontSize(Style::fontSizeMini * k);
      m_caption->setMaxWidth(viewportW);
      m_caption->measure(renderer);
      m_caption->setPosition(
          textInset, bandTop + kCursorPadV - Tokens::spaceP4 * k - Tokens::typeCaption.line * k
      );
    }
  }

  m_inputArea->setPosition(0.0F, 0.0F);
  m_inputArea->setFrameSize(w, h);

  if (m_clearButtonArea != nullptr && m_clearButtonGlyph != nullptr) {
    const float buttonSize = clearButtonHitWidth();
    m_clearButtonArea->setVisible(showClearButton);
    m_clearButtonArea->setPosition(std::max(0.0F, w - buttonSize), 0.0F);
    m_clearButtonArea->setFrameSize(buttonSize, h);

    const float clearGlyphSize = std::round(m_fontSize * kClearGlyphScale);
    const auto metrics = renderer.measureGlyph(m_clearButtonGlyph->codepoint(), clearGlyphSize);
    const float glyphCenterX = (metrics.left + metrics.right) * 0.5F;
    const float glyphInkCenter = (metrics.top + metrics.bottom) * 0.5F;
    m_clearButtonGlyph->setFontSize(clearGlyphSize);
    m_clearButtonGlyph->setPosition(buttonSize * 0.5F - glyphCenterX, h * 0.5F - glyphInkCenter);
  }

  updateInteractiveGeometry();
  applyVisualState();
  updateCursorVisibility();
  if (multiline()) {
    updateScrollbar();
    if (missingText()) {
      DeferredCall::callLater([this, alive = std::weak_ptr<int>(m_aliveToken)] {
        if (!alive.expired()) {
          scrolled();
        }
      });
    }
  }
}

void Input::handleKey(std::uint32_t sym, std::uint32_t utf32, std::uint32_t modifiers, bool preedit) {
  // onSubmit/onKeyEvent below can synchronously destroy this Input (e.g. closing a
  // dialog that owns it). Bail before touching members if that happens.
  const std::weak_ptr<int> alive = m_aliveToken;
  clampEditState();
  const std::pair selectionBefore{selectionStart(), selectionEnd()};

  // Apps without a keybind config (andromeda-app-kit) validate with a plain Enter.
  const bool validateMatch = g_validateKeyMatcher ? g_validateKeyMatcher(sym, modifiers)
                                                  : KeySymbol::isEnter(sym) && (modifiers & (KeyMod::Ctrl | KeyMod::Alt)) == 0;
  const bool shift = (modifiers & KeyMod::Shift) != 0;
  const bool ctrl = (modifiers & KeyMod::Ctrl) != 0;
  const bool plainPrintableText = isPlainPrintableKey(utf32, modifiers, preedit);

  // A printable key that doubles as a keybind chord (Space is bound to Validate)
  // is text while the field is focused, not an activation to hand to the panel.
  if (m_onKeyEvent && !(plainPrintableText && validateMatch)) {
    if (m_onKeyEvent(sym, modifiers)) {
      return;
    }
    if (alive.expired()) {
      return;
    }
  }
  const bool undoShortcut = ctrl && !shift && (sym == 'z' || sym == 'Z');
  const bool redoShortcut = (ctrl && (sym == 'y' || sym == 'Y')) || (ctrl && shift && (sym == 'z' || sym == 'Z'));
  const bool clearShortcut = ctrl && !shift && (sym == 'u' || sym == 'U');

  const bool alt = (modifiers & KeyMod::Alt) != 0;
  const bool lineEditCaretToEnd = g_readlineShortcuts && ctrl && !shift && (sym == 'e' || sym == 'E');
  const bool lineEditCaretBack = g_readlineShortcuts && ctrl && !shift && (sym == 'b' || sym == 'B');
  const bool lineEditCaretForward = g_readlineShortcuts && ctrl && !shift && (sym == 'f' || sym == 'F');
  const bool lineEditWordBack = g_readlineShortcuts && alt && (sym == 'b' || sym == 'B');
  const bool lineEditWordForward = g_readlineShortcuts && alt && (sym == 'f' || sym == 'F');
  const bool lineEditDeleteWordBack = g_readlineShortcuts && ctrl && (sym == 'w' || sym == 'W');
  const bool lineEditDeleteToEnd = g_readlineShortcuts && ctrl && !shift && (sym == 'k' || sym == 'K');
  const bool lineEditDeleteWordForward = g_readlineShortcuts && alt && (sym == 'd' || sym == 'D');
  const bool lineEditShortcut = lineEditCaretToEnd
      || lineEditCaretBack
      || lineEditCaretForward
      || lineEditWordBack
      || lineEditWordForward
      || lineEditDeleteWordBack
      || lineEditDeleteToEnd
      || lineEditDeleteWordForward;

  const bool verticalNav = multiline()
      && (KeySymbol::isUp(sym) || KeySymbol::isDown(sym) || KeySymbol::isPageUp(sym) || KeySymbol::isPageDown(sym));

  // Any non-vertical key breaks an Up/Down run's sticky column.
  if (!verticalNav) {
    m_goalCaretX = -1.0F;
  }

  // Ignore non-text keys that aren't handled below. Ctrl chords may still have utf32 == 0.
  if (utf32 == 0 && !preedit && !ctrl) {
    const bool navigationOrEdit = KeySymbol::isBackspace(sym)
        || KeySymbol::isDelete(sym)
        || KeySymbol::isLeft(sym)
        || KeySymbol::isRight(sym)
        || KeySymbol::isHome(sym)
        || KeySymbol::isEnd(sym)
        || KeySymbol::isInsert(sym)
        || verticalNav
        || undoShortcut
        || redoShortcut
        || clearShortcut
        || lineEditShortcut;
    if (!navigationOrEdit && !validateMatch) {
      return;
    }
  }

  bool changed = false;

  // Remove previous preedit text before processing
  changed = removePreeditText();

  const bool copyShortcut = ctrl && (KeySymbol::isInsert(sym) || sym == 'c' || sym == 'C');
  const bool cutShortcut =
      (ctrl && (sym == 'x' || sym == 'X')) || (!ctrl && shift && KeySymbol::isDelete(sym) && hasSelection());
  const bool pasteShortcut = (ctrl && (sym == 'v' || sym == 'V')) || (!ctrl && shift && KeySymbol::isInsert(sym));

  if (undoShortcut) {
    if (undoEdit()) {
      return;
    }
    if (changed) {
      updateDisplayText();
      markTextContentChanged();
      revealCursor();
      notifyTextInputStateChanged(TextInputChangeCause::Other);
      if (!preedit && m_onChange) {
        m_onChange(m_value);
      }
    }
    return;
  }
  if (redoShortcut) {
    if (redoEdit()) {
      return;
    }
    if (changed) {
      updateDisplayText();
      markTextContentChanged();
      revealCursor();
      notifyTextInputStateChanged(TextInputChangeCause::Other);
      if (!preedit && m_onChange) {
        m_onChange(m_value);
      }
    }
    return;
  }
  if (clearShortcut) {
    resetUndoCoalescing();
    if (g_readlineShortcuts) {
      if (m_cursorPos > 0) {
        pushUndoSnapshot(EditCoalesceKind::Discrete);
        eraseValue(0, m_cursorPos);
        m_cursorPos = 0;
        m_selectionAnchor = 0;
        changed = true;
      }
    } else {
      if (!m_value.empty() || hasSelection()) {
        pushUndoSnapshot(EditCoalesceKind::Discrete);
        if (m_passwordMode) {
          util::secureWipe(m_value);
        } else {
          m_value.clear();
        }
        m_cursorPos = 0;
        m_selectionAnchor = 0;
        changed = true;
      }
    }
  } else if (ctrl && (sym == 'a' || sym == 'A')) {
    resetUndoCoalescing();
    if (g_readlineShortcuts) {
      m_cursorPos = 0;
      m_selectionAnchor = 0;
    } else {
      m_selectionAnchor = 0;
      m_cursorPos = m_value.size();
    }
  } else if (lineEditCaretToEnd) {
    resetUndoCoalescing();
    m_cursorPos = m_value.size();
    m_selectionAnchor = m_cursorPos;
  } else if (lineEditCaretBack) {
    resetUndoCoalescing();
    if (hasSelection()) {
      m_cursorPos = selectionStart();
    } else {
      m_cursorPos = stepBack(m_cursorPos);
    }
    m_selectionAnchor = m_cursorPos;
  } else if (lineEditCaretForward) {
    resetUndoCoalescing();
    if (hasSelection()) {
      m_cursorPos = selectionEnd();
    } else {
      m_cursorPos = stepForward(m_cursorPos);
    }
    m_selectionAnchor = m_cursorPos;
  } else if (lineEditWordBack) {
    resetUndoCoalescing();
    m_cursorPos = wordStop(previousWordStartForByteOffset(m_cursorPos), false);
    m_selectionAnchor = m_cursorPos;
  } else if (lineEditWordForward) {
    resetUndoCoalescing();
    m_cursorPos = wordStop(nextWordEndForByteOffset(m_cursorPos), true);
    m_selectionAnchor = m_cursorPos;
  } else if (lineEditDeleteWordBack) {
    if (hasSelection()) {
      pushUndoSnapshot(EditCoalesceKind::Discrete);
      deleteSelection();
      changed = true;
    } else {
      const std::size_t end = shownBefore(m_cursorPos);
      const std::size_t prev = previousWordStartForByteOffset(end);
      if (prev != end) {
        pushUndoSnapshot(EditCoalesceKind::Discrete);
        eraseValue(prev, end - prev);
        m_cursorPos = prev;
        m_selectionAnchor = prev;
        changed = true;
      }
    }
  } else if (lineEditDeleteToEnd) {
    if (m_cursorPos < m_value.size()) {
      pushUndoSnapshot(EditCoalesceKind::Discrete);
      eraseValue(m_cursorPos);
      m_selectionAnchor = m_cursorPos;
      changed = true;
    }
  } else if (lineEditDeleteWordForward) {
    const std::size_t start = shownAfter(m_cursorPos);
    const std::size_t end = nextWordEndForByteOffset(start);
    if (end != start) {
      pushUndoSnapshot(EditCoalesceKind::Discrete);
      eraseValue(start, end - start);
      m_selectionAnchor = m_cursorPos;
      changed = true;
    }
  } else if (copyShortcut) {
    if (g_clipboard != nullptr && hasSelection() && !m_passwordMode) {
      g_clipboard->setClipboardText(selectedText());
    }
  } else if (cutShortcut) {
    if (g_clipboard != nullptr && hasSelection()) {
      pushUndoSnapshot(EditCoalesceKind::Discrete);
      if (!m_passwordMode) {
        g_clipboard->setClipboardText(selectedText());
      }
      deleteSelection();
      changed = true;
    }
  } else if (pasteShortcut) {
    if (g_clipboard != nullptr) {
      // Known already, as nearly always: part of this key. Else it follows once the copying app has sent it.
      const auto inKey = std::make_shared<bool>(true);
      std::optional<std::string> known;
      g_clipboard->whenClipboardText([this, inKey, &known, alive](std::optional<std::string> text) {
        if (*inKey) {
          known = std::move(text);
        } else if (!alive.expired() && text.has_value() && m_enabled && !isReadOnlyVisual()) {
          removePreeditText();
          (void)insertPaste(text);
          applyLateEdit();
        }
      });
      *inKey = false;
      changed = insertPaste(known) || changed;
    }
  } else if (KeySymbol::isBackspace(sym)) {
    if (hasSelection()) {
      pushUndoSnapshot(EditCoalesceKind::Discrete);
      deleteSelection();
      changed = true;
    } else if (const std::size_t end = shownBefore(m_cursorPos); end > 0) {
      // Concealed marks stay: the character shown before them goes.
      pushUndoSnapshot(EditCoalesceKind::Discrete);
      const std::size_t prev = ctrl ? previousWordStartForByteOffset(end) : prevCharPos(m_value, end);
      eraseValue(prev, end - prev);
      m_cursorPos = prev;
      m_selectionAnchor = prev;
      changed = true;
    }
  } else if (KeySymbol::isDelete(sym)) {
    if (hasSelection()) {
      pushUndoSnapshot(EditCoalesceKind::Discrete);
      deleteSelection();
      changed = true;
    } else if (const std::size_t start = shownAfter(m_cursorPos); start < m_value.size()) {
      pushUndoSnapshot(EditCoalesceKind::Discrete);
      const std::size_t next = ctrl ? nextWordEndForByteOffset(start) : nextCharPos(m_value, start);
      eraseValue(start, next - start);
      changed = true;
    }
  } else if (KeySymbol::isLeft(sym) || KeySymbol::isRight(sym)) {
    resetUndoCoalescing();
    const bool left = KeySymbol::isLeft(sym);
    // Right-to-left runs put byte order and screen order apart; arrows follow the screen.
    const bool visual = !m_stopsInLogicalOrder;
    if (!shift && hasSelection()) {
      // Collapse to the selection edge on the arrow's side
      const bool startOnLeft = !visual || stopXForByte(selectionStart()) <= stopXForByte(selectionEnd());
      m_cursorPos = left == startOnLeft ? selectionStart() : selectionEnd();
      m_selectionAnchor = m_cursorPos;
    } else {
      if (visual) {
        m_cursorPos = visuallyAdjacentByte(m_cursorPos, left, ctrl);
      } else if (ctrl) {
        m_cursorPos = wordStop(
            left ? previousWordStartForByteOffset(m_cursorPos) : nextWordStartForByteOffset(m_cursorPos), !left
        );
      } else {
        m_cursorPos = left ? stepBack(m_cursorPos) : stepForward(m_cursorPos);
      }
      if (!shift) {
        m_selectionAnchor = m_cursorPos;
      }
    }
  } else if (verticalNav) {
    resetUndoCoalescing();
    const bool up = KeySymbol::isUp(sym) || KeySymbol::isPageUp(sym);
    int lineDelta = up ? -1 : 1;
    if (KeySymbol::isPageUp(sym) || KeySymbol::isPageDown(sym)) {
      const int pageLines = std::max(1, static_cast<int>(std::floor(textViewportHeight() / currentLineHeight())));
      lineDelta *= pageLines;
    }
    if (!shift && hasSelection()) {
      m_cursorPos = up ? selectionStart() : selectionEnd();
      m_selectionAnchor = m_cursorPos;
      m_goalCaretX = -1.0F;
    } else {
      m_cursorPos = byteForVerticalMove(m_cursorPos, lineDelta);
      if (!shift) {
        m_selectionAnchor = m_cursorPos;
      }
    }
  } else if (multiline() && KeySymbol::isEnter(sym) && !preedit) {
    if (ctrl || (m_submitOnEnter && !shift)) {
      if (m_onSubmit) {
        m_onSubmit(m_value);
        if (alive.expired()) {
          return;
        }
      }
    } else {
      pushUndoSnapshot(hasSelection() ? EditCoalesceKind::Discrete : EditCoalesceKind::Typing);
      if (hasSelection()) {
        deleteSelection();
      }
      insertValue(m_cursorPos, "\n");
      ++m_cursorPos;
      m_selectionAnchor = m_cursorPos;
      changed = true;
      noteTypingEditEnd();
    }
  } else if (KeySymbol::isHome(sym)) {
    resetUndoCoalescing();
    m_cursorPos = multiline() && !ctrl ? lineStartForByte(m_cursorPos) : 0;
    if (!shift) {
      m_selectionAnchor = m_cursorPos;
    }
  } else if (KeySymbol::isEnd(sym)) {
    resetUndoCoalescing();
    m_cursorPos = multiline() && !ctrl ? lineEndForByte(m_cursorPos) : m_value.size();
    if (!shift) {
      m_selectionAnchor = m_cursorPos;
    }
  } else if (validateMatch && !plainPrintableText) {
    if (m_onSubmit) {
      m_onSubmit(m_value);
      if (alive.expired()) {
        return;
      }
    }
  } else if (plainPrintableText || (preedit && utf32 >= 0x20U && utf32 != 0x7FU)) {
    if (!preedit) {
      pushUndoSnapshot(hasSelection() ? EditCoalesceKind::Discrete : EditCoalesceKind::Typing);
    }
    if (hasSelection()) {
      deleteSelection();
    }
    const auto bytes = StringUtils::utf32ToUtf8(utf32);
    insertValue(m_cursorPos, bytes);
    if (preedit) {
      m_preeditStart = m_cursorPos;
      m_preeditLen = bytes.size();
    }
    m_cursorPos += bytes.size();
    m_selectionAnchor = m_cursorPos;
    changed = true;
    if (!preedit) {
      noteTypingEditEnd();
    }
  }

  updateDisplayText();
  if (std::pair{selectionStart(), selectionEnd()} != selectionBefore) {
    publishPrimary();
  }
  if (changed) {
    markTextContentChanged();
    revealCursor();
    notifyTextInputStateChanged(TextInputChangeCause::Other);
    if (!preedit && m_onChange) {
      m_onChange(m_value);
    }
  } else {
    requestCaretUpdate();
    revealCursor();
    notifyTextInputStateChanged(TextInputChangeCause::Other);
  }
}

void Input::notifyTextInputStateChanged(TextInputChangeCause cause) {
  if (m_textInputService == nullptr) {
    return;
  }
  m_textInputService->notifyClientStateChanged(this, cause);
}

void Input::resetPreedit() noexcept {
  m_preeditStart = 0;
  m_preeditLen = 0;
  m_preeditSelection.clear();
  m_preeditBackward = false;
}

bool Input::removePreeditText() {
  if (m_preeditLen == 0) {
    resetPreedit();
    return false;
  }

  if (m_preeditStart > m_value.size()) {
    resetPreedit();
    clampEditState();
    return false;
  }

  m_preeditStart = clampToUtf8End(m_value, m_preeditStart);
  const std::size_t len = std::min(m_preeditLen, m_value.size() - m_preeditStart);
  if (len == 0) {
    resetPreedit();
    clampEditState();
    return false;
  }

  replaceValue(m_preeditStart, len, m_preeditSelection);
  m_cursorPos = m_preeditStart + (m_preeditBackward ? 0 : m_preeditSelection.size());
  m_selectionAnchor = m_preeditStart + (m_preeditBackward ? m_preeditSelection.size() : 0);
  resetPreedit();
  return true;
}

bool Input::deleteSurroundingText(std::uint32_t beforeLength, std::uint32_t afterLength) {
  clampEditState();

  const bool hadSelection = hasSelection();
  const std::size_t baseStart = selectionStart();
  const std::size_t baseEnd = selectionEnd();
  const std::size_t selectionLength = baseEnd - baseStart;
  const std::size_t rawStart = beforeLength > baseStart ? 0 : baseStart - beforeLength;
  const std::size_t start = clampToUtf8Start(m_value, rawStart);
  const std::size_t beforeEnd = clampToUtf8Start(m_value, baseStart);
  const std::size_t afterStart = clampToUtf8End(m_value, baseEnd);
  const std::size_t rawEnd = std::min(m_value.size(), baseEnd + static_cast<std::size_t>(afterLength));
  const std::size_t end = clampToUtf8End(m_value, rawEnd);
  if (start >= beforeEnd && afterStart >= end) {
    return false;
  }
  if (afterStart < end) {
    eraseValue(afterStart, end - afterStart);
  }
  if (start < beforeEnd) {
    eraseValue(start, beforeEnd - start);
  }
  m_cursorPos = start;
  m_selectionAnchor = hadSelection ? m_cursorPos + selectionLength : start;
  m_selectionAnchor = std::min(m_selectionAnchor, m_value.size());
  return true;
}

void Input::applyVisualState() {
  const bool focused = m_inputArea != nullptr && m_inputArea->focused();
  const bool clearButtonHovered = m_clearButtonArea != nullptr && m_clearButtonArea->hovered();
  const bool inputHovered = (m_inputArea != nullptr && m_inputArea->hovered()) || clearButtonHovered;
  const bool readOnly = isReadOnlyVisual();
  const bool captioned = m_caption != nullptr && m_caption->visible();
  const float chromeScale = captioned
      ? std::max(0.1F, m_controlHeight / Tokens::componentFieldCaptionedHeight)
      : chromeScaleForControlHeight(m_controlHeight);

  if (m_frameVisible) {
    m_background->setVisible(true);
    const Color fill = focused && !m_capsule ? resolved(this, ColorRole::SolidRegular, m_surfaceOpacity)
                                             : resolved(this, m_surfaceRole, m_surfaceOpacity);
    const Color border = m_invalid
        ? resolved(this, ColorRole::Danger)
        : (focused ? resolveColorSpec(focusRingColorSpec(), this)
                   : (inputHovered ? resolved(this, ColorRole::Fill3) : resolved(this, ColorRole::Stroke)));

    float resolvedBorderWidth = 0.0F;
    if (m_capsule) {
      resolvedBorderWidth = m_invalid ? Style::borderWidth : 0.0F;
    } else if (focused) {
      resolvedBorderWidth = Style::focusRingWidth;
    } else if (Style::inputBordersEnabled()) {
      resolvedBorderWidth = Style::borderWidth;
    }

    m_background->setStyle(
        RoundedRectStyle{
            .fill = fill,
            .border = border,
            .fillMode = FillMode::Solid,
            .radius = m_capsule ? m_controlHeight * 0.5F : Style::scaledRadius(m_frameRadius, chromeScale),
            .softness = 1.0F,
            .borderWidth = resolvedBorderWidth,
        }
    );
  } else if (m_background != nullptr) {
    m_background->setVisible(false);
  }

  if (m_embeddedOnSolidPrimary && !m_frameVisible) {
    auto selectionStyleEmb = m_selectionRect->style();
    selectionStyleEmb.fill = resolved(this, ColorRole::SolidRegular, 0.4F);
    selectionStyleEmb.fillMode = FillMode::Solid;
    selectionStyleEmb.radius = 2.0F;
    m_selectionRect->setStyle(selectionStyleEmb);
    for (auto* rect : m_selectionLineRects) {
      rect->setStyle(selectionStyleEmb);
    }

    auto cursorStyleEmb = m_cursor->style();
    cursorStyleEmb.fill = resolved(this, ColorRole::SolidRegular);
    cursorStyleEmb.fillMode = FillMode::Solid;
    cursorStyleEmb.radius = 1.0F;
    m_cursor->setStyle(cursorStyleEmb);

    const bool showingPlaceholder = m_value.empty() && !m_placeholder.empty();
    if (m_invalid) {
      m_label->setColor(colorSpecFromRole(ColorRole::DangerText));
    } else if (showingPlaceholder) {
      m_label->setColor(colorSpecFromRole(ColorRole::OnAccent, kPrimaryPlaceholderAlpha));
    } else if (readOnly) {
      m_label->setColor(colorSpecFromRole(ColorRole::OnAccent, 0.65F));
    } else {
      m_label->setColor(colorSpecFromRole(ColorRole::OnAccent));
    }
    const Color passwordGlyphEmb = m_invalid
        ? resolved(this, ColorRole::Danger)
        : (showingPlaceholder ? resolved(this, ColorRole::OnAccent, kPrimaryPlaceholderAlpha)
                              : (readOnly ? resolved(this, ColorRole::OnAccent, 0.65F) : resolved(this, ColorRole::OnAccent)));
    for (auto* glyph : m_passwordGlyphs) {
      glyph->setColor(passwordGlyphEmb);
    }
    if (m_clearButtonGlyph != nullptr) {
      m_clearButtonGlyph->setColor(resolved(this, ColorRole::OnAccent, clearButtonHovered ? 1.0F : 0.72F));
    }
    return;
  }

  auto selectionStyle = m_selectionRect->style();
  selectionStyle.fill = m_selectionColor ? resolveColorSpec(*m_selectionColor, this) : resolved(this, ColorRole::Accent);
  selectionStyle.fillMode = FillMode::Solid;
  selectionStyle.radius = 2.0F;
  m_selectionRect->setStyle(selectionStyle);
  m_selectionRect->setOpacity(selectionOpacity());
  for (auto* rect : m_selectionLineRects) {
    rect->setStyle(selectionStyle);
    rect->setOpacity(selectionOpacity());
  }

  auto cursorStyle = m_cursor->style();
  cursorStyle.fill = resolved(this, ColorRole::Accent);
  cursorStyle.fillMode = FillMode::Solid;
  cursorStyle.radius = 1.0F;
  m_cursor->setStyle(cursorStyle);

  const bool showingPlaceholder = m_value.empty() && !m_placeholder.empty();
  ColorSpec textColor = m_invalid
      ? colorSpecFromRole(ColorRole::DangerText)
      : (showingPlaceholder
             ? colorSpecFromRole(ColorRole::Label2, kPlaceholderAlpha)
             : (readOnly ? colorSpecFromRole(ColorRole::Label2) : colorSpecFromRole(ColorRole::Label1)));
  if (!m_invalid && showingPlaceholder && m_placeholderOverride) {
    textColor = fixedColorSpec(*m_placeholderOverride);
  } else if (!m_invalid && !showingPlaceholder && !readOnly && m_textOverride) {
    textColor = fixedColorSpec(*m_textOverride);
  }
  m_label->setColor(textColor);
  const Color passwordGlyphColor = resolveColorSpec(textColor, this);
  for (auto* glyph : m_passwordGlyphs) {
    glyph->setColor(passwordGlyphColor);
  }
  if (m_clearButtonGlyph != nullptr) {
    m_clearButtonGlyph->setColor(resolved(this, clearButtonHovered ? ColorRole::Label1 : ColorRole::Label2));
  }
}

std::optional<TextCursorStop> Input::visibleStop(std::size_t byte) const {
  if (!multilineStopsValid() || byte > m_value.size()) return std::nullopt;
  auto stop = m_stopRect[stopIndexForByte(byte)];
  stop.x += m_horizontalPadding + kTextInnerInset - m_scrollOffset;
  stop.y += m_cachedLabelY - m_scrollOffsetY;
  if (stop.y + stop.height <= 0 || stop.y >= height()) return std::nullopt;
  return stop;
}

void Input::refreshDecorations() {
  if (!multiline() || m_passwordMode || (m_value.empty() && !m_placeholder.empty())) return;
  Decoration look = decorate(m_value);
  if (composing()) {
    look.markup.clear();
  }
  if (look.spans != m_label->font().spans) {
    m_blanks.clear();
    if (look.spans) {
      for (const TextSpan& span : *look.spans) {
        if (span.conceal >= 0.0F && span.last > span.first) {
          m_blanks.push_back(Blank{span.first, span.last, span.caretAfter});
        }
      }
    }
    m_label->setSpans(std::move(look.spans));
    markTextContentChanged();
  }
  m_label->setUseMarkup(!look.markup.empty());
  m_label->setText(look.markup.empty() ? m_value : look.markup);
}

bool Input::hiddenStop(std::size_t byte) const {
  // Concealed ranges do not overlap, so only those around `byte` can hide it.
  auto it = std::ranges::upper_bound(m_blanks, byte, {}, &Blank::first);
  for (int i = 0; i < 2 && it != m_blanks.begin(); ++i) {
    const Blank& blank = *--it;
    if ((byte > blank.first && byte < blank.last) || byte == (blank.caretAfter ? blank.first : blank.last)) {
      return true;
    }
  }
  return false;
}

std::size_t Input::stepBack(std::size_t byte) const {
  std::size_t at = prevCharPos(m_value, byte);
  while (at > 0 && hiddenStop(at)) {
    at = prevCharPos(m_value, at);
  }
  return hiddenStop(at) ? byte : at;
}

std::size_t Input::stepForward(std::size_t byte) const {
  std::size_t at = nextCharPos(m_value, byte);
  while (at < m_value.size() && hiddenStop(at)) {
    at = nextCharPos(m_value, at);
  }
  return hiddenStop(at) ? byte : at;
}

std::size_t Input::caretStopAt(std::size_t byte) const {
  byte = std::min(byte, m_value.size());
  if (!hiddenStop(byte)) {
    return byte;
  }
  const std::size_t forward = stepForward(byte);
  const std::size_t back = stepBack(byte);
  // A range's own stop comes first: the start of a prefix goes on to its words, the end of a mark back to them.
  for (const Blank& blank : m_blanks) {
    if (byte >= blank.first && byte <= blank.last) {
      const std::size_t stop = blank.caretAfter ? blank.last : blank.first;
      if (!hiddenStop(stop)) {
        return stop;
      }
    }
  }
  return forward != byte ? forward : back;
}

std::size_t Input::wordStop(std::size_t byte, bool forward) const {
  if (!hiddenStop(byte)) {
    return byte;
  }
  return forward ? stepForward(byte) : stepBack(byte);
}

std::size_t Input::shownBefore(std::size_t byte) const {
  for (auto it = std::ranges::lower_bound(m_blanks, byte, {}, &Blank::first); it != m_blanks.begin();) {
    --it;
    if (it->last < byte) {
      break;
    }
    byte = it->first;
  }
  return byte;
}

std::size_t Input::shownAfter(std::size_t byte) const {
  auto it = std::ranges::upper_bound(m_blanks, byte, {}, &Blank::first);
  if (it != m_blanks.begin() && std::prev(it)->last > byte) {
    --it;
  }
  for (; it != m_blanks.end() && it->first <= byte; ++it) {
    byte = std::max(byte, it->last);
  }
  return byte;
}

std::vector<Input::Underlay> Input::rangeRects(std::size_t first, std::size_t last) const {
  std::vector<Underlay> out;
  if (!multilineStopsValid() || m_textMetricsDirty || first >= last || last > m_value.size()) {
    return out;
  }
  for (const RowSpan& row : rowSpans(first, last, 0.0F)) {
    out.push_back(Underlay{
        .x = row.x0 + m_horizontalPadding + kTextInnerInset - m_scrollOffset,
        .y = row.y + m_cachedLabelY - m_scrollOffsetY,
        .width = row.x1 - row.x0,
        .height = row.height,
    });
  }
  return out;
}

void Input::updateDisplayText() {
  if (m_passwordMode) {
    util::secureWipe(m_labelVisibleSlice);
  }
  if (m_value.empty() && !m_placeholder.empty()) {
    m_labelVisibleSlice.clear();
    m_blanks.clear();
    m_label->setSpans(nullptr);
    m_label->setText(m_placeholder);
  } else if (passwordMasked()) {
    m_labelVisibleSlice.clear();
    m_label->setText(std::string{});
  } else {
    m_labelVisibleSlice.clear();
    if (multiline()) refreshDecorations();
    else m_label->setText(m_value);
  }
  syncAccessibleText();
}

void Input::requestCaretUpdate() {
  if (multiline()) {
    ensureCaretVisible();
    updateScrollbar();
  }
  updateInteractiveGeometry();
  updateCursorVisibility();
  markPaintDirty();
  syncAccessibleText();
}

void Input::syncAccessibleText() {
  const auto isLead = [](char c) { return (static_cast<unsigned char>(c) & 0xC0U) != 0x80U; };
  const auto caret = std::min(m_cursorPos, m_value.size());
  const auto before = std::count_if(m_value.begin(), m_value.begin() + static_cast<std::ptrdiff_t>(caret), isLead);
  auto& accessible = accessibleState();
  if (passwordMasked()) {
    std::string bullets;
    for (auto n = std::count_if(m_value.begin(), m_value.end(), isLead); n > 0; --n) {
      bullets += "\u2022";
    }
    accessible.text = std::move(bullets);
  } else {
    // A revealed password still reaches the screen reader (the user chose to show it); the old copy is wiped.
    if (m_passwordMode) {
      if (accessible.text) {
        util::secureWipe(*accessible.text);
      }
    }
    accessible.text = m_value;
  }
  accessible.caretOffset = static_cast<std::int32_t>(before);
}

bool Input::isReadOnlyVisual() const noexcept {
  return m_inputArea != nullptr && (!m_inputArea->focusable() || !m_inputArea->enabled());
}

void Input::clearFromButton() {
  if (m_value.empty()) {
    return;
  }
  removePreeditText(); // the undo snapshot holds committed text only
  pushUndoSnapshot(EditCoalesceKind::Discrete);
  util::secureWipe(m_value);
  m_cursorPos = 0;
  m_selectionAnchor = 0;
  resetPreedit();
  m_scrollOffset = 0.0F;
  placeScrollY(0.0F);
  m_goalCaretX = -1.0F;
  updateDisplayText();
  if (m_clearButtonArea != nullptr) {
    m_clearButtonArea->setVisible(false);
  }
  updateInteractiveGeometry();
  revealCursor();
  applyVisualState();
  markTextContentChanged();
  markPaintDirty();
  notifyTextInputStateChanged(TextInputChangeCause::Other);
  if (m_onChange) {
    m_onChange(m_value);
  }
}

void Input::updateInteractiveGeometry() {
  if (m_cursor == nullptr || m_selectionRect == nullptr) {
    return;
  }

  if (multiline()) {
    // The callers own the scroll; this only places the nodes for the current offset.
    syncLabelScrollPosition();

    TextCursorStop stop{0.0F, 0.0F, currentLineHeight()};
    if (multilineStopsValid()) {
      stop = m_stopRect[stopIndexForByte(m_dropCaret.value_or(m_cursorPos))];
    }
    const float caret = stop.caret > 0.0F ? stop.caret : stop.height;
    m_cursor->setPosition(
        stop.x - m_scrollOffset, stop.y + std::round((stop.height - caret) * 0.5F) + kMultilinePadV - m_scrollOffsetY
    );
    m_cursor->setFrameSize(kCursorWidth, std::max(1.0F, caret));

    m_selectionRect->setVisible(false);
    updateMultilineSelection();
    return;
  }

  const float previousScrollOffset = m_scrollOffset;
  const bool shouldRevealCursor =
      m_inputArea != nullptr && (m_inputArea->focused() || m_inputArea->pressed() || hasSelection());
  if (shouldRevealCursor) {
    ensureCursorVisible();
  } else {
    m_scrollOffset = restingScrollOffset();
  }
  if (std::abs(m_scrollOffset - previousScrollOffset) > 0.001F) {
    if (!labelSlicingEnabled()) {
      syncLabelScrollPosition();
      markPaintDirty();
    } else {
      std::size_t sliceStart = visibleLabelStartByte();
      if (sliceStart > 0) {
        sliceStart = prevCharPos(m_value, sliceStart + 1);
      }
      if (!m_value.empty() && sliceStart != m_labelVisibleStartByte) {
        markLayoutDirty();
      } else {
        syncLabelScrollPosition();
        markPaintDirty();
      }
    }
  }

  const float controlHeight = valueBand(height() > 0.0F ? height() : m_controlHeight).second;
  const float maxCursorHeight = std::max(0.0F, controlHeight - kCursorPadV * 2.0F);
  const float cursorHeight =
      std::clamp(controlHeight * kCursorHeightRatio, std::min(kCursorMinHeight, maxCursorHeight), maxCursorHeight);
  const float cursorY = std::round((controlHeight - cursorHeight) * 0.5F);
  const float cursorX = stopXForByte(m_dropCaret.value_or(m_cursorPos)) - m_scrollOffset + m_contentLeadSlack;
  m_cursor->setPosition(cursorX, cursorY);
  m_cursor->setFrameSize(kCursorWidth, cursorHeight);

  if (hasSelection() && !m_charSpans.empty() && m_charSpans.size() + 1 == m_stopByte.size()) {
    // In bidi text a logical selection can cover several separate pieces on screen.
    std::vector<TextCharSpan> pieces;
    for (std::size_t i = 0; i < m_charSpans.size(); ++i) {
      if (m_stopByte[i] >= selectionStart() && m_stopByte[i] < selectionEnd()) {
        pieces.push_back(m_charSpans[i]);
      }
    }
    std::ranges::sort(pieces, {}, &TextCharSpan::left);
    std::vector<TextCharSpan> merged;
    for (const TextCharSpan& piece : pieces) {
      if (!merged.empty() && piece.left <= merged.back().right + 0.5F) {
        merged.back().right = std::max(merged.back().right, piece.right);
      } else {
        merged.push_back(piece);
      }
    }
    m_selectionRect->setVisible(false);
    syncSelectionLineRects(merged.size());
    for (std::size_t i = 0; i < merged.size(); ++i) {
      RectNode* rect = m_selectionLineRects[i];
      rect->setPosition(merged[i].left - m_scrollOffset + m_contentLeadSlack, cursorY);
      rect->setFrameSize(std::max(1.0F, merged[i].right - merged[i].left), cursorHeight);
      rect->setVisible(true);
    }
  } else if (hasSelection()) {
    syncSelectionLineRects(0);
    const float selX0 = stopXForByte(selectionStart()) - m_scrollOffset + m_contentLeadSlack;
    const float selX1 = stopXForByte(selectionEnd()) - m_scrollOffset + m_contentLeadSlack;
    m_selectionRect->setPosition(std::min(selX0, selX1), cursorY);
    m_selectionRect->setFrameSize(std::abs(selX1 - selX0), cursorHeight);
    m_selectionRect->setVisible(true);
  } else {
    syncSelectionLineRects(0);
    m_selectionRect->setVisible(false);
  }
}

void Input::ensureCursorVisible() {
  if (m_value.empty() || m_stopX.empty()) {
    m_scrollOffset = 0.0F;
    return;
  }

  const float viewportWidth = textViewportWidth();
  if (viewportWidth <= 0.0F) {
    m_scrollOffset = 0.0F;
    return;
  }

  const float cursorContentX = stopXForByte(m_cursorPos);
  const float revealPad = std::max(kCursorRevealPadding, kTextInnerInset);
  const float slack = m_contentLeadSlack;
  const float cursorVx = cursorContentX - m_scrollOffset + slack;
  const float leftEdge = revealPad;
  const float rightEdge = viewportWidth - revealPad - kCursorWidth;

  if (cursorVx < leftEdge) {
    m_scrollOffset = cursorContentX + slack - leftEdge;
  } else if (cursorVx > rightEdge) {
    m_scrollOffset = cursorContentX + slack - rightEdge;
  }

  clampScrollOffset();
}

void Input::clampScrollOffset() {
  float maxOffset = 0.0F;
  if (!m_value.empty() && !m_stopX.empty()) {
    const float textExtent = *std::ranges::max_element(m_stopX);
    maxOffset = std::max(0.0F, textExtent - textViewportWidth() + kCursorWidth + kCursorRevealPadding);
  }
  if (m_lines == Lines::NoWrap) {
    const float asked = m_scrollOffset;
    showScrollOffsets();
    if (asked != m_scrollOffset) {
      m_scrollX.place(asked);
    }
    m_scrollX.setRange(0.0F, maxOffset);
    m_scrollX.setViewport(textViewportWidth());
    m_scrollX.fit();
    showScrollOffsets();
    return;
  }
  m_scrollOffset = std::clamp(m_scrollOffset, 0.0F, maxOffset);
}

bool Input::multilineStopsValid() const noexcept {
  return !m_stopRect.empty() && m_stopRect.size() == m_stopByte.size();
}

std::size_t Input::stopIndexForByte(std::size_t bytePos) const {
  if (m_stopByte.empty()) {
    return 0;
  }
  const auto it = std::ranges::lower_bound(m_stopByte, bytePos);
  if (it == m_stopByte.end()) {
    return m_stopByte.size() - 1;
  }
  return static_cast<std::size_t>(it - m_stopByte.begin());
}

float Input::contentTextHeight() const noexcept {
  if (m_stopRect.empty()) {
    return 0.0F;
  }
  return m_stopRect.back().y + m_stopRect.back().height;
}

float Input::textViewportHeight() const noexcept {
  const float h = height() > 0.0F ? height() : m_controlHeight;
  return std::max(0.0F, h - kMultilinePadV * 2.0F);
}

float Input::currentLineHeight() const noexcept {
  // Rows of a spanned text differ (a picture's is many text rows): scrolling steps by the text's own.
  if (m_label != nullptr && m_label->font().spans) {
    return std::max(1.0F, m_fontSize * 1.6F);
  }
  if (multilineStopsValid()) {
    return std::max(1.0F, m_stopRect[stopIndexForByte(m_cursorPos)].height);
  }
  return std::max(1.0F, m_fontSize * 1.4F);
}

void Input::setBottomRightClearance(float right,float bottom) {
  right=std::max(0.0F,right);
  bottom=std::max(0.0F,bottom);
  if (right==m_coveredRight && bottom==m_coveredBottom) return;
  m_coveredRight=right;
  m_coveredBottom=bottom;
  if (!multilineStopsValid() || m_textMetricsDirty || m_restoreScroll || m_keptRow) return;
  const float before=m_scrollOffsetY;
  if (visibleStop(m_cursorPos)) ensureCursorVisibleY();
  else clampScrollOffsetY();
  if (m_scrollOffsetY!=before) {
    updateInteractiveGeometry();
    markPaintDirty();
  }
}

void Input::ensureCaretVisible() {
  if (m_textMetricsDirty || !multilineStopsValid()) {
    m_followCaret = true;
    return;
  }
  ensureCursorVisibleY();
  if (m_lines == Lines::NoWrap) {
    ensureCursorVisible();
  }
}

void Input::ensureCursorVisibleY() {
  const TextCursorStop& stop = m_stopRect[stopIndexForByte(m_cursorPos)];
  float viewH = textViewportHeight();
  if (m_coveredRight>0 && stop.x+m_horizontalPadding+kTextInnerInset+kCursorWidth-m_scrollOffset>=width()-m_coveredRight &&
      viewH>=m_coveredBottom+stop.height) viewH-=m_coveredBottom;
  if (viewH <= 0.0F) {
    placeScrollY(0.0F);
  } else if (stop.y < m_scrollOffsetY) {
    placeScrollY(stop.y);
  } else if (stop.y + stop.height > m_scrollOffsetY + viewH) {
    // The offset is drawn in whole device pixels: round up, so that the row's last pixel shows.
    placeScrollY(std::ceil((stop.y + stop.height - viewH) * m_pixelScale) / m_pixelScale);
  } else {
    clampScrollOffsetY();
  }
}

void Input::placeScrollY(float y) {
  m_scrollY.place(m_textTop + y);
  clampScrollOffsetY();
}

void Input::clampScrollOffsetY() {
  const float maxOffset = std::max(0.0F, contentTextHeight() + m_coveredBottom - textViewportHeight());
  m_scrollY.setRange(m_textTop, m_textTop + maxOffset);
  m_scrollY.setViewport(textViewportHeight());
  m_scrollY.fit();
  showScrollOffsets();
}

void Input::showScrollOffsets() {
  const auto snapped = [this](float px) { return std::round(px * m_pixelScale) / m_pixelScale; };
  m_scrollOffsetY = snapped(m_scrollY.position() - m_textTop);
  if (m_lines == Lines::NoWrap) {
    m_scrollOffset = snapped(m_scrollX.position());
  }
}

void Input::scrollShown() {
  m_followCaret = false;
  showScrollOffsets();
  updateInteractiveGeometry();
  updateScrollbar();
  markPaintDirty();
  scrolled();
}

std::optional<Input::VisibleRows> Input::visibleRows() const {
  if (m_textMetricsDirty || m_keptRow || !multilineStopsValid()) {
    return std::nullopt;
  }
  const auto top = std::ranges::partition_point(m_stopRect, [this](const TextCursorStop& stop) {
    return stop.y + stop.height <= m_scrollOffsetY;
  });
  const auto end = std::partition_point(top, m_stopRect.end(), [this](const TextCursorStop& stop) {
    return stop.y < m_scrollOffsetY + textViewportHeight();
  });
  if (top == m_stopRect.end()) {
    return std::nullopt;
  }
  const auto byteAt = [this](auto stop) {
    return m_stopByte[std::min(static_cast<std::size_t>(stop - m_stopRect.begin()), m_stopByte.size() - 1)];
  };
  return VisibleRows{.first = byteAt(top), .last = byteAt(end), .y = m_textTop + top->y};
}

void Input::keepRow(std::size_t byte, float y) {
  m_keptRow = std::pair{byte, y};
  markLayoutDirty();
}

float Input::stopScroll() {
  m_followCaret = false;
  m_scrollY.stop();
  return m_scrollY.offset();
}

Input::ScrollExtent Input::scrollExtent() const {
  return {
      .viewport = textViewportHeight(),
      .content = contentTextHeight() + m_coveredBottom,
      .offset = m_scrollY.offset() - m_textTop,
  };
}

void Input::scrollTo(float offset) { m_scrollY.jump(m_textTop + offset); }

void Input::setScrollMarks(std::vector<float> marks, std::optional<float> current) {
  if (m_scrollbar == nullptr) {
    return;
  }
  m_scrollbar->setMarks(std::move(marks));
  m_scrollbar->setCurrentMark(current, colorSpecFromRole(ColorRole::TermFindRing));
}

void Input::updateScrollbar() {
  if (m_scrollbar == nullptr || m_textMetricsDirty) {
    return;
  }
  const float x = Style::rtl() ? Style::spaceXs : width() - m_scrollbar->restThickness() - Style::spaceXs;
  m_scrollbar->setPosition(x, kMultilinePadV);
  const ScrollExtent extent = scrollExtent();
  m_scrollbar->update(extent.viewport, extent.content, extent.offset);
}

void Input::clampEditState() {
  m_cursorPos = clampToUtf8End(m_value, m_cursorPos);
  m_selectionAnchor = clampToUtf8End(m_value, m_selectionAnchor);

  if (m_preeditLen == 0) {
    resetPreedit();
    return;
  }

  if (m_preeditStart > m_value.size()) {
    resetPreedit();
    return;
  }

  m_preeditStart = clampToUtf8End(m_value, m_preeditStart);
  m_preeditLen = std::min(m_preeditLen, m_value.size() - m_preeditStart);
  if (m_preeditLen == 0) {
    resetPreedit();
  }
}

LayoutSize Input::doMeasure(Renderer& renderer, const LayoutConstraints& constraints) {
  const float minFromHint = m_minLayoutWidth > 0.0F ? m_minLayoutWidth : 0.0F;
  float assignW = width() > 0.0F ? width() : (minFromHint > 0.0F ? minFromHint : kMinWidth);
  if (constraints.hasExactWidth()) {
    assignW = std::max(constraints.maxWidth, minFromHint);
  }
  float assignH = multiline() && height() > 0.0F ? height() : m_controlHeight;
  if (multiline() && constraints.hasExactHeight()) {
    assignH = constraints.maxHeight;
  }
  setSize(assignW, assignH);
  if (m_textMetricsDirty || m_stopByte.empty()) {
    rebuildCursorStops(renderer);
  }
  const float w = std::max(width(), minFromHint);
  return constraints.constrain(LayoutSize{.width = w, .height = assignH});
}

void Input::updateCursorVisibility() {
  const bool focused = m_inputArea != nullptr && m_inputArea->focused();
  m_cursor->setVisible(m_dropCaret || (focused && m_caretShown && m_windowActive));
  // The blink changes opacity only: a visibility change would lay out the whole window on every blink.
  m_cursor->setOpacity(m_dropCaret || m_cursorBlinkVisible ? 1.0F : 0.0F);
}

void Input::showDropCaret(std::optional<std::size_t> byte) {
  if (byte) byte = std::min(*byte, m_value.size());
  if (byte == m_dropCaret) return;
  m_dropCaret = byte;
  updateCursorVisibility();
  updateInteractiveGeometry();
  markPaintDirty();
}

TextInputEdit Input::composition() const {
  const auto start = std::min(m_preeditStart, m_value.size());
  return TextInputEdit{
      .preeditText = m_value.substr(start, m_preeditLen),
      .preeditCursorBegin = byteOffsetToProtocolInt(m_cursorPos - std::min(start, m_cursorPos)),
      .preeditCursorEnd = byteOffsetToProtocolInt(m_selectionAnchor - std::min(start, m_selectionAnchor)),
      .hasPreedit = true,
  };
}

void Input::revealCursor() {
  m_followCaret = true;
  restartCursorBlink();
}

void Input::restartCursorBlink() {
  m_cursorBlinkVisible = true;
  m_cursorBlinkSince = std::chrono::steady_clock::now();
  updateCursorVisibility();
  markPaintDirty();
  if (m_caretShown && m_windowActive && m_inputArea != nullptr && m_inputArea->focused()) {
    m_cursorBlinkTimer.start(kCursorBlinkResumeDelay, [this] { startCursorBlink(); });
  } else {
    m_cursorBlinkTimer.stop();
  }
}

void Input::setCaretShown(bool shown) {
  if (shown == m_caretShown) {
    return;
  }
  m_caretShown = shown;
  if (shown) {
    restartCursorBlink();
    return;
  }
  stopCursorBlink();
  updateCursorVisibility();
  markPaintDirty();
}

void Input::startCursorBlink() {
  if (!m_caretShown || !m_windowActive) {
    return;
  }
  m_cursorBlinkTimer.startRepeating(std::chrono::milliseconds(static_cast<int>(Tokens::motionCaretBlinkMs)), [this] {
    if (m_inputArea == nullptr || !m_inputArea->focused()) {
      stopCursorBlink();
      return;
    }
    m_cursorBlinkVisible = !m_cursorBlinkVisible;
    updateCursorVisibility();
    markPaintDirty();
    // Each blink wakes the panel out of self refresh, so a field left alone keeps a steady caret, as the terminal does.
    // The next key, click or focus blinks it again.
    const auto timeout = std::chrono::milliseconds(static_cast<int>(Tokens::componentTerminalCursorBlinkTimeoutMs));
    if (m_cursorBlinkVisible && std::chrono::steady_clock::now() - m_cursorBlinkSince >= timeout) {
      m_cursorBlinkTimer.stop();
    }
  });
}

void Input::stopCursorBlink() {
  m_cursorBlinkTimer.stop();
  m_cursorBlinkVisible = false;
}

void Input::selectWordAtByteOffset(std::size_t offset) {
  const std::size_t start = wordStartForByteOffset(offset);
  const std::size_t end = wordEndForByteOffset(offset);
  m_selectionAnchor = start;
  m_cursorPos = end;
}

void Input::selectLineAtByteOffset(std::size_t offset) {
  if (m_passwordMode || !multiline()) {
    m_selectionAnchor = 0;
    m_cursorPos = m_value.size();
    return;
  }

  std::size_t start = 0;
  std::size_t end = m_value.size();
  if (multilineStopsValid()) {
    start = lineStartForByte(offset);
    end = lineEndForByte(offset);
  } else {
    // Layout stops not ready yet — fall back to hard newline bounds.
    const std::size_t pos = std::min(offset, m_value.size());
    const auto left = m_value.rfind('\n', pos == 0 ? 0 : pos - 1);
    start = left == std::string::npos ? 0 : left + 1;
    const auto right = m_value.find('\n', pos);
    end = right == std::string::npos ? m_value.size() : right;
  }
  m_selectionAnchor = start;
  m_cursorPos = end;
}

void Input::extendPointerSelectionToByteOffset(std::size_t offset) {
  if (m_pointerSelectGranularity == PointerSelectGranularity::Character) {
    m_cursorPos = offset;
    return;
  }

  std::size_t unitStart = offset;
  std::size_t unitEnd = offset;
  if (m_pointerSelectGranularity == PointerSelectGranularity::Word) {
    unitStart = wordStartForByteOffset(offset);
    unitEnd = wordEndForByteOffset(offset);
  } else {
    if (m_passwordMode || !multiline()) {
      unitStart = 0;
      unitEnd = m_value.size();
    } else if (multilineStopsValid()) {
      unitStart = lineStartForByte(offset);
      unitEnd = lineEndForByte(offset);
    } else {
      const std::size_t pos = std::min(offset, m_value.size());
      const auto left = m_value.rfind('\n', pos == 0 ? 0 : pos - 1);
      unitStart = left == std::string::npos ? 0 : left + 1;
      const auto right = m_value.find('\n', pos);
      unitEnd = right == std::string::npos ? m_value.size() : right;
    }
  }

  m_selectionAnchor = std::min(m_pointerSelectPivotStart, unitStart);
  m_cursorPos = std::max(m_pointerSelectPivotEnd, unitEnd);
}

std::size_t Input::wordStartForByteOffset(std::size_t offset) const {
  if (m_value.empty()) {
    return 0;
  }

  if (m_passwordMode) {
    return 0;
  }

  std::size_t pos = std::min(offset, m_value.size());
  if (pos == m_value.size() && pos > 0) {
    pos = prevCharPos(m_value, pos);
  }

  if (!isWordCodepoint(m_value, pos)) {
    return pos;
  }

  while (pos > 0) {
    const std::size_t prev = prevCharPos(m_value, pos);
    if (prev == pos || !isWordCodepoint(m_value, prev)) {
      break;
    }
    pos = prev;
  }
  return pos;
}

std::size_t Input::wordEndForByteOffset(std::size_t offset) const {
  if (m_value.empty()) {
    return 0;
  }

  if (m_passwordMode) {
    return m_value.size();
  }

  std::size_t pos = std::min(offset, m_value.size());
  if (pos == m_value.size() && pos > 0) {
    pos = prevCharPos(m_value, pos);
  }

  if (!isWordCodepoint(m_value, pos)) {
    return nextCharPos(m_value, pos);
  }

  std::size_t end = nextCharPos(m_value, pos);
  while (end < m_value.size() && isWordCodepoint(m_value, end)) {
    end = nextCharPos(m_value, end);
  }
  return end;
}

std::size_t Input::previousWordStartForByteOffset(std::size_t offset) const {
  if (m_value.empty()) {
    return 0;
  }

  if (m_passwordMode) {
    return 0;
  }

  std::size_t pos = std::min(offset, m_value.size());
  while (pos > 0) {
    const std::size_t prev = prevCharPos(m_value, pos);
    if (prev == pos || isWordCodepoint(m_value, prev)) {
      break;
    }
    pos = prev;
  }
  while (pos > 0) {
    const std::size_t prev = prevCharPos(m_value, pos);
    if (prev == pos || !isWordCodepoint(m_value, prev)) {
      break;
    }
    pos = prev;
  }
  return pos;
}

std::size_t Input::nextWordStartForByteOffset(std::size_t offset) const {
  if (m_value.empty()) {
    return 0;
  }

  if (m_passwordMode) {
    return m_value.size();
  }

  std::size_t pos = std::min(offset, m_value.size());
  if (pos < m_value.size() && isWordCodepoint(m_value, pos)) {
    while (pos < m_value.size() && isWordCodepoint(m_value, pos)) {
      pos = nextCharPos(m_value, pos);
    }
  }
  while (pos < m_value.size() && !isWordCodepoint(m_value, pos)) {
    pos = nextCharPos(m_value, pos);
  }
  return pos;
}

std::size_t Input::nextWordEndForByteOffset(std::size_t offset) const {
  if (m_value.empty()) {
    return 0;
  }

  if (m_passwordMode) {
    return m_value.size();
  }

  std::size_t pos = std::min(offset, m_value.size());
  while (pos < m_value.size() && !isWordCodepoint(m_value, pos)) {
    pos = nextCharPos(m_value, pos);
  }
  while (pos < m_value.size() && isWordCodepoint(m_value, pos)) {
    pos = nextCharPos(m_value, pos);
  }
  return pos;
}

void Input::syncPasswordGlyphNodes(std::size_t count) {
  if (m_textViewport == nullptr) {
    return;
  }
  while (m_passwordGlyphs.size() > count) {
    auto* node = m_passwordGlyphs.back();
    (void)m_textViewport->removeChild(node);
    m_passwordGlyphs.pop_back();
  }
  while (m_passwordGlyphs.size() < count) {
    auto glyph = std::make_unique<GlyphNode>();
    auto* glyphPtr = static_cast<GlyphNode*>(m_textViewport->insertChildAt(2, std::move(glyph)));
    m_passwordGlyphs.push_back(glyphPtr);
    // Animate the glyph entrance
    animatePasswordGlyphIn(*glyphPtr);
  }
}

void Input::animatePasswordGlyphIn(GlyphNode& glyph) {
  auto* animations = animationManager();
  if (animations == nullptr) {
    return;
  }

  constexpr float kStartScale = 0.15F;
  // Fraction of the animation over which the glyph fades in.
  constexpr float kFadeInFraction = 0.35F;
  // Three alternating swings (right, left, right), starting and ending at zero rotation.
  constexpr float kWobbleSwings = 3.0F;
  constexpr float kWobbleAmplitude = 0.45F; // radians, ~26 degrees

  glyph.setOpacity(0.0F);
  glyph.setScale(kStartScale);
  glyph.setRotation(0.0F);

  auto* glyphPtr = &glyph;
  // One bouncing spring drives scale, opacity and wobble. The owner is the glyph node, so a
  // backspace that destroys it cancels this animation.
  animations->animateSpring(
      0.0F, 1.0F, Style::spring(Tokens::springOpen),
      [glyphPtr](float progress) {
        const float t = std::min(progress, 1.0F);
        glyphPtr->setScale(kStartScale + (1.0F - kStartScale) * progress);
        glyphPtr->setOpacity(std::min(1.0F, t / kFadeInFraction));

        // Rotation stays on even for the rotationally symmetric circle mask: a non-zero rotation is what makes
        // the glyph renderer skip pixel snapping, which would otherwise jump the glyph a whole pixel per frame.
        const float wobbleDecay = 1.0F - t;
        const float wobble = kWobbleAmplitude * std::sin(t * kWobbleSwings * std::numbers::pi_v<float>) * wobbleDecay;
        glyphPtr->setRotation(wobble);
      },
      [glyphPtr] {
        glyphPtr->setOpacity(1.0F);
        glyphPtr->setScale(1.0F);
        glyphPtr->setRotation(0.0F);
      },
      glyphPtr, 0.0F, Unit::Scale
  );
}

void Input::prepareText(Renderer& renderer, std::string_view text) const {
  // Spans are part of how a paragraph is shaped, and these know the present text only.
  if (!m_label->font().spans) {
    renderer.prepareText(text, m_fontSize, wrapWidth(), m_label->font());
  }
}

float Input::wrapWidth() const noexcept {
  if (m_lines == Lines::NoWrap) {
    return 0.0F;
  }
  return m_textWidthLimit > 0.0F ? std::min(m_textWidthLimit, textViewportWidth()) : textViewportWidth();
}

float Input::textViewportWidth() const noexcept {
  const float w = width() > 0.0F ? width() : kMinWidth;
  const float textInset = m_horizontalPadding + kTextInnerInset;
  const float rightInset = clearButtonVisible() ? clearButtonTextReserveWidth() : textInset;
  return std::max(0.0F, w - textInset - rightInset);
}

bool Input::clearButtonVisible() const noexcept { return m_clearButtonEnabled && !m_value.empty() && !multiline(); }

float Input::clearButtonHitWidth() const noexcept {
  if (!clearButtonVisible()) {
    return 0.0F;
  }
  const float h = height() > 0.0F ? height() : m_controlHeight;
  return std::max(0.0F, h);
}

float Input::clearButtonTextReserveWidth() const noexcept {
  if (!clearButtonVisible()) {
    return 0.0F;
  }
  const float clearGlyphSize = std::round(m_fontSize * kClearGlyphScale);
  return clearButtonHitWidth() * 0.5F + clearGlyphSize * 0.5F + kTextInnerInset;
}

bool Input::hasSelection() const noexcept { return selectionStart() != selectionEnd(); }

std::size_t Input::selectionStart() const noexcept {
  return std::min({m_selectionAnchor, m_cursorPos, m_value.size()});
}

std::size_t Input::selectionEnd() const noexcept {
  return std::min(std::max(m_selectionAnchor, m_cursorPos), m_value.size());
}

Input::EditSnapshot Input::currentEditSnapshot() const {
  return EditSnapshot{
      .value = m_value,
      .cursorPos = clampToUtf8End(m_value, m_cursorPos),
      .selectionAnchor = clampToUtf8End(m_value, m_selectionAnchor),
  };
}

void Input::replaceValue(std::size_t pos, std::size_t len, std::string_view text) {
  if (!m_passwordMode) {
    m_value.replace(pos, len, text);
    return;
  }
  len = std::min(len, m_value.size() - pos);
  std::string next;
  next.reserve(m_value.size() - len + text.size());
  next.append(m_value.data(), pos);
  next.append(text);
  next.append(m_value.data() + pos + len, m_value.size() - pos - len);
  util::secureWipe(m_value);
  m_value = std::move(next);
}

void Input::eraseValue(std::size_t pos, std::size_t len) { replaceValue(pos, len, {}); }

void Input::insertValue(std::size_t pos, std::string_view text) { replaceValue(pos, 0, text); }

void Input::rewrapValue() { replaceValue(m_value.size(), 0, {}); }

void Input::deleteSelection() {
  clampEditState();

  const std::size_t start = selectionStart();
  const std::size_t end = selectionEnd();
  eraseValue(start, end - start);
  m_cursorPos = start;
  m_selectionAnchor = start;
}

void Input::clearEditHistory() {
  for (auto* stack : {&m_undoStack, &m_redoStack}) {
    for (EditSnapshot& snapshot : *stack) {
      util::secureWipe(snapshot.value);
    }
    stack->clear();
  }
  resetUndoCoalescing();
}

void Input::resetUndoCoalescing() {
  m_lastEditCoalesceKind = EditCoalesceKind::None;
  m_lastUndoRecordTime = {};
  m_typingCoalesceCursorPos = m_cursorPos;
}

void Input::pushUndoSnapshot(EditCoalesceKind kind) {
  // Password mode keeps no edit history so the plaintext is never retained in a
  // snapshot and can't be restored (e.g. Ctrl+Z after clearing the field).
  if (m_passwordMode) {
    resetUndoCoalescing();
    return;
  }
  if (kind == EditCoalesceKind::None) {
    resetUndoCoalescing();
    return;
  }

  const auto now = std::chrono::steady_clock::now();
  if (kind == EditCoalesceKind::Typing
      && m_lastEditCoalesceKind == EditCoalesceKind::Typing
      && m_cursorPos == m_typingCoalesceCursorPos
      && !hasSelection()
      && !m_undoStack.empty()
      && now - m_lastUndoRecordTime <= kTypingUndoCoalesceWindow) {
    m_redoStack.clear();
    m_lastUndoRecordTime = now;
    return;
  }

  const EditSnapshot snapshot = currentEditSnapshot();
  if (m_undoStack.empty() || !(m_undoStack.back() == snapshot)) {
    m_undoStack.push_back(snapshot);
    if (m_undoStack.size() > kUndoStackLimit) {
      m_undoStack.erase(m_undoStack.begin());
    }
  }
  m_redoStack.clear();
  m_lastEditCoalesceKind = kind;
  m_lastUndoRecordTime = now;
  m_typingCoalesceCursorPos = m_cursorPos;
}

void Input::noteTypingEditEnd() { m_typingCoalesceCursorPos = m_cursorPos; }

bool Input::undoEdit() { return !m_passwordMode && restoreFromHistory(m_undoStack, m_redoStack); }

bool Input::redoEdit() { return !m_passwordMode && restoreFromHistory(m_redoStack, m_undoStack); }

bool Input::restoreFromHistory(std::vector<EditSnapshot>& source, std::vector<EditSnapshot>& target) {
  if (source.empty()) {
    resetUndoCoalescing();
    return false;
  }

  const EditSnapshot current = currentEditSnapshot();
  const EditSnapshot snapshot = source.back();
  source.pop_back();
  if (target.empty() || !(target.back() == current)) {
    target.push_back(current);
    if (target.size() > kUndoStackLimit) {
      target.erase(target.begin());
    }
  }
  restoreEditSnapshot(snapshot);
  resetUndoCoalescing();
  return true;
}

void Input::restoreEditSnapshot(const EditSnapshot& snapshot) {
  const std::string previousValue = m_value;
  m_value = snapshot.value;
  m_cursorPos = std::min(snapshot.cursorPos, m_value.size());
  m_selectionAnchor = std::min(snapshot.selectionAnchor, m_value.size());
  resetPreedit();
  updateDisplayText();
  updateInteractiveGeometry();
  revealCursor();
  applyVisualState();
  markTextContentChanged();
  markPaintDirty();
  notifyTextInputStateChanged(TextInputChangeCause::Other);
  if (m_value != previousValue && m_onChange) {
    m_onChange(m_value);
  }
}

std::size_t Input::byteOffsetAt(float areaX, float areaY) const {
  const float textStartX = m_horizontalPadding + kTextInnerInset;
  return multiline()
      ? pointToByteOffset(areaX - textStartX + m_scrollOffset, areaY - kMultilinePadV + m_scrollOffsetY)
      : xToByteOffset(areaX - textStartX + m_scrollOffset - m_contentLeadSlack);
}

std::size_t Input::xToByteOffset(float localX) const {
  if (m_stopX.empty()) {
    return 0;
  }
  std::size_t best = 0;
  float bestDistance = std::abs(m_stopX.front() - localX);
  for (std::size_t i = 1; i < m_stopX.size(); ++i) {
    const float distance = std::abs(m_stopX[i] - localX);
    if (distance < bestDistance) {
      best = i;
      bestDistance = distance;
    }
  }
  return m_stopByte[best];
}

std::size_t Input::pointToByteOffset(float localX, float localY) const {
  if (!multilineStopsValid()) {
    return 0;
  }

  // Find the visual line containing localY (clamped to first/last line).
  std::size_t lineFirst = 0;
  std::size_t lineLast = 0;
  bool found = false;
  for (std::size_t i = 0; i < m_stopRect.size();) {
    std::size_t j = i;
    while (j + 1 < m_stopRect.size() && sameLineY(m_stopRect[j + 1].y, m_stopRect[i].y)) {
      ++j;
    }
    lineFirst = i;
    lineLast = j;
    const float top = m_stopRect[i].y;
    const float bottom = top + m_stopRect[i].height;
    if (localY < bottom || j + 1 >= m_stopRect.size()) {
      found = localY >= top || i == 0;
      break;
    }
    i = j + 1;
  }
  (void)found;

  // Nearest caret boundary by x within the line.
  std::size_t best = lineFirst;
  float bestDist = std::numeric_limits<float>::max();
  for (std::size_t i = lineFirst; i <= lineLast; ++i) {
    const float dist = std::abs(m_stopRect[i].x - localX);
    if (dist < bestDist && !hiddenStop(m_stopByte[i])) {
      bestDist = dist;
      best = i;
    }
  }

  // Clicking past the end of a soft-wrapped line targets the wrap boundary
  // (one past the line's last char start) rather than before the last char.
  if (best == lineLast && lineLast + 1 < m_stopRect.size() && localX > m_stopRect[lineLast].x
      && softWrapped(lineLast)) {
    return m_stopByte[lineLast + 1];
  }
  return m_stopByte[best];
}

// No line break between the row's last stop and the next row's first.
bool Input::softWrapped(std::size_t lastStop) const {
  const std::size_t byte = m_stopByte[lastStop];
  return std::string_view(m_value).substr(byte, m_stopByte[lastStop + 1] - byte).find('\n') == std::string_view::npos;
}

std::size_t Input::lineStartForByte(std::size_t bytePos) const {
  if (!multilineStopsValid()) {
    return 0;
  }
  std::size_t idx = stopIndexForByte(bytePos);
  while (idx > 0 && sameLineY(m_stopRect[idx - 1].y, m_stopRect[idx].y)) {
    --idx;
  }
  while (idx + 1 < m_stopRect.size() && hiddenStop(m_stopByte[idx])
         && sameLineY(m_stopRect[idx + 1].y, m_stopRect[idx].y)) {
    ++idx;
  }
  return m_stopByte[idx];
}

std::size_t Input::lineEndForByte(std::size_t bytePos) const {
  if (!multilineStopsValid()) {
    return m_value.size();
  }
  std::size_t idx = stopIndexForByte(bytePos);
  while (idx + 1 < m_stopRect.size() && sameLineY(m_stopRect[idx + 1].y, m_stopRect[idx].y)) {
    ++idx;
  }
  // Soft-wrapped line: the end position is the wrap boundary one char further
  // (the caret renders at the next line's start — no cursor affinity).
  if (idx + 1 < m_stopByte.size() && softWrapped(idx)) {
    return m_stopByte[idx + 1];
  }
  while (idx > 0 && hiddenStop(m_stopByte[idx]) && sameLineY(m_stopRect[idx - 1].y, m_stopRect[idx].y)) {
    --idx;
  }
  return m_stopByte[idx];
}

std::size_t Input::byteForVerticalMove(std::size_t from, int lineDelta) {
  if (!multilineStopsValid() || lineDelta == 0) {
    return from;
  }
  const std::size_t fromIdx = stopIndexForByte(from);
  if (m_goalCaretX < 0.0F) {
    m_goalCaretX = m_stopRect[fromIdx].x;
  }

  // Distinct line tops, in stop order, plus the index of the current line.
  std::vector<float> lineYs;
  std::size_t currentLine = 0;
  for (std::size_t i = 0; i < m_stopRect.size(); ++i) {
    if (lineYs.empty() || !sameLineY(lineYs.back(), m_stopRect[i].y)) {
      lineYs.push_back(m_stopRect[i].y);
    }
    if (i == fromIdx) {
      currentLine = lineYs.size() - 1;
    }
  }

  const std::ptrdiff_t target = static_cast<std::ptrdiff_t>(currentLine) + lineDelta;
  if (target < 0) {
    return 0;
  }
  if (target >= static_cast<std::ptrdiff_t>(lineYs.size())) {
    return m_value.size();
  }

  const float targetY = lineYs[static_cast<std::size_t>(target)];
  std::size_t best = fromIdx;
  float bestDist = std::numeric_limits<float>::max();
  for (std::size_t i = 0; i < m_stopRect.size(); ++i) {
    if (!sameLineY(m_stopRect[i].y, targetY) || hiddenStop(m_stopByte[i])) {
      continue;
    }
    const float dist = std::abs(m_stopRect[i].x - m_goalCaretX);
    if (dist < bestDist) {
      bestDist = dist;
      best = i;
    }
  }
  return m_stopByte[best];
}

void Input::updateMultilineSelection() {
  if (!hasSelection() || !multilineStopsValid()) {
    syncSelectionLineRects(0);
    return;
  }

  const auto lines = rowSpans(selectionStart(), selectionEnd(), m_fontSize * kSelectionLineBreakStubEm);
  syncSelectionLineRects(lines.size());
  for (std::size_t i = 0; i < lines.size(); ++i) {
    const RowSpan& span = lines[i];
    RectNode* rect = m_selectionLineRects[i];
    rect->setPosition(span.x0 - m_scrollOffset, span.y + kMultilinePadV - m_scrollOffsetY);
    rect->setFrameSize(std::max(1.0F, span.x1 - span.x0), std::max(1.0F, span.height));
    rect->setVisible(true);
  }
}

std::vector<Input::RowSpan> Input::rowSpans(std::size_t first, std::size_t last, float lineBreakStub) const {
  std::vector<RowSpan> lines;
  const std::size_t i0 = stopIndexForByte(first);
  const std::size_t i1 = std::min(stopIndexForByte(last), m_stopRect.size() - 1);
  for (std::size_t i = i0; i < i1; ++i) {
    const TextCursorStop& a = m_stopRect[i];
    const TextCursorStop& b = m_stopRect[i + 1];
    // A char whose next boundary sits on another line ends its line; highlight
    // it with a short stub (its true advance is not in the stop data).
    const float boundaryX = sameLineY(a.y, b.y) ? b.x : a.x + lineBreakStub;
    const float spanStart = std::min(a.x, boundaryX);
    const float spanEnd = std::max(a.x, boundaryX);
    if (!lines.empty() && sameLineY(lines.back().y, a.y)) {
      lines.back().x0 = std::min(lines.back().x0, spanStart);
      lines.back().x1 = std::max(lines.back().x1, spanEnd);
      lines.back().height = std::max(lines.back().height, a.height);
    } else {
      lines.push_back(RowSpan{spanStart, spanEnd, a.y, a.height});
    }
  }
  return lines;
}

void Input::syncSelectionLineRects(std::size_t count) {
  if (m_textViewport == nullptr) {
    return;
  }
  while (m_selectionLineRects.size() > count) {
    auto* node = m_selectionLineRects.back();
    (void)m_textViewport->removeChild(node);
    m_selectionLineRects.pop_back();
  }
  while (m_selectionLineRects.size() < count) {
    auto rect = std::make_unique<RectNode>();
    rect->setStyle(m_selectionRect != nullptr ? m_selectionRect->style() : RoundedRectStyle{});
    rect->setOpacity(selectionOpacity());
    rect->setVisible(false);
    auto* rectPtr = static_cast<RectNode*>(m_textViewport->insertChildAt(0, std::move(rect)));
    m_selectionLineRects.push_back(rectPtr);
  }
}

float Input::stopXForByte(std::size_t bytePos) const {
  for (std::size_t i = 0; i < m_stopByte.size(); ++i) {
    if (m_stopByte[i] == bytePos) {
      return m_stopX[i];
    }
  }
  return m_stopX.empty() ? 0.0F : m_stopX.back();
}

std::size_t Input::visuallyAdjacentByte(std::size_t bytePos, bool left, bool wordStart) const {
  // A word move lands on the nearest word start on screen; the logical next or previous one can sit
  // on the other side of the caret when it lies on a bidi run boundary.
  std::vector<std::size_t> wordStarts;
  if (wordStart) {
    std::size_t pos = 0;
    wordStarts.push_back(pos);
    while (pos < m_value.size()) {
      const std::size_t next = nextWordStartForByteOffset(pos);
      if (next == pos) {
        break;
      }
      pos = next;
      wordStarts.push_back(pos);
    }
  }
  const float fromX = stopXForByte(bytePos);
  std::size_t best = bytePos;
  float bestX = fromX;
  bool found = false;
  for (std::size_t i = 0; i < m_stopX.size() && i < m_stopByte.size(); ++i) {
    if (hiddenStop(m_stopByte[i]) || (wordStart && !std::ranges::binary_search(wordStarts, m_stopByte[i]))) {
      continue;
    }
    const float x = m_stopX[i];
    const bool ahead = left ? x < fromX - 0.5F : x > fromX + 0.5F;
    const bool closer = left ? x > bestX : x < bestX;
    if (ahead && (!found || closer)) {
      best = m_stopByte[i];
      bestX = x;
      found = true;
    }
  }
  return best;
}

bool Input::valueLaidOutRtl() const noexcept {
  // Pango resolves the paragraph direction from the text itself, independent of the UI direction. An RTL
  // paragraph places the logical start on its right edge and the logical end on its left.
  return !multiline() && !passwordMasked() && m_stopX.size() > 1 && m_stopX.front() > m_stopX.back();
}

bool Input::labelSlicingEnabled() const noexcept {
  // A slice is laid out on its own, which only lines up with the full-text stops when every stop
  // advances left to right with the byte offset.
  return !Style::rtl() && m_stopsInLogicalOrder;
}

float Input::restingScrollOffset() const {
  // An unfocused field shows the logical start of its value, which is the right end of RTL text.
  if (!valueLaidOutRtl()) {
    return 0.0F;
  }
  return std::max(0.0F, *std::ranges::max_element(m_stopX) - textViewportWidth());
}

std::size_t Input::nextCharPos(const std::string& s, std::size_t pos) {
  if (pos >= s.size()) {
    return s.size();
  }
  ++pos;
  while (pos < s.size() && (static_cast<unsigned char>(s[pos]) & 0xC0U) == 0x80U) {
    ++pos;
  }
  return pos;
}

std::size_t Input::prevCharPos(const std::string& s, std::size_t pos) {
  pos = std::min(pos, s.size());
  if (pos == 0) {
    return 0;
  }
  --pos;
  while (pos > 0 && (static_cast<unsigned char>(s[pos]) & 0xC0U) == 0x80U) {
    --pos;
  }
  return pos;
}
