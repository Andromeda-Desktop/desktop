#pragma once

#include "core/signal.h"
#include "core/timer_manager.h"
#include "render/core/renderer.h"
#include "render/scene/node.h"
#include "ui/controls/multi_click.h"
#include "ui/controls/scroll_motion.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "render/scene/text_input_client.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class TextClipboard;
class GlyphNode;
class InputArea;
class Box;
class Label;
class RectNode;
class Scrollbar;

class Input: public Node, public TextInputClient {
public:
  enum class PasswordMaskStyle : std::uint8_t {
    CircleFilled = 0,
    RandomIcons = 1,
  };

  Input();
  ~Input() override;

  void setValue(std::string_view value);
  void setPlaceholder(std::string_view placeholder);
  /// A caption over the value inside the frame (single-line fields; give the control room for both lines). It names
  /// the field for assistive tech. Empty = none.
  void setCaption(std::string_view caption);
  void setFontSize(float size);
  void setControlHeight(float height);
  void setHorizontalPadding(float padding);
  void setClearButtonEnabled(bool enabled);
  void setPasswordMode(bool enabled);
  /// Shows a password-mode value as plain text. Display only: the field keeps password semantics (no
  /// clipboard export, no undo history, sensitive text-input hints). Ignored outside password mode;
  /// entering or leaving password mode conceals the value again.
  void setPasswordRevealed(bool revealed);
  enum class Lines : std::uint8_t {
    Single = 0,
    Wrap = 1,   // multi-line, wraps at the viewport width
    NoWrap = 2, // multi-line, one row per '\n' line, scrolls horizontally
  };
  /// Multi-line editing: Enter inserts '\n' (Ctrl+Enter submits) and the text
  /// scrolls vertically. The control keeps whatever height layout assigns
  /// (explicit height or flex-grown) instead of forcing the single-line control
  /// height. Mutually exclusive with password mode.
  void setLines(Lines lines);
  // Marks beside a multiline field (find hits) and the one the caret is on, as fractions of the text, 0 = start. The
  // scrollbar stays in view while it has some.
  void setScrollMarks(std::vector<float> marks, std::optional<float> current);
  /// setLines(Wrap) or setLines(Single).
  void setMultiline(bool enabled);
  void setInvalid(bool invalid);
  void setFrameVisible(bool visible);
  /// When the frame is hidden, treat the field as sitting on a solid Primary fill (e.g. segmented control center).
  void setEmbeddedOnSolidPrimary(bool embedded);
  void setFontWeight(FontWeight fontWeight);
  void setFontFamily(std::string family);
  // Wrapped rows start under their line's leading whitespace (code).
  void setHangWraps(bool hang);
  // A tab character spans this many space advances; 0 = the default of 8.
  void setTabWidth(int columns);
  // Row height as a factor of the font's (1.2 = 20% taller); 0 = the default.
  void setLineSpacing(float factor);
  // OpenType features of the text in Pango's font-features syntax ("liga 0, calt 0"); empty = the font's defaults.
  void setFontFeatures(std::string features);
  // The selection's fill, drawn solid behind the text, in place of the desktop accent tint; nullopt returns to it.
  void setSelectionColor(std::optional<ColorSpec> color);
  // Draws spaces and tabs as visible marks; advances and carets do not change.
  void setShowWhitespace(ShowWhitespace mode);
  // Ink of the whitespace marks, packed 0xRRGGBBAA; 0 = the text color at 40% alpha.
  void setWhitespaceInk(std::uint32_t rgba);
  // A rectangle drawn behind the text and the selection, in this field's own coordinates (the ones visibleStop reports).
  struct Underlay {
    float x = 0.0F;
    float y = 0.0F;
    float width = 0.0F;
    float height = 0.0F;
    ColorSpec fill;
    float radius = 0.0F;
    bool bleeds = false; // runs on past the field's right edge, up to the clip of the field's parent
  };
  // Replaces the underlays; each is clipped to the field. A caller sets them again when the viewport changes.
  void setUnderlays(std::vector<Underlay> rects);
  // Horizontal padding that centres a text column `textWidth` wide in a field `fieldWidth` wide.
  [[nodiscard]] static float paddingForTextWidth(float fieldWidth, float textWidth) noexcept;
  // Wrapped text keeps to this width and the field may be wider; 0 = no limit.
  void setTextWidthLimit(float width);
  void setMinLayoutWidth(float width);
  void setTextAlign(TextAlign align);
  void setOnChange(std::function<void(const std::string&)> callback);
  void setOnSubmit(std::function<void(const std::string&)> callback);
  void setOnKeyEvent(std::function<bool(std::uint32_t sym, std::uint32_t modifiers)> callback);
  void setOnFocusLoss(std::function<void()> callback);
  void setOnFocusGain(std::function<void()> callback);
  void setSubmitOnFocusLoss(bool enabled);
  /// Multiline chat-style submit: Enter submits and Shift+Enter inserts a
  /// newline. Off (default), Enter inserts a newline and Ctrl+Enter submits.
  void setSubmitOnEnter(bool enabled);
  void setEnabled(bool enabled);
  void setSurfaceOpacity(float opacity);
  /// Unfocused frame fill. Fields on a SurfaceContainer card use Surface so they stand out; focus always fills with
  /// Surface.
  void setSurfaceRole(ColorRole role);
  // Fixed text and placeholder colors in place of the palette roles, e.g. a field on glass that takes the dark look
  // in a light palette. nullopt returns to the role colors.
  void setTextColorOverride(std::optional<Color> text, std::optional<Color> placeholder);
  void setFrameRadius(float radius);
  /// Capsule frame that keeps its surface fill and shows no outline when focused; the caret marks focus.
  void setCapsule(bool capsule);
  [[nodiscard]] bool enabled() const noexcept { return m_enabled; }
  [[nodiscard]] bool passwordRevealed() const noexcept { return m_passwordRevealed; }
  /// False: no caret and no blink timer, while focus and typing still work (a field kept as a hidden input sink).
  void setCaretShown(bool shown);
  void selectAll();
  // Byte offsets into value(), clamped; the caret ends at `end`.
  void selectRange(std::size_t start, std::size_t end);
  [[nodiscard]] std::size_t selectionAnchor() const noexcept { return m_selectionAnchor; }
  [[nodiscard]] bool composing() const noexcept { return m_preeditLen != 0; }
  [[nodiscard]] std::size_t caret() const noexcept { return m_cursorPos; }
  void moveCaretLeft(bool shift = false);
  void moveCaretRight(bool shift = false);

  // Set once at application startup; all Input instances use this for Ctrl+C/X/V.
  static void setTextClipboard(TextClipboard* clipboard) noexcept;
  [[nodiscard]] static TextClipboard* textClipboard() noexcept;
  // Right-click on a field: the host shows the edit menu (scene coordinates of the field's surface).
  static void setContextMenuHandler(std::function<void(Input&, float sceneX, float sceneY)> handler) noexcept;
  /// Submit invokes onSubmit only when this matcher returns true (Application wires ConfigService validate keybinds).
  static void setValidateKeyMatcher(std::function<bool(std::uint32_t sym, std::uint32_t modifiers)> matcher) noexcept;
  static void setPasswordMaskStyle(PasswordMaskStyle style) noexcept;
  /// Readline-style editing shortcuts for every Input (Ctrl+A moves to the start instead of selecting all).
  static void setReadlineShortcutsEnabled(bool enabled) noexcept;
  // Reserve scroll range under a trailing overlay without reducing the drawing or pointer viewport.
  void setBottomRightClearance(float right,float bottom);
  void clearSelection();
  [[nodiscard]] bool hasSelection() const noexcept;

  [[nodiscard]] const std::string& value() const noexcept { return m_value; }
  [[nodiscard]] InputArea* inputArea() const noexcept { return m_inputArea; }
  [[nodiscard]] bool invalid() const noexcept { return m_invalid; }

  [[nodiscard]] TextInputState textInputState() const override;
  void textInputApplyEdit(const TextInputEdit& edit) override;
  void textInputResetPreedit() override;
  void textInputActivated(TextInputService& service) override;
  void textInputDeactivated(TextInputService& service) override;
  [[nodiscard]] std::optional<TextSelection> textSelection() const override {
    return TextSelection{.anchor = m_selectionAnchor, .caret = m_cursorPos};
  }
  void selectText(const TextSelection& selection) override { selectRange(selection.anchor, selection.caret); }

protected:
  // Document views decorate the existing shaped label only: markup for inks and underlines, spans for types and
  // concealed ranges. Selection, IME and AT-SPI always use plain bytes.
  struct Decoration {
    std::string markup;
    std::shared_ptr<const TextSpans> spans; // the same pointer for the same look keeps the shaped text
  };
  virtual Decoration decorate(std::string_view) { return {}; }
  // The nearest byte where a caret may stop, for a position that comes from outside (a restored view).
  [[nodiscard]] std::size_t caretStopAt(std::size_t byte) const;
  // The boxes of a range's rows on screen or not, in this field's coordinates, as visibleStop reports them.
  [[nodiscard]] std::vector<Underlay> rangeRects(std::size_t first, std::size_t last) const;
  virtual void viewportChanged() {}
  void onPaletteToneChanged() override { applyVisualState(); }
  // After the user scrolled, and after a layout for which missingText() is true.
  virtual void scrolled() {}
  // The viewport reaches an end of the loaded text, and the document goes on there.
  [[nodiscard]] virtual bool missingText() const { return false; }
  virtual void pointerSelectionStarted() {}
  virtual bool extendPastPage(bool) { return false; }
  virtual std::string selectedText() const { return m_value.substr(selectionStart(),selectionEnd()-selectionStart()); }
  [[nodiscard]] float verticalScroll() const { return m_restoreScroll.value_or(m_scrollOffsetY); }
  void restoreVerticalScroll(float y) { m_restoreScroll=y; m_revealAt.reset(); markLayoutDirty(); }
  // The rows on screen as byte offsets of the value, and the first one's y in the scroll space: the coordinates of
  // the scroll motion, which stay the same when a view loads another part of its document. nullopt until laid out.
  struct VisibleRows {
    std::size_t first = 0;
    std::size_t last = 0;
    float y = 0.0F;
  };
  [[nodiscard]] std::optional<VisibleRows> visibleRows() const;
  void doLayout(Renderer& renderer) override;
  // Text that will join this field's own, shaped ahead.
  void prepareText(Renderer& renderer, std::string_view text) const;
  // The next layout puts the row with `byte` at `y` of the scroll space.
  void keepRow(std::size_t byte, float y);
  // The byte and y that wait for that layout.
  [[nodiscard]] std::optional<std::pair<std::size_t, float>> keptRow() const { return m_keptRow; }
  // The running composition as the edit that starts it again in a value set anew.
  [[nodiscard]] TextInputEdit composition() const;
  // The caret stands at `byte`, lit and whether focused or not, while something is dragged over the field.
  void showDropCaret(std::optional<std::size_t> byte);
  // The user takes the view elsewhere: ends a running scroll. Returns the y of the viewport's top in the scroll space.
  float stopScroll();
  // How much laid out text lies above and below the viewport; negative below when it does not fill it.
  [[nodiscard]] float textAbove() const noexcept { return m_scrollOffsetY; }
  [[nodiscard]] float textBelow() const noexcept {
    return contentTextHeight() - textViewportHeight() - m_scrollOffsetY;
  }
  [[nodiscard]] float textViewportHeight() const noexcept;
  [[nodiscard]] float currentLineHeight() const noexcept;
  // The first byte of the row that holds `bytePos`.
  [[nodiscard]] std::size_t lineStartForByte(std::size_t bytePos) const;
  // What the scrollbar shows, and where it sends the view.
  struct ScrollExtent {
    float viewport = 0.0F;
    float content = 0.0F;
    float offset = 0.0F;
  };
  [[nodiscard]] virtual ScrollExtent scrollExtent() const;
  virtual void scrollTo(float offset);
  void refreshDecorations();
  [[nodiscard]] std::optional<TextCursorStop> visibleStop(std::size_t byte) const;
  // `at`: the caret's row goes this part of the view's height below its top; without it, just into view.
  void revealCursorAfterLayout(std::optional<float> at = {}) {
    // A same-page find changes the selection but not the value; setValue then skips relayout.
    // Reveal immediately if the current stops are usable, and after shaping on a new page.
    if (multilineStopsValid()) requestCaretUpdate();
    m_restoreScroll.reset();
    m_revealAt = at;
    m_followCaret=true;
    markLayoutDirty();
  }

private:
  struct Blank {
    std::size_t first = 0;
    std::size_t last = 0;
    bool caretAfter = false;
  };
  struct RowSpan {
    float x0 = 0.0F;
    float x1 = 0.0F;
    float y = 0.0F;
    float height = 0.0F;
  };
  // Concealed ranges of the shown spans, in order.
  std::vector<Blank> m_blanks;
  // Inside a concealed range, or at its end that takes no caret.
  [[nodiscard]] bool hiddenStop(std::size_t byte) const;
  // One caret step, over concealed ranges; `byte` when there is no further stop.
  [[nodiscard]] std::size_t stepBack(std::size_t byte) const;
  [[nodiscard]] std::size_t stepForward(std::size_t byte) const;
  // A word boundary moved off a concealed range.
  [[nodiscard]] std::size_t wordStop(std::size_t byte, bool forward) const;
  // Where the text before (after) `byte` that is not concealed ends (begins).
  [[nodiscard]] std::size_t shownBefore(std::size_t byte) const;
  [[nodiscard]] std::size_t shownAfter(std::size_t byte) const;
  [[nodiscard]] std::vector<RowSpan> rowSpans(std::size_t first, std::size_t last, float lineBreakStub) const;
  float m_coveredRight=0.0F, m_coveredBottom=0.0F;
  // Multiline: a layout brings the caret into view. Set by a caret move or an edit, cleared when the user scrolls.
  bool m_followCaret=false;
  std::optional<float> m_restoreScroll;
  std::optional<std::pair<std::size_t, float>> m_keptRow; // byte, y in the scroll space
  std::optional<float> m_revealAt;
  std::optional<std::size_t> m_dropCaret;
  void publishPrimary();
  void pastePrimaryAt(std::size_t offset);
  // False without text, else the text replaced the selection.
  bool insertPaste(const std::optional<std::string>& text);
  // What a key does after its edit, for text that arrives later.
  void applyLateEdit();
  enum class EditCoalesceKind : std::uint8_t {
    None = 0,
    Typing = 1,
    Discrete = 2,
  };

  struct EditSnapshot {
    std::string value;
    std::size_t cursorPos = 0;
    std::size_t selectionAnchor = 0;

    bool operator==(const EditSnapshot&) const = default;
  };

  LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override;
  void handleKey(std::uint32_t sym, std::uint32_t utf32, std::uint32_t modifiers, bool preedit = false);
  void notifyTextInputStateChanged(TextInputChangeCause cause);
  bool removePreeditText();
  void resetPreedit() noexcept;
  bool deleteSurroundingText(std::uint32_t beforeLength, std::uint32_t afterLength);
  void applyVisualState();
  // The accent tint is drawn translucent; a scheme's selection colour is already mixed with its view colour.
  [[nodiscard]] float selectionOpacity() const noexcept { return m_selectionColor ? 1.0F : 0.3F; }
  void updateDisplayText();
  void requestCaretUpdate();
  void syncAccessibleText();
  void updateInteractiveGeometry();
  void clearFromButton();
  void updateCursorVisibility();
  void revealCursor();
  void restartCursorBlink();
  void startCursorBlink();
  void stopCursorBlink();
  void ensureCursorVisible();
  void clampScrollOffset();
  void clampEditState();
  void selectWordAtByteOffset(std::size_t offset);
  void selectLineAtByteOffset(std::size_t offset);
  void extendPointerSelectionToByteOffset(std::size_t offset);
  [[nodiscard]] std::size_t wordStartForByteOffset(std::size_t offset) const;
  [[nodiscard]] std::size_t wordEndForByteOffset(std::size_t offset) const;
  [[nodiscard]] std::size_t previousWordStartForByteOffset(std::size_t offset) const;
  [[nodiscard]] std::size_t nextWordStartForByteOffset(std::size_t offset) const;
  [[nodiscard]] std::size_t nextWordEndForByteOffset(std::size_t offset) const;
  [[nodiscard]] float textViewportWidth() const noexcept;
  // 0 (unbounded) for NoWrap.
  [[nodiscard]] float wrapWidth() const noexcept;
  [[nodiscard]] bool multiline() const noexcept { return m_lines != Lines::Single; }
  [[nodiscard]] bool clearButtonVisible() const noexcept;
  // The value's band in a control `height` tall: {top, height}; the whole control without a caption.
  [[nodiscard]] std::pair<float, float> valueBand(float height) const noexcept;
  [[nodiscard]] float clearButtonHitWidth() const noexcept;
  [[nodiscard]] float clearButtonTextReserveWidth() const noexcept;
  [[nodiscard]] std::size_t selectionStart() const noexcept;
  [[nodiscard]] std::size_t selectionEnd() const noexcept;
  [[nodiscard]] bool isReadOnlyVisual() const noexcept;
  [[nodiscard]] bool passwordMasked() const noexcept { return m_passwordMode && !m_passwordRevealed; }
  [[nodiscard]] EditSnapshot currentEditSnapshot() const;
  void deleteSelection();
  void replaceValue(std::size_t pos, std::size_t len, std::string_view text);
  void eraseValue(std::size_t pos, std::size_t len = std::string::npos);
  void insertValue(std::size_t pos, std::string_view text);
  void rewrapValue();
  void clearEditHistory();
  void resetUndoCoalescing();
  void pushUndoSnapshot(EditCoalesceKind kind);
  void noteTypingEditEnd();
  bool undoEdit();
  bool redoEdit();
  bool restoreFromHistory(std::vector<EditSnapshot>& source, std::vector<EditSnapshot>& target);
  void restoreEditSnapshot(const EditSnapshot& snapshot);
  [[nodiscard]] std::size_t xToByteOffset(float localX) const;
  [[nodiscard]] float stopXForByte(std::size_t bytePos) const;
  [[nodiscard]] std::size_t visuallyAdjacentByte(std::size_t bytePos, bool left, bool wordStart) const;
  [[nodiscard]] bool valueLaidOutRtl() const noexcept;
  [[nodiscard]] bool labelSlicingEnabled() const noexcept;
  [[nodiscard]] float restingScrollOffset() const;
  void syncPasswordGlyphNodes(std::size_t count);
  void animatePasswordGlyphIn(GlyphNode& glyph);

  // Multiline mode: geometry comes from the wrapped cursor-stop rects
  // (m_stopRect, parallel to m_stopByte) instead of the 1-D x array.
  [[nodiscard]] bool multilineStopsValid() const noexcept;
  [[nodiscard]] std::size_t stopIndexForByte(std::size_t bytePos) const;
  [[nodiscard]] std::size_t pointToByteOffset(float localX, float localY) const;
  // The offset in the value at a point of the input area.
  [[nodiscard]] std::size_t byteOffsetAt(float areaX, float areaY) const;
  [[nodiscard]] bool softWrapped(std::size_t lastStop) const;
  [[nodiscard]] std::size_t lineEndForByte(std::size_t bytePos) const;
  [[nodiscard]] std::size_t byteForVerticalMove(std::size_t from, int lineDelta);
  [[nodiscard]] float contentTextHeight() const noexcept;
  // The caret on both axes; waits for the layout when the text changed.
  void ensureCaretVisible();
  void ensureCursorVisibleY();
  void placeScrollY(float y);
  void clampScrollOffsetY();
  void scrollShown();
  void showScrollOffsets();
  void updateScrollbar();
  void updateMultilineSelection();
  void syncSelectionLineRects(std::size_t count);

  void markTextContentChanged();
  void rebuildCursorStops(Renderer& renderer);
  void rebuildCursorStopsFull(Renderer& renderer);
  void recomputeContentLeadSlack(Renderer& renderer, float width, bool showClearButton);
  void updateLabelVisibleSlice(Renderer& renderer);
  void syncLabelScrollPosition();
  [[nodiscard]] std::size_t visibleLabelStartByte() const;
  [[nodiscard]] std::size_t visibleLabelEndByte(float contentWidth, std::size_t startByte) const;

  static std::size_t nextCharPos(const std::string& s, std::size_t pos);
  static std::size_t prevCharPos(const std::string& s, std::size_t pos);

  RectNode* m_background = nullptr;
  Node* m_textViewport = nullptr;
  RectNode* m_selectionRect = nullptr;
  Label* m_label = nullptr;
  Label* m_caption = nullptr;
  RectNode* m_cursor = nullptr;
  InputArea* m_inputArea = nullptr;
  InputArea* m_clearButtonArea = nullptr;
  GlyphNode* m_clearButtonGlyph = nullptr;

  std::string m_value;
  std::string m_placeholder;
  std::size_t m_cursorPos = 0;
  std::size_t m_selectionAnchor = 0;
  std::size_t m_preeditStart = 0;
  std::size_t m_preeditLen = 0;
  std::string m_preeditSelection;
  bool m_preeditBackward = false;
  std::vector<EditSnapshot> m_undoStack;
  std::vector<EditSnapshot> m_redoStack;
  EditCoalesceKind m_lastEditCoalesceKind = EditCoalesceKind::None;
  std::chrono::steady_clock::time_point m_lastUndoRecordTime;
  std::size_t m_typingCoalesceCursorPos = 0;

  std::vector<float> m_stopX;
  std::vector<std::size_t> m_stopByte;
  std::vector<TextCursorStop> m_stopRect;
  // Single-line text only: false when bidi reordering puts some cursor stops out of byte order (any
  // right-to-left run). Multiline and masked text keep it true.
  bool m_stopsInLogicalOrder = true;
  // Per-character screen extents (parallel to m_stopByte minus the last stop), measured only for
  // single-line text whose stops are out of byte order.
  std::vector<TextCharSpan> m_charSpans;
  float m_stopsBuiltForWidth = -1.0F;
  bool m_textMetricsDirty = true;
  float m_cachedLabelY = 0.0F;
  std::string m_labelVisibleSlice;
  std::size_t m_labelVisibleStartByte = 0;
  float m_labelSliceOriginX = 0.0F;
  // Multiline: x of the wrapped label, so its lines land on the cursor stops.
  float m_multilineLabelX = 0.0F;
  std::vector<GlyphNode*> m_passwordGlyphs;
  std::vector<RectNode*> m_selectionLineRects;
  std::vector<Box*> m_underlays;
  // Where the text is drawn. Multiline: m_scrollX and m_scrollY own the position; these are its device-pixel steps.
  float m_scrollOffset = 0.0F;
  float m_scrollOffsetY = 0.0F;
  ScrollMotion m_scrollX; // NoWrap only
  ScrollMotion m_scrollY;
  float m_textTop = 0.0F; // y of the value's first row in the scroll space
  float m_pixelScale = 1.0F;
  Scrollbar* m_scrollbar = nullptr; // from the first setLines() to a multiline mode
  // Sticky caret column for Up/Down runs; negative = unset.
  float m_goalCaretX = -1.0F;
  bool m_cursorBlinkVisible = true;
  bool m_caretShown = true;
  bool m_windowActive = true;
  Timer m_cursorBlinkTimer;
  std::chrono::steady_clock::time_point m_cursorBlinkSince; // the last key, click or focus gain

  std::function<void(const std::string&)> m_onChange;
  std::function<void(const std::string&)> m_onSubmit;
  std::function<bool(std::uint32_t, std::uint32_t)> m_onKeyEvent;
  std::function<void()> m_onFocusLoss;
  std::function<void()> m_onFocusGain;
  bool m_submitOnFocusLoss = false;
  bool m_submitOnEnter = false;
  float m_fontSize = Style::scaledDefault(Style::fontSizeBody);
  float m_controlHeight = Style::scaledDefault(Style::controlHeight);
  float m_horizontalPadding = Style::scaledDefault(Style::spaceMd);
  bool m_clearButtonEnabled = false;
  bool m_passwordMode = false;
  bool m_passwordRevealed = false;
  Lines m_lines = Lines::Single;
  bool m_invalid = false;
  bool m_frameVisible = true;
  bool m_capsule = false;
  bool m_embeddedOnSolidPrimary = false;
  ColorRole m_surfaceRole = ColorRole::Fill2;
  std::optional<Color> m_textOverride;
  std::optional<Color> m_placeholderOverride;
  std::optional<ColorSpec> m_selectionColor;
  float m_surfaceOpacity = 1.0F;
  float m_frameRadius = Tokens::radiusR8;
  bool m_enabled = true;
  TextInputService* m_textInputService = nullptr;
  float m_minLayoutWidth = 0.0F;
  float m_textWidthLimit = 0.0F;
  float m_contentLeadSlack = 0.0F;
  TextAlign m_textAlign = TextAlign::Start;
  MultiClick m_clicks;
  enum class PointerSelectGranularity : std::uint8_t { Character, Word, Line };
  PointerSelectGranularity m_pointerSelectGranularity = PointerSelectGranularity::Character;
  // Bounds of the unit selected on the multi-click that started the drag; motion
  // expands the selection to include the unit under the pointer.
  std::size_t m_pointerSelectPivotStart = 0;
  std::size_t m_pointerSelectPivotEnd = 0;
  Signal<>::ScopedConnection m_paletteConn;
  Signal<>::ScopedConnection m_inputBordersConn;

  // Detects synchronous self-destruction from user callbacks (onSubmit/onKeyEvent
  // can close a dialog that owns this Input). handleKey takes a weak_ptr to it and
  // bails before touching members if the callback tore us down.
  std::shared_ptr<int> m_aliveToken = std::make_shared<int>(0);
};
