#pragma once

#include "store_data.h"

#include "ui/palette.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

class Button;
class Flex;
class Label;
class Node;
class Renderer;

// The parts that every page of the store is put together from. They live for one build of the window.
class StoreParts {
public:
  struct Actions {
    std::function<void(const std::string& id)> show;   // the app's page
    std::function<void(const std::string& task)> compare;
    std::function<void(const std::string& id)> launch; // start an installed app
  };

  StoreParts(StoreData& data, Actions actions) : m_data(data), m_actions(std::move(actions)) {}

  // Before a build: the last one's parts are gone.
  void begin(Renderer& renderer, float scale);
  void drop() { m_watches.clear(); }
  // The state of an install moved on: every part that shows it takes it over in place.
  void refresh();

  // `show` runs now and at every refresh with the state of `id`.
  void watch(const std::string& id, std::function<void(const StoreData::State&)> show);
  // The same for something that is not the state of one app.
  void watch(std::function<void()> show);

  // Install, Open, or how far an install is; one width in every state. `primary`: the page's own, a capsule with the
  // size of the download once it is known.
  [[nodiscard]] std::unique_ptr<Button> installButton(const std::string& id, bool primary = false, const std::string& size = {});

  [[nodiscard]] std::unique_ptr<Node> icon(const StoreApp& app, float size);
  // A picture from a file, `side` px on each side; `stand` is the symbol on a plate that stands in for a missing one.
  [[nodiscard]] static std::unique_ptr<Node> picture(Renderer& renderer, const std::string& file, float side, const std::string& stand);
  // The store's own icon.
  [[nodiscard]] static std::unique_ptr<Node> ownIcon(Renderer& renderer, float side);
  // A picture of an app at `address`, w x h; a plain plate until it is here.
  [[nodiscard]] std::unique_ptr<Node> screenshot(const std::string& address, float width, float height, bool whole = false);
  // The first screenshot of an app.
  [[nodiscard]] std::unique_ptr<Node> cover(const std::string& id, float width, float height);

  [[nodiscard]] std::unique_ptr<Flex> heading(const std::string& title, const std::string& note = {},
                                              const std::string& more = {}, std::function<void()> onMore = {});
  // Name over summary with the icon before it and Install after it; the whole row opens the app's page.
  [[nodiscard]] std::unique_ptr<Flex> row(const StoreApp& app, bool line = true);
  // The icon over the name and the summary, with a + on its corner that installs.
  [[nodiscard]] std::unique_ptr<Flex> tile(const StoreApp& app, float width);
  [[nodiscard]] std::unique_ptr<Flex> task(const StoreTask& task);
  // The whole of `flex` acts as one button called `name`, for the pointer, the keyboard and a screen reader. A control
  // inside that has a click of its own sits at z index 2.
  static void pressable(Flex& flex, const std::string& name, ColorRole hover, std::function<void()> onClick);
  // The maker, with the mark of a checked one.
  [[nodiscard]] std::unique_ptr<Flex> maker(const StoreApp& app, float fontSize);

  // Cells side by side in rows of `columns`, `width` wide in all; every cell gets the same width.
  [[nodiscard]] std::unique_ptr<Flex> grid(std::vector<std::unique_ptr<Flex>> cells, std::size_t columns, float width,
                                           float columnGap, float rowGap) const;
  [[nodiscard]] static std::size_t columnsFor(float width, float least, float gap, std::size_t most);

  [[nodiscard]] std::unique_ptr<Label> text(std::string value, float size, ColorRole role, int lines = 1) const;
  [[nodiscard]] std::unique_ptr<Label> strong(std::string value, float size) const;
  // A group of facts on a page: a title, when there is one, and rows on one plate.
  [[nodiscard]] std::unique_ptr<Flex> plate(const std::string& title = {}) const;

  [[nodiscard]] float scale() const noexcept { return m_scale; }
  [[nodiscard]] Renderer& renderer() const noexcept { return *m_renderer; }
  [[nodiscard]] StoreData& data() noexcept { return m_data; }
  [[nodiscard]] const Actions& actions() const noexcept { return m_actions; }
  // The name of a task in the user's language.
  [[nodiscard]] static std::string taskName(const std::string& id);

private:
  StoreData& m_data;
  Actions m_actions;
  Renderer* m_renderer = nullptr;
  float m_scale = 1.0F;
  std::vector<std::function<void()>> m_watches;
};
