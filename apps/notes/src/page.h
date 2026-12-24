#pragma once

#include "notes/attach.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class AppWindow;
class Node;

namespace desk::notes {
  struct LineRef;
}

namespace notes {

  // Takes files for the note and the place in it that were current when it was made, however late they come.
  using Files = std::function<void(std::vector<desk::notes::Attachment>)>;

  // Each file's path below the Notes folder; nullopt when one could not be kept.
  using Copied = std::optional<std::vector<std::filesystem::path>>;

  // Edits for a note in the folder `folder` (absolute), to apply with Store::edit in this order.
  using LateEdits = std::function<std::vector<desk::notes::LineEdit>(const std::filesystem::path& folder)>;

  struct PageEvents {
    std::function<void()> edited; // the text changed by the user; read body() when you save
    std::function<void(const std::string& uri)> openLink;
    // desk::notes::attach for each, on a worker; `done` on the UI thread.
    std::function<void(std::vector<desk::notes::Attachment>, std::function<void(Copied)> done)> copy;
    // Files were copied after their note left the page: call `edits` with the folder that note is in now.
    std::function<void(std::uint64_t note, LateEdits edits)> change;
    std::function<void(Files)> pickPictures; // the picture tool
    std::function<void(Files)> pastePicture; // the paste key, with no text on the clipboard
    // The window the page is in, whose popover shows the time panel; null once that window is gone.
    std::function<AppWindow*()> window;
  };

  struct PageState;

  // The writing column of one note: title, text, check lines, marks, time chips, pictures, links. Raw Markdown in, raw
  // Markdown out.
  class Page {
  public:
    Page(std::filesystem::path notesFolder, PageEvents events);
    ~Page();
    // The scene, once per window build.
    std::unique_ptr<Node> build(float width, float height);
    void resize(float width, float height);
    // The window's ui scale; 1 until set.
    void setScale(float scale);
    // The desktop's clock, 12 or 24 hours; 24 until set.
    void setClock(bool hour24);
    // Whether the desktop reminds of a line's time, which the time panel says; off until set.
    void setReminds(bool reminds);
    // The page in the small window (rulebook 9.17): narrow margins, a smaller title, no tool bar.
    void setSmall(bool small);
    // Scrolls to that line, a third from the top, and puts the caret at its end. A line that moved or changed is the
    // nearest one with the same text, else the top.
    void reveal(const desk::notes::LineRef& line);
    // Puts the caret at the end of the note and scrolls to it.
    void toEnd();
    // Another note: new undo history, scroll to top. `folder`: the note's own, where relative targets resolve. `note`
    // names it in change(): one id per note for as long as the window runs.
    void show(std::string body, std::filesystem::path folder, bool editable, std::uint64_t note);
    // The note `other` shows, as one document with it: a change in either is in both at once, with one undo history.
    // Each page keeps its own caret, selection and scroll. edited() comes only from the page the user typed in. Ends
    // with show() on this page; other keeps the document.
    void share(const Page& other);
    // Same note, new text from outside or from a merge: no undo step (Document::adopt). Caret, selection, scroll and a
    // composition stay with their text.
    void adopt(std::string body);
    // The shown note now lies in `folder`; its targets resolve there.
    void moved(std::filesystem::path folder);
    // How many bytes the body may take.
    void setRoom(std::size_t bytes);
    // The day may have changed: the times are read again.
    void refresh();
    [[nodiscard]] std::string body() const;
    void focus();
    // Whether a drop at a point of the scene lands on the page and the note takes it.
    [[nodiscard]] bool takesFiles(float sceneX, float sceneY) const;
    // Where files dropped there go; empty when takesFiles() is false.
    [[nodiscard]] Files filesAt(float sceneX, float sceneY);
    // Files are dragged over that point: the caret shows where they would go, and none when takesFiles() is false.
    void dragAt(float sceneX, float sceneY);
    // The drag left, was dropped or was cancelled.
    void dragEnded();

  private:
    std::shared_ptr<PageState> m_state;
  };

} // namespace notes
