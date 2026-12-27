#pragma once

#include "helper_client.h"
#include "remarks.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class AppWindow;
class Flex;
class Input;
class Node;
class Renderer;
class ScrollView;

namespace viewer {

  // The day something was written: today, yesterday, a day of this week or a date.
  [[nodiscard]] std::string dayText(std::int64_t time);

  // What people say to each other on a document: the list of its marks in the sidebar, and the card beside a mark with its
  // words, the answers and a field for another one.
  class NotesView {
  public:
    struct Host {
      AppWindow* window = nullptr;
      std::function<preview::HelperClient*()> helper;
      // Changes the document; `name` goes along as the payload.
      std::function<void(preview::HelperMsg msg, std::vector<std::uint8_t> body, std::string name)> change;
      std::function<void(std::uint32_t id)> remove;
      std::function<void(const Remark& remark)> show; // goes to a mark and opens its card
      std::function<void()> told;                     // the marks were read: the sidebar may have a list now
      std::function<void()> card;                     // draws the open card again
      std::function<std::string()> author;
      std::function<void(std::string name)> setAuthor;
    };
    explicit NotesView(Host host);
    ~NotesView();
    NotesView(const NotesView&) = delete;
    NotesView& operator=(const NotesView&) = delete;

    // `look`: only when a look at the pages finds a mark, for a document that was just opened.
    void ask(bool look);
    void changed(); // the document is another one now
    [[nodiscard]] const Remark* find(std::uint32_t id) const;
    // Runs `then` with the mark `id` as it is now, null when it says nothing and nobody could answer it.
    void with(std::uint32_t id, std::function<void(const Remark*)> then);

    [[nodiscard]] std::unique_ptr<Node> buildList(float width);
    void forgetList();
    void select(std::uint32_t id); // the mark whose card is open; 0: none

    // The card's words, no higher than `most`; it takes the keys when `focus`.
    [[nodiscard]] std::unique_ptr<Flex> buildCard(Renderer& renderer, const Remark& remark, float width, float most);
    void openCard(bool focus); // a new one: nothing is typed yet
    void forgetCard();
    void focusCard(); // after its layout
    [[nodiscard]] bool typing() const;
    [[nodiscard]] std::string author() const { return m_host.author(); }
    void finish(const Remark& remark, bool done);
    // Esc: the words being changed stay as they were. False when none are.
    bool cancel();

  private:
    [[nodiscard]] std::unique_ptr<Node> buildRow(const Remark& remark, float width);
    [[nodiscard]] std::unique_ptr<Node> buildSaid(const Remark& remark, std::uint32_t id, const std::string& author,
                                                  const std::optional<std::int64_t>& time, const std::string& text, float width);
    void fillList();
    void refreshList();
    void send(const Remark& remark, const std::string& text);

    Host m_host;
    std::vector<Remark> m_remarks;
    bool m_known = false;  // read at least once
    bool m_stale = true;
    bool m_asking = false;
    std::vector<std::pair<std::uint32_t, std::function<void(const Remark*)>>> m_waiting;
    std::uint32_t m_selected = 0;
    bool m_showDone = false;
    bool m_naming = false; // the name is being typed

    ScrollView* m_scroll = nullptr;
    float m_scrolled = 0.0F;
    float m_width = 0.0F;

    std::string m_draft;                    // an answer that is not sent
    std::optional<std::uint32_t> m_editing; // the mark or answer whose words are being changed
    std::string m_edited;
    bool m_focus = false;
    Input* m_field = nullptr;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

} // namespace viewer
