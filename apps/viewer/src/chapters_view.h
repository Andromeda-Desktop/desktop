#pragma once

#include "chapters.h"
#include "helper_client.h"

#include "ui/controls/multi_click.h"
#include "ui/controls/scroll_view.h"

#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

class AppWindow;
class Box;
class Flex;
class Input;
class InputArea;
struct KeyboardEvent;
class Node;
class SelectionList;

namespace viewer {

  // The chapters of a document in the sidebar: a press goes there, and they are named, moved, added and taken away in
  // place. A document without any gets them from its headings.
  class ChaptersView {
  public:
    struct Host {
      AppWindow* window = nullptr;
      std::function<preview::HelperClient*()> helper;
      std::function<std::size_t()> pages;
      // Puts `list` (chapters::bytes) into the document.
      std::function<void(std::vector<std::uint8_t> list, std::function<void(bool made)> done)> change;
      std::function<void(const Chapter& chapter)> go;
      // What a new one would be here: the words that are chosen, or the line at the top of the view, and its place.
      std::function<void(std::function<void(Chapter)>)> here;
      std::function<void(std::string text, bool undo)> toast;
    };
    explicit ChaptersView(Host host);
    ~ChaptersView();
    ChaptersView(const ChaptersView&) = delete;
    ChaptersView& operator=(const ChaptersView&) = delete;

    void ask(); // the document's own, again
    [[nodiscard]] const Chapters& all() const { return m_all; }

    [[nodiscard]] std::unique_ptr<Node> buildList(float width);
    void forgetList();
    void reading(std::size_t page, float down); // what the window shows

    void add();
    void find(bool focus); // makes them from the headings; `focus`: the first one gets the keys
    bool rename(); // the one that is read; false when there is no list or none is
    bool onKey(const KeyboardEvent& event); // of the row that has the keys
    // Esc: a name being typed stays as it was, and a search for headings ends. False when there is neither.
    bool cancel();

  private:
    struct Row {
      std::size_t at = 0;
      Flex* row = nullptr;
      InputArea* area = nullptr;
    };
    struct Drag {
      std::size_t from = 0;
      float x = 0.0F;
      float y = 0.0F;
      bool moving = false;
      std::size_t gap = 0;
      std::uint32_t depth = 0;
    };

    void refresh();
    void fill();
    void fillEmpty(Flex& content);
    [[nodiscard]] std::unique_ptr<Flex> buildRow(std::size_t at, bool folds);
    [[nodiscard]] std::unique_ptr<Flex> buildLine(const char* glyph, std::string text, std::function<void()> run);
    [[nodiscard]] bool parent(std::size_t at) const;
    [[nodiscard]] bool open(std::size_t at) const;
    void fold(std::size_t at, bool open);
    void foldMany(); // a long list begins with its first level
    void showUp(std::size_t at); // opens what it is under
    void select(bool animate);
    void menu(std::size_t at, float sceneX, float sceneY);
    bool key(std::size_t at, std::uint32_t sym, std::uint32_t modifiers);
    void dragTo(float sceneX, float sceneY);
    void drop();

    void rename(std::size_t at);
    void named(const std::string& text);
    void apply(Chapters next, std::optional<std::size_t> focus);
    void findFrom(std::uint32_t page);

    Host m_host;
    Chapters m_all;
    std::uint64_t m_version = 0; // counts what was asked or changed: an older answer says nothing any more
    std::set<std::size_t> m_folded; // by their place in the list

    ScrollView* m_scroll = nullptr;
    SelectionList* m_list = nullptr;
    Box* m_mark = nullptr; // where a dragged one goes
    std::vector<Row> m_rows;
    float m_scrolled = 0.0F;
    float m_width = 0.0F;
    float m_names = 0.0F; // where the names of the first level begin
    MultiClick m_clicks;
    bool m_byKey = false; // the last thing done here was by key: the ring shows
    std::optional<std::size_t> m_focus; // the row that gets the keys when the list is built

    std::size_t m_page = 0;
    float m_down = 0.0F;

    std::optional<std::size_t> m_naming;
    bool m_new = false; // the one being named is not in the document yet
    Input* m_field = nullptr;
    std::optional<Drag> m_drag;
    ScrollView::DragHover m_hover;
    std::optional<std::uint32_t> m_finding; // the pages looked at so far
    bool m_takeKeys = false;
    bool m_nothing = false;                 // looked, and found none
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

} // namespace viewer
