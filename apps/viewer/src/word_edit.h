#pragma once

#include "annotations.h"
#include "core/timer_manager.h"
#include "document_model.h"
#include "helper_client.h"
#include "ui/controls/multi_click.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class AppWindow;
class Box;
class Node;
struct KeyboardEvent;

namespace viewer {

  // Writing in a Word file. The helper holds the document, the caret and what is selected; this side takes the pointer and
  // the keys, and draws the caret over the pages. Places are points of the page as it shows.
  class WordEdit {
  public:
    // How the text at the caret looks.
    struct Looks {
      bool bold = false;
      bool italic = false;
      bool under = false;
      bool struck = false;
      int raised = 0; // 1 above the line, 2 below it
      int align = 0;  // 0 left, 1 in the middle, 2 right, 3 both
      float size = 0.0F; // in points; 0 where it differs
      std::optional<std::uint32_t> color;
      std::string font;
      std::string style;
      bool operator==(const Looks&) const = default;
    };
    struct Host {
      AppWindow* window = nullptr;
      std::function<preview::HelperClient*()> helper; // of the document
      std::function<float()> zoom;                    // px of a point
      std::function<RectF(std::size_t page, const RectF&)> fromFile;
      std::function<annot::Point(std::size_t page, annot::Point)> toFile;
      std::function<void(preview::HelperMsg msg, std::vector<std::uint8_t> body, std::function<void()> refused)> change;
      std::function<bool()> saved;                         // the file holds all there is
      std::function<void(bool again)> history;             // undo and redo
      std::function<void(std::size_t page, const RectF&)> reveal; // scrolls when it is out of view
      std::function<bool(std::size_t page, annot::Point at)> follow; // a link there
      std::function<void()> looks;                         // they changed
      std::function<bool(std::size_t page)> coming;        // its new picture is not there yet
    };
    explicit WordEdit(Host host);
    ~WordEdit();
    WordEdit(const WordEdit&) = delete;
    WordEdit& operator=(const WordEdit&) = delete;

    void press(std::size_t page, annot::Point at, bool pressed, std::uint32_t time, bool shift, bool ctrl);
    void motion(std::size_t page, annot::Point at);
    [[nodiscard]] bool selecting() const { return m_selecting; }
    [[nodiscard]] bool selected() const { return !m_boxes.empty(); }
    [[nodiscard]] bool covers(std::size_t page, annot::Point at) const; // what is selected is there
    [[nodiscard]] bool writable() const { return m_writable; }
    void changed(); // the document did, in whatever way
    void goOn();    // where the last change ended: the helper is another one than before
    void begin();   // the file is open: what is typed goes to its start until a press puts the caret elsewhere
    void arrived(); // a page shows its new picture

    void selectAll();
    void copy(bool cut = false);
    void paste();
    void erase();
    void pageBreak();
    // What is selected looks so from now on, or what is typed next. As `look` in andromeda-preview/helper/src/word.rs
    // reads it: a letter and its value.
    void look(const std::string& what);
    [[nodiscard]] const Looks& looks() const { return m_looks; }
    [[nodiscard]] bool known() const { return !m_place.empty(); } // where the caret is, and with it how the text looks

    void build(std::size_t page, Node& sheet); // into a page that was built
    void forget();                             // the pages are gone
    void focus();
    [[nodiscard]] bool onKey(const KeyboardEvent& event); // while the pages are not there

  private:
    class Keys;
    struct Act {
      preview::HelperMsg msg;
      std::vector<std::uint8_t> payload;
      std::string looks; // of a change
      std::string text;
    };

    void act(Act act);
    void move(std::uint32_t key, bool extend);
    void change(std::uint32_t what, std::uint32_t which = 0, std::string looks = {}, std::string text = {});
    void type(std::string text);
    void next();
    void ask(const Act& act);
    void take(const preview::HelperReply& reply, bool follow);
    void key(std::uint32_t sym, std::uint32_t utf32, std::uint32_t modifiers, bool preedit);
    void blink(bool rest);
    void paint(std::size_t page);
    void paintAll();

    Host m_host;
    std::deque<Act> m_acts; // that wait for the one under way
    bool m_moving = false;  // the caret is on its way to another place
    bool m_moved = true;    // it was put somewhere since the last change
    std::string m_place;    // where it is, for the helper
    std::optional<std::size_t> m_page;
    RectF m_at{}; // the caret
    std::vector<std::pair<std::size_t, RectF>> m_boxes; // of what is selected
    Looks m_looks;
    std::vector<std::string> m_next; // looks for what is typed next
    std::string m_preedit;
    bool m_selecting = false;
    bool m_writable = false;
    bool m_due = false;    // the caret and what is selected move together with the letters
    bool m_dueShow = false; // and the view goes along then
    MultiClick m_clicks;
    std::vector<Node*> m_layers; // on the sheets, by page
    Box* m_caret = nullptr;
    Timer m_blink;
    bool m_caretShown = true;
    bool m_focused = false;
    std::unique_ptr<Keys> m_keys;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

} // namespace viewer
