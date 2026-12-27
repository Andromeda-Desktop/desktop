#pragma once

#include "helper_client.h"
#include "page_extras.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class AppLoop;
class AppWindow;
class Button;
class Label;
class Node;
class ProgressBar;

namespace viewer {

  // One job done to many PDFs: copies of them, smaller, numbered, with a watermark, locked or without what they tell
  // about who made them, together in a new folder. The files stay as they are.
  class ManyCopies {
  public:
    struct Item {
      std::string name; // of its file
      std::filesystem::path path;
      bool sealed = false;
      bool unlocked = false; // opened with its password
      // Gives the open document with its changes, not locked; null when that failed. Empty: it is read from the path.
      std::function<void(std::function<void(std::shared_ptr<preview::SharedFd>)>)> copy;
    };
    struct Host {
      AppLoop* loop = nullptr;
      AppWindow* window = nullptr;
      std::function<std::vector<Item>()> items;
      std::function<const Node*()> anchor;
      std::function<void(std::string text, std::string action, std::function<void()> run)> toast;
    };

    explicit ManyCopies(Host host);
    ~ManyCopies();
    ManyCopies(const ManyCopies&) = delete;
    ManyCopies& operator=(const ManyCopies&) = delete;

    void open(); // the choices, or how far it is
    [[nodiscard]] bool working() const noexcept { return m_run != nullptr; }

  private:
    struct Choices {
      bool smaller = false;
      int sharp = 50;
      bool number = false;
      PageNumbers numbers; // its one line is the number
      bool goOn = false; // the next file goes on where the last one ended
      bool name = false; // the file's, at the top
      bool date = false; // beside it
      bool mark = false;
      std::string words;
      bool lock = false;
      std::string password;
      bool clean = false;
    };
    struct Left {
      std::string name;
      bool locked = false;
    };
    class Run;

    [[nodiscard]] bool details(bool Choices::* what) const; // whether those of this one show
    [[nodiscard]] bool ready() const; // something is chosen, and nothing is missing
    [[nodiscard]] std::unique_ptr<Node> build(float s);
    [[nodiscard]] std::unique_ptr<Node> buildChoices(float s);
    [[nodiscard]] std::unique_ptr<Node> buildWork(float s);
    [[nodiscard]] std::unique_ptr<Node> buildLeft(float s);
    [[nodiscard]] float height() const;
    void rebuild();
    void changed(); // a word was typed
    void start();
    void show(); // how far it is
    void ended();
    void forgetPassword();

    Host m_host;
    std::vector<Item> m_items;
    std::size_t m_sealed = 0;
    std::size_t m_unlocked = 0;
    Choices m_choices;
    bool Choices::* m_opened = nullptr; // whose details show: one at a time, so that all of it fits on a small screen
    std::unique_ptr<Run> m_run;
    std::vector<Left> m_left; // of the last run: what it could not copy
    std::size_t m_made = 0;
    std::filesystem::path m_folder;

    // Of the content that shows; null while it is closed.
    bool m_shown = false;
    Button* m_save = nullptr;
    Label* m_now = nullptr;
    ProgressBar* m_bar = nullptr;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

} // namespace viewer
