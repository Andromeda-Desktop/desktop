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
#include <string_view>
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
    // A style for paragraphs, and how its text looks.
    struct Style {
      std::string id;
      std::string name;
      std::string font;
      float size = 0.0F;
      bool bold = false;
      bool italic = false;
      bool under = false;
      std::optional<std::uint32_t> color;
    };
    // How words are looked for.
    struct Seek {
      bool letterCase = false; // small and large letters differ
      bool whole = false;      // whole words
    };
    struct Host {
      AppWindow* window = nullptr;
      std::function<preview::HelperClient*()> helper; // of the document
      std::function<float()> zoom;                    // px of a point
      std::function<RectF(std::size_t page, const RectF&)> fromFile;
      std::function<annot::Point(std::size_t page, annot::Point)> toFile;
      std::function<void(preview::HelperMsg msg, std::vector<std::uint8_t> body, std::function<void(std::uint32_t)> done, std::function<void()> refused)> change;
      std::function<bool()> newStep;                       // for the next change: a file holds all there is before it
      std::function<void(bool again)> history;             // undo and redo
      std::function<void(std::size_t page, const RectF&)> reveal; // scrolls when it is out of view
      std::function<bool(std::size_t page, annot::Point at)> follow; // a link there
      std::function<void()> looks;                         // they changed
      std::function<void()> settled;                       // what waited is on its way
      std::function<void()> styles;                        // they are known now
      std::function<void()> counted;                       // the words are
      std::function<void()> painter;                       // takes up the look at the caret, or puts it down
      std::function<void()> chosen;                        // the pointer let go of what it selected
      std::function<bool(std::size_t page)> coming;        // its new picture is not there yet
    };
    explicit WordEdit(Host host);
    ~WordEdit();
    WordEdit(const WordEdit&) = delete;
    WordEdit& operator=(const WordEdit&) = delete;

    void press(std::size_t page, annot::Point at, bool pressed, std::uint32_t time, bool shift, bool ctrl);
    void motion(std::size_t page, annot::Point at);
    void selectWord() { pressThere(2); } // the one that was pressed
    // Changes that are not with the helper yet; Host::settled says when they are.
    [[nodiscard]] bool waiting() const;
    void then(std::function<void()> run); // once what waits now is with the helper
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
    // Several at once, in one step.
    void dress(std::vector<std::string> looks);
    void recase(std::uint32_t how); // as kPenCase has it
    void insert(std::string text) { type(std::move(text)); }
    // Selects the next place that says so; how many there are and which one it is, from 1, or 0 and 0.
    void seek(const std::string& what, Seek how, bool back, std::function<void(std::uint32_t all, std::uint32_t at)> found);
    // Everywhere, in one step; how often.
    void replaceAll(const std::string& what, const std::string& with, Seek how, std::function<void(std::uint32_t)> done);
    [[nodiscard]] const std::vector<Style>& styles() const { return m_styles; }
    [[nodiscard]] std::optional<std::pair<std::uint32_t, std::uint32_t>> words() const { return m_words; } // and letters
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
      std::function<void(std::uint32_t)> done = {};                 // of a change
      std::function<void(std::uint32_t, std::uint32_t)> found = {}; // of a search
      std::function<void()> run = {};                               // instead of a request
    };

    void act(Act act);
    void move(std::uint32_t key, bool extend);
    void change(std::uint32_t what, std::uint32_t which = 0, std::string looks = {}, std::string text = {});
    void type(std::string text);
    void next();
    void ask(const Act& act);
    void take(const preview::HelperReply& reply, bool follow);
    void askStyles();
    void pressThere(std::uint32_t how);
    void count();
    void askText(std::uint32_t what, std::function<void(std::string_view)> said);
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
    std::pair<std::size_t, annot::Point> m_pressed; // in the file
    bool m_held = false; // the button is down since a press here
    bool m_writable = false;
    bool m_due = false;    // the caret and what is selected move together with the letters
    bool m_dueShow = false; // and the view goes along then
    MultiClick m_clicks;
    std::vector<Style> m_styles;
    std::optional<std::pair<std::uint32_t, std::uint32_t>> m_words;
    Timer m_count;
    std::vector<Node*> m_layers; // on the sheets, by page
    Box* m_caret = nullptr;
    Timer m_blink;
    bool m_caretShown = true;
    bool m_focused = false;
    std::unique_ptr<Keys> m_keys;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

} // namespace viewer
