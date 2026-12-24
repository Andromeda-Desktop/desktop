#pragma once

#include "store_parts.h"

#include "ui/controls/scroll_view.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

class Input;
class Node;
class SoftwareUpdateService;

// Where the window is: one page of the store and what it is about.
struct StoreRoute {
  enum class Page : std::uint8_t { Home, New, Place, All, Compare, App, Search, Updates };
  Page page = Page::Home;
  // The place, the task, the app or the words that were typed.
  std::string about;

  bool operator==(const StoreRoute&) const = default;
};

// A page in the window's history, with where the user left it.
struct StoreVisit {
  StoreRoute route;
  ScrollViewState scroll;
  std::size_t shot = 0;     // the screenshot of an app's page
  std::uint32_t rows = 60;  // of a long list
};

// The store's pages (docs: the pictures in the pull request). Each is built whole for the width it gets.
class StorePages {
public:
  struct Actions {
    std::function<void(StoreRoute route)> go;
    std::function<void(const std::string& text)> search; // the field changed
    std::function<void()> rebuild;                       // the visit changed
    std::function<void(const std::string& address)> openLink;
    std::function<void(const StoreApp& app)> remove;     // asks first
    std::function<void(const StoreUpdated& app)> goBack; // asks first
    std::function<SoftwareUpdateService*()> system;      // the updates that are not apps; nullptr without a service
    std::function<void()> openUpdateSettings;
  };

  StorePages(StoreParts& parts, Actions actions) : m_parts(parts), m_actions(std::move(actions)) {}

  // `field` gets the search field of a page that has one of its own.
  [[nodiscard]] std::unique_ptr<Node> build(StoreVisit& visit, float width, float height, Input** field);

private:
  // `width`: of the page's content, inside its padding.
  void home(Flex& page, float width, Input** field);
  void place(Flex& page, const std::string& place, float width);
  void list(Flex& page, StoreVisit& visit, float width);
  void compare(Flex& page, const std::string& task, float width);
  void app(Flex& page, StoreVisit& visit, float width);
  void search(Flex& page, const std::string& text, float width);
  void shelf(Flex& page, const std::string& title, const std::string& note, const std::vector<StoreApp>& apps, float width,
             const std::string& more = {}, std::function<void()> onMore = {});
  void tasks(Flex& page, const std::string& place, std::size_t most, float width);
  void rows(Flex& page, const std::vector<StoreApp>& apps, std::size_t most, float width);
  void title(Flex& page, const std::string& title, const std::string& note);
  [[nodiscard]] std::unique_ptr<Flex> comparedCard(const StoreApp& app, bool first, float width, int lines);
  [[nodiscard]] std::unique_ptr<Flex> appHeader(const StoreApp& app);
  [[nodiscard]] std::unique_ptr<Flex> screenshots(StoreVisit& visit, const StorePage& page, float width);
  [[nodiscard]] std::unique_ptr<Flex> paragraphs(const std::vector<std::string>& lines);
  [[nodiscard]] std::unique_ptr<Flex> source(const StorePage& page);
  [[nodiscard]] std::unique_ptr<Flex> access(const StoreApp& app);
  [[nodiscard]] std::unique_ptr<Flex> facts(const StorePage& page);
  [[nodiscard]] std::unique_ptr<Flex> fact(const std::string& glyph, ColorRole color, const std::string& text);
  [[nodiscard]] std::unique_ptr<Flex> pair(const std::string& name, const std::string& value);
  void updates(Flex& page, float width);
  // One thing that can be updated: what it is, what the new version brings, and at the end the buttons or how far it is.
  struct UpdateRow {
    std::unique_ptr<Node> art;
    std::string name;
    std::string text;
    std::string size;
    std::vector<std::unique_ptr<Node>> buttons;
    std::function<StoreData::State()> state;
    std::function<void()> again;
    std::function<void()> cancel;
    bool warns = false; // the text is something to decide about
    bool done = false;
    bool percent = false; // what runs counts in percent, not in bytes
  };
  [[nodiscard]] std::unique_ptr<Flex> updateRow(UpdateRow row);
  [[nodiscard]] std::unique_ptr<Flex> appUpdate(const StoreUpdate& update, bool done);
  [[nodiscard]] std::unique_ptr<Flex> systemUpdate();
  [[nodiscard]] std::unique_ptr<Flex> lately(const StoreUpdated& app);
  [[nodiscard]] std::unique_ptr<Node> smallButton(const std::string& text, std::function<void()> onClick, const char* glyph = nullptr);
  [[nodiscard]] std::unique_ptr<Node> symbol(const std::string& glyph, ColorRole color = ColorRole::Label1);
  [[nodiscard]] std::unique_ptr<Node> line() const;
  [[nodiscard]] std::unique_ptr<Node> closed(const std::string& glyph, const std::string& title, const std::string& body,
                                             bool again);

  StoreParts& m_parts;
  Actions m_actions;
  // The page of updates is too narrow for everything a row can say.
  bool m_narrow = false;
};
