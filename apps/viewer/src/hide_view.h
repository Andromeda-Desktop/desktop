#pragma once

#include "helper_client.h"
#include "hide_list.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class AppLoop;
class AppWindow;
class Checkbox;
class Flex;
class Label;
class Node;
class ScrollView;
class SelectionList;
struct ColorSpec;
namespace desk {
  class FileChooser;
}

namespace viewer {

  // Hide: what the document says that people hide, the places someone picks on its pages, and the copy without them. The
  // document itself stays as it is. A helper of its own makes the copy and reads it back; one that still says a hidden
  // word is not kept.
  class HideView {
  public:
    struct Host {
      AppLoop* loop = nullptr;
      AppWindow* window = nullptr;
      std::function<preview::HelperClient*()> helper; // of the document
      std::function<std::size_t()> pages;
      std::function<RectF(std::size_t page, const RectF& area)> shown; // an area of the file as the page shows
      std::function<void()> marks;                                     // draws them again
      std::function<void()> list; // shows or puts away what it found
      std::function<void()> bars;
      std::function<void()> sidebar;
      std::function<void(std::size_t page, const RectF& shown)> reveal;
      std::function<void(std::string text, std::string action, std::function<void()> run)> toast;
      // Gives the document with all its changes, not locked; null when that failed.
      std::function<void(std::function<void(std::shared_ptr<preview::SharedFd>)>)> document;
      std::function<desk::FileChooser*()> chooser;
      std::function<void(const std::filesystem::path&)> open; // the copy, beside the document
      std::filesystem::path path;
    };
    explicit HideView(Host host);
    ~HideView();
    HideView(const HideView&) = delete;
    HideView& operator=(const HideView&) = delete;

    void start();   // looks through the document when that is still to do
    void stop();    // another word is in hand: what was picked stays
    void changed(); // the document is another one now
    [[nodiscard]] std::unique_ptr<Node> buildSidebar(float width);
    void forgetSidebar();
    void addTools(Flex& bar, bool wide);
    void draw(Node& layer, std::size_t page, float zoom, const ColorSpec& ink) const;

    // In points of the file.
    [[nodiscard]] bool over(std::size_t page, float x, float y) const { return m_list.at(page, x, y).has_value(); }
    void hover(std::size_t page, float x, float y);
    void leave();
    bool press(std::size_t page, float x, float y); // on a place: it goes, or shows again
    void addWords(std::size_t page, std::vector<RectF> areas, const std::string& text);
    void addPart(std::size_t page, const RectF& area);
    void type(const std::string& text); // in the search field: how often the words are there
    void take(const std::string& text); // hides them everywhere
    void hideForGood();
    [[nodiscard]] bool working() const noexcept { return m_working; }
    [[nodiscard]] bool picked() const { return !m_list.boxes().empty(); } // places someone chose to hide

  private:
    struct Ask {
      std::size_t page = 0;
      std::vector<std::string> words; // none: the kinds the helper knows
    };
    void look(std::vector<std::string> words); // on every page
    void next();
    void refresh(bool rows); // the places changed; `rows`: the list too
    void walk(std::size_t row); // to its next place
    [[nodiscard]] std::unique_ptr<Node> buildList(float width);
    // `on` unset: it always goes.
    [[nodiscard]] std::unique_ptr<Node> buildRow(const std::string& name, const std::string& about, float width, std::optional<bool> on,
                                                 std::function<void(bool)> tick = {}, std::function<void()> press = {}, bool current = false) const;
    [[nodiscard]] std::string title(const HideRow& row) const;
    [[nodiscard]] std::string places(const HideRow& row) const;
    void askDetails();
    void write(const std::filesystem::path& target);
    void ended(const std::filesystem::path& target, const preview::HelperMsg& told);
    void failed(const std::string& why);
    void dropHelper();

    Host m_host;
    HideList m_list;
    std::vector<Ask> m_asks; // the last one is next
    bool m_asking = false;
    bool m_looked = false;
    bool m_stale = false;
    std::size_t m_pictures = 0; // pages that are pictures: words in them are not found
    std::vector<std::string> m_names; // to look for once the whole document told them
    std::string m_typed;
    std::optional<HideList::At> m_hover;
    std::optional<HideList::At> m_current; // the place the list walked to
    bool m_clean = true;
    std::optional<std::uint32_t> m_details; // kHidden* of the document, once known
    std::unique_ptr<preview::HelperClient> m_helper; // makes the copy
    std::uint64_t m_generation = 0;
    std::uint64_t m_scan = 0;
    bool m_working = false;

    Node* m_side = nullptr;
    ScrollView* m_scroll = nullptr;
    float m_scrolled = 0.0F;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

} // namespace viewer
