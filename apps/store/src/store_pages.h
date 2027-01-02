#pragma once

#include "store_parts.h"

#include "ui/controls/scroll_view.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

class Input;
class Label;
class Node;
class SoftwareUpdateService;

// Where the window is: one page of the store and what it is about.
struct StoreRoute {
  enum class Page : std::uint8_t { Home, New, Place, All, Compare, App, Search, Updates, Yours, Listed, Sets, Origins, Reviews };
  Page page = Page::Home;
  // The place, the task, the app, the words that were typed or the file that was read.
  std::string about;

  bool operator==(const StoreRoute&) const = default;
};

// A page in the window's history, with where the user left it.
struct StoreVisit {
  StoreRoute route;
  ScrollViewState scroll;
  std::size_t shot = 0;     // the screenshot of an app's page
  std::size_t made = 0;     // a search's apps: all, for Linux, for Android
  std::uint32_t rows = 60;  // of a long list
  // Your apps: what is ticked, and how the table stands.
  std::set<std::string> chosen;
  bool unopened = false; // only the ones nobody opens
  std::string sort = "name";
  bool keepFiles = true;
  // Sets: the ones somebody took off, as "set/app".
  std::set<std::string> left;
  // The apps of a file, by id and name.
  std::vector<std::pair<std::string, std::string>> listed;
};

// A review on its way.
struct StoreDraft {
  StoreApp app;
  std::uint32_t stars = 0;
  std::string title;
  std::string text;
  std::string who;
  bool sending = false;
  std::string failed; // why the last try did not work
};

struct StoreForm {
  std::function<void()> changed; // the form's parts changed in place
  std::function<void()> send;
  std::function<void()> cancel;
};

// The store's pages (docs: the pictures in the pull request). Each is built whole for the width it gets.
class StorePages {
public:
  struct Actions {
    std::function<void(StoreRoute route)> go;
    std::function<void(const std::string& text)> search; // the field changed
    std::function<void()> rebuild;                       // the visit changed
    std::function<void(const std::string& address)> openLink;
    std::function<void(const std::vector<std::string>& ids, bool ownFiles)> remove; // offers to undo it
    std::function<void()> saveApps;                      // your apps as a file
    std::function<void()> bringApps;                     // the apps of a file
    std::function<void()> pasteCatalogue;                // adds the one whose link was copied
    std::function<void(const StoreUpdated& app)> goBack; // asks first
    std::function<void(const StoreApp& app, Node& button)> pickSource; // sourcePicker under the button
    std::function<void(const StoreApp& app)> write;      // a review
    std::function<void(const std::string& id)> takeBack; // the review from here
    std::function<SoftwareUpdateService*()> system;      // the updates that are not apps; nullptr without a service
    std::function<void()> openUpdateSettings;
    std::function<void()> openAndroidSettings;
    std::function<void(const std::function<void()>& change)> inPlace; // changes parts of the page that shows
  };

  StorePages(StoreParts& parts, Actions actions) : m_parts(parts), m_actions(std::move(actions)) {}

  // `field` gets the search field of a page that has one of its own.
  [[nodiscard]] std::unique_ptr<Flex> build(StoreVisit& visit, float width, float height, Input** field);
  // What the page asks for only as it comes near the view; after each layout and scroll.
  void lookAhead() {
    if (m_lookAhead) {
      m_lookAhead();
    }
  }

  // The places an app can come from, side by side with what each means, to choose one. `close` runs after a choice.
  static constexpr float kPicker = 420.0F;
  [[nodiscard]] std::unique_ptr<Flex> sourcePicker(const StoreApp& app, float scale, std::function<void()> close);
  [[nodiscard]] static float sourcePickerHeight(std::size_t places);

  // The form for a review; `draft` keeps what is typed when the window is built again.
  [[nodiscard]] std::unique_ptr<Node> reviewForm(const std::shared_ptr<StoreDraft>& draft, float scale, StoreForm actions);

private:
  static constexpr float kPlace = 60.0F;
  [[nodiscard]] static std::string sourceName(const StoreSource& source);
  // `width`: of the page's content, inside its padding.
  void home(Flex& page, float width, Input** field);
  void place(Flex& page, const std::string& place, float width);
  // New releases and a place's All; `width` as above, `padding`: the page's own around it.
  [[nodiscard]] std::unique_ptr<Node> list(StoreVisit& visit, float width, float padding);
  // A place's shelf on Home. Its apps are asked for when it comes near the view; its room is there from the start.
  struct PlaceShelf {
    std::string place;
    Node* box = nullptr;
    Flex* tiles = nullptr;
    std::size_t columns = 1;
    float width = 0.0F;
    bool asked = false;
  };
  void placeShelf(Flex& page, const std::string& place, float width);
  void askShelf(std::size_t at);
  void fillShelf(const PlaceShelf& shelf, const std::vector<StoreApp>& apps);
  void askShelvesNear(ScrollView& view);
  void offerFacts(const std::string& id, Label& download, Label& touches);
  void compare(Flex& page, const std::string& task, float width);
  void app(Flex& page, StoreVisit& visit, float width);
  void fromFile(Flex& page, const StoreInstalled& here, float width);
  void search(Flex& page, StoreVisit& visit, float width);
  void shelf(Flex& page, const std::string& title, const std::string& note, const std::vector<StoreApp>& apps, float width,
             const std::string& more = {}, std::function<void()> onMore = {});
  void tasks(Flex& page, const std::string& place, std::size_t most, float width);
  void rows(Flex& page, const std::vector<StoreApp>& apps, std::size_t most, float width);
  // The note's label, when there is a note.
  Label* title(Flex& page, const std::string& title, const std::string& note);
  [[nodiscard]] std::unique_ptr<Flex> comparedCard(const StoreApp& app, bool first, float width, int lines);
  [[nodiscard]] std::unique_ptr<Flex> appHeader(const StoreApp& app, bool wide);
  [[nodiscard]] std::unique_ptr<Flex> screenshots(StoreVisit& visit, const StorePage& page, float width);
  [[nodiscard]] std::unique_ptr<Flex> paragraphs(const std::vector<std::string>& lines);
  [[nodiscard]] std::unique_ptr<Flex> source(const StorePage& page);
  [[nodiscard]] std::unique_ptr<Flex> access(const StoreApp& app);
  [[nodiscard]] std::unique_ptr<Flex> facts(const StorePage& page);
  [[nodiscard]] std::unique_ptr<Flex> fact(const std::string& glyph, ColorRole color, const std::string& text);
  [[nodiscard]] std::unique_ptr<Flex> pair(const std::string& name, const std::string& value, Label** shown = nullptr);
  // What others make of an app: a line in its header, a part of its page, and a page with every review.
  [[nodiscard]] std::unique_ptr<Flex> standing(const StoreApp& app, bool wide);
  void onPhone(Flex& page, const StoreData::OnPhone& found, float width);
  void ratings(Flex& page, const StoreApp& app, float width);
  void reviews(Flex& page, const std::string& id, float width);
  [[nodiscard]] std::unique_ptr<Flex> askOpinions(bool refused, float width);
  [[nodiscard]] std::unique_ptr<Flex> score(const StoreRatings& ratings);
  [[nodiscard]] std::unique_ptr<Flex> stars(double value, float size);
  [[nodiscard]] std::unique_ptr<Flex> review(const std::string& id, const StoreReview& review, int lines, float width);
  [[nodiscard]] bool mayWrite(const std::string& id);
  void yours(Flex& page, StoreVisit& visit, float width);
  void listed(Flex& page, const StoreVisit& visit, float width);
  void sets(Flex& page, StoreVisit& visit, float width);
  void origins(Flex& page, float width);
  [[nodiscard]] std::unique_ptr<Flex> set(StoreVisit& visit, const StoreSet& set, float width);
  [[nodiscard]] std::unique_ptr<Flex> member(StoreVisit& visit, const std::string& set, const StoreApp& app, float width);
  // What to do with the ticked apps, over the lower edge of the page.
  [[nodiscard]] std::unique_ptr<Node> chosenBar(StoreVisit& visit, float width, float height);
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
  [[nodiscard]] std::unique_ptr<Flex> systemRestart();
  [[nodiscard]] std::unique_ptr<Flex> systemUpdate();
  [[nodiscard]] std::unique_ptr<Flex> lately(const StoreUpdated& app);
  [[nodiscard]] std::unique_ptr<Node> smallButton(const std::string& text, std::function<void()> onClick, const char* glyph = nullptr);
  [[nodiscard]] std::unique_ptr<Node> symbol(const std::string& glyph, ColorRole color = ColorRole::Label1);
  [[nodiscard]] std::unique_ptr<Node> line() const;
  [[nodiscard]] std::unique_ptr<Flex> closed(const std::string& glyph, const std::string& title, const std::string& body,
                                             bool again);

  StoreParts& m_parts;
  Actions m_actions;
  // The page of updates is too narrow for everything a row can say.
  bool m_narrow = false;
  // Of the page that shows.
  std::function<void()> m_lookAhead;
  std::vector<PlaceShelf> m_shelves;
};
