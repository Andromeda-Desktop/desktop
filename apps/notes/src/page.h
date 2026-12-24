#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <string>

class Label;
class Node;

namespace notes {

  struct PageEvents {
    std::function<void()> edited; // the text changed by the user; read body() when you save
    std::function<void(const std::string& uri)> openLink;
  };

  // The writing column of one note: title, text, check lines, marks, time chips, pictures. Raw Markdown in, raw
  // Markdown out.
  class Page {
  public:
    explicit Page(PageEvents events);
    ~Page();
    // The scene, once per window build. `folder`: where relative picture targets resolve.
    std::unique_ptr<Node> build(float width, float height);
    void resize(float width, float height);
    void show(std::string body, std::filesystem::path folder, bool editable); // another note: new undo history, scroll to top
    void adopt(std::string body); // same note, new text from a merge: keeps caret, selection, scroll and undo where possible
    [[nodiscard]] std::string body() const;
    void focus();

  private:
    PageEvents m_events;
    std::string m_body;
    Label* m_label = nullptr;
  };

} // namespace notes
