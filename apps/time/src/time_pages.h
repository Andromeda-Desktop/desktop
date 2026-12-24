#pragma once

#include "time_data.h"
#include "ui/controls/scroll_view.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

class Flex;
class Input;
class Label;
class Node;

// Today and World clocks (the pictures are in the pull request). A page is
// built whole for the width it gets.
class TimePages {
public:
  struct Actions {
    std::function<void(std::chrono::local_days day)> show;
    std::function<void(const std::string& typed)> typed; // the field changed
    std::function<bool(std::uint32_t sym, std::uint32_t modifiers)> fieldKey;
    std::function<void()> add; // what the field says
    std::function<void()> undo;
    std::function<void(const std::string& url)> open;
    std::function<void(time_rules::Span hour)> plan; // an event in the hour that was found
    std::function<void()> addCity;
    std::function<void(std::size_t city)> editCity; // 0: where the user is
    std::function<void()> changed;                  // a part changed in place
  };

  // The line under what was typed: when it would be, or what was just added.
  struct Field {
    std::string typed;
    std::string says;
    bool good = false; // Return adds it
    bool undo = false;
  };

  TimePages(TimeData& data, Actions actions) : m_data(data), m_actions(std::move(actions)) {}

  // Both take the content's size in px.
  [[nodiscard]] std::unique_ptr<Node>
  today(std::chrono::local_days day, const Field& shown, Input** input, float width, float height, float scale);
  [[nodiscard]] std::unique_ptr<Node> world(float width, float height, float scale);
  // Shows what `field` says without a rebuild.
  void setField(const Field& field);

  // The hour that the user picked on the ruler; nullopt: the best one of the
  // day.
  std::optional<time_rules::Span> hour;

private:
  [[nodiscard]] std::unique_ptr<Node>
  scrolled(std::unique_ptr<Flex> page, ScrollViewState& state, float width, float height) const;
  [[nodiscard]] float inner(float width) const;
  [[nodiscard]] std::unique_ptr<Flex>
  title(const std::string& title, const std::string& note, std::unique_ptr<Node> end) const;
  [[nodiscard]] std::unique_ptr<Node> field(const Field& shown, Input** input);
  [[nodiscard]] std::unique_ptr<Node> timeline(std::chrono::local_days day, float width);
  [[nodiscard]] std::unique_ptr<Flex> plans(std::chrono::local_days day);
  [[nodiscard]] std::unique_ptr<Flex> dayAfter(std::chrono::local_days day);
  [[nodiscard]] std::unique_ptr<Flex> closed() const;
  [[nodiscard]] std::string noteOf(const TimeEvent& event) const;

  TimeData& m_data;
  Actions m_actions;
  float m_scale = 1.0F;
  ScrollViewState m_todayScroll;
  ScrollViewState m_worldScroll;
  Label* m_fieldSays = nullptr;
  Node* m_fieldKey = nullptr;
  Node* m_fieldUndo = nullptr;
};
