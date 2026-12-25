#pragma once

#include "ui/controls/scroll_view.h"

#include <functional>
#include <memory>
#include <string>

class Flex;
class InputArea;
class Label;
class Node;
class Renderer;
struct KeyboardEvent;

namespace settings {

  struct SettingsSheetRequest {
    std::string sheetTitle;
    std::function<void()> removeAction;
    // The builders get the scale to build at: it changes while a sheet is open, so none keeps its own.
    std::function<std::unique_ptr<Node>(float scale)> createLeadingAction;
    std::function<std::unique_ptr<Node>(float scale)> createHeaderAction;
    std::function<void(Flex& sheetBody, float scale)> populateSheetBody;
    // Unscaled, as maxWidth is.
    float minWidth = 640.0F;
    float maxWidth = 820.0F;
    float parentFraction = 0.75F;
    bool fillParentHeight = false;
    // When false, the body is placed directly in the sheet without the outer ScrollView. Use this
    // when the body provides its own scrolling (e.g. a VirtualGridView) — nesting it in the sheet
    // scroll would trap the inner scroller. The body is then responsible for fitting/scrolling.
    bool scrollableBody = true;
    // When set, called instead of close(). Return true to consume (prevent close).
    std::function<bool()> onCloseRequested;
    // Optional keyboard pre-dispatch (e.g. plugin-store grid navigation). Return true to consume.
    std::function<bool(const KeyboardEvent&)> preDispatchKeyboard;
    // Fired when the sheet actually closes (its hosting modal popped), before the sheet body nodes
    // are destroyed. Use it to capture state that outlives the sheet, e.g. scroll position.
    std::function<void()> onClosed;
    // Rulebook 9.10 dialog geometry: fixed 480 wide, padding 12, gap 12, a 40 px header with a title-3 title and a
    // round close button. minWidth, maxWidth and parentFraction then do nothing.
    bool dialog = false;
    // Under the body, outside its scroll view.
    std::function<std::unique_ptr<Node>(float scale)> createFooter;
    // The control that has focus when the sheet opens or rebuilds (the default button).
    std::function<InputArea*()> initialFocusArea;
  };

  // Surface-independent retained content for a Settings editor sheet. Hosts own the surrounding
  // surface or scene layer and provide close/layout/dropdown callbacks.
  class SettingsSheet {
  public:
    void configure(SettingsSheetRequest request);
    // Takes effect at the next build.
    void setScale(float scale) noexcept;
    [[nodiscard]] std::unique_ptr<Node>
    build(std::function<void()> closeAction, std::function<void()> dismissSelectDropdown);
    void clear();

    void requestClose();
    void notifyClosed();
    void setTitle(std::string title);
    void setStatusMessage(std::string message, bool error);
    void clearStatusMessage();

    [[nodiscard]] bool preDispatchKeyboard(const KeyboardEvent& event) const;
    [[nodiscard]] InputArea* initialFocusArea() const;
    [[nodiscard]] bool dialog() const noexcept { return m_dialog; }
    // The next build starts at the top of the body.
    void resetScroll() noexcept { m_scrollState = {}; }
    // `maxHeight`: the most the host gives the sheet's content.
    [[nodiscard]] float naturalHeight(Renderer& renderer, float width, float maxHeight) const;
    void arrange(Renderer& renderer, float width, float height);

    [[nodiscard]] float scale() const noexcept { return m_scale; }
    [[nodiscard]] float minWidth() const noexcept { return m_minWidth; }
    [[nodiscard]] float maxWidth() const noexcept { return m_maxWidth; }
    [[nodiscard]] float parentFraction() const noexcept { return m_parentFraction; }
    [[nodiscard]] bool fillParentHeight() const noexcept { return m_fillParentHeight; }

  private:
    void clearNodePointers();

    float m_scale = 1.0F;
    float m_minWidth = 640.0F;
    float m_maxWidth = 820.0F;
    float m_parentFraction = 0.75F;
    bool m_fillParentHeight = false;
    bool m_scrollableBody = true;
    bool m_dialog = false;
    std::function<std::unique_ptr<Node>(float)> m_createFooter;
    std::function<InputArea*()> m_initialFocusArea;
    Node* m_footer = nullptr;
    std::function<bool()> m_onCloseRequested;
    std::function<bool(const KeyboardEvent&)> m_preDispatchKeyboard;
    std::function<void()> m_onClosed;
    std::string m_title;
    Label* m_titleLabel = nullptr;
    std::string m_statusMessage;
    bool m_statusIsError = false;
    Flex* m_statusBanner = nullptr;
    Label* m_statusLabel = nullptr;
    std::function<void()> m_removeAction;
    std::function<std::unique_ptr<Node>(float)> m_createLeadingAction;
    std::function<std::unique_ptr<Node>(float)> m_createHeaderAction;
    std::function<void(Flex&, float)> m_populateBody;
    std::function<void()> m_closeAction;
    std::function<void()> m_dismissSelectDropdown;

    Flex* m_root = nullptr;
    Flex* m_header = nullptr;
    Flex* m_body = nullptr;
    float m_bodyMinHeight = 0.0F; // as populated
    ScrollView* m_scrollView = nullptr;
    ScrollViewState m_scrollState;
  };

} // namespace settings
