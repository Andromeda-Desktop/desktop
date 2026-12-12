#pragma once

#include "ui/controls/input.h"
#include "ui/text/document.h"

namespace desk::text {
  // Keep the existing shaped, accessible, text-input-v3 field bounded to a window of the document.
  class DocumentInput final : public Input {
  public:
    DocumentInput(std::shared_ptr<Document> document, Selection view, bool readOnly = false);
    void reveal(Selection view, std::optional<Viewport> restore = {});
    [[nodiscard]] Viewport viewport() const { return {m_start,verticalScroll()}; }
    [[nodiscard]] std::string selectedText() const override;
    [[nodiscard]] Selection selection() const;
    [[nodiscard]] std::size_t firstByte() const { return m_start; }
    void onEdit(std::function<void()> callback) { m_changed = std::move(callback); }
    void onCommand(std::function<bool(std::uint32_t, std::uint32_t)> callback) { m_command = std::move(callback); }
    bool history(bool redo);
    bool selectNext();
    // Load the page after (or before) the current one without touching the selection. The next key or edit returns to it.
    bool scrollWindow(bool down);
    void clearMatches() { m_matches.clear(); refreshDecorations(); }
    using Markup = std::function<std::string(std::string_view)>;
    void setMarkup(Markup decorate) { m_markup=std::move(decorate); refreshDecorations(); }
    void refreshMarkup() { refreshDecorations(); }
    void onViewport(std::function<void()> callback) { m_viewport=std::move(callback); }
    [[nodiscard]] std::optional<TextCursorStop> visibleAt(std::size_t byte) const {
      return byte<m_start ? std::nullopt : visibleStop(byte-m_start);
    }
    void textInputApplyEdit(const TextInputEdit& edit) override;

  private:
    std::string displayMarkup(std::string_view text) override;
    std::vector<Selection> m_matches;
    void viewportChanged() override { if (m_viewport) m_viewport(); }
    bool scrollBeyondPage(bool down) override { return scrollWindow(down); }
    void pointerSelectionStarted() override { m_anchor.reset(); m_away.reset(); m_matches.clear(); m_before={}; }
    bool extendPastPage(bool forward) override;
    void returnToSelection();
    std::optional<std::size_t> m_anchor;
    std::optional<Selection> m_away;
    Markup m_markup;
    std::function<void()> m_viewport;
    void changed(std::string_view value);
    bool key(std::uint32_t symbol, std::uint32_t modifiers);
    std::shared_ptr<Document> m_document;
    std::uint64_t m_loaded = 0;
    std::size_t m_start = 0;
    std::string m_page;
    Selection m_before;
    bool m_readOnly;
    std::function<void()> m_changed;
    std::function<bool(std::uint32_t, std::uint32_t)> m_command;
  };
}
