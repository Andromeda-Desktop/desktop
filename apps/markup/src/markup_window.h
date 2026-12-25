#pragma once

#include "canvas.h"
#include "earlier.h"
#include "markup/markup_wire.h"
#include "painter.h"
#include "shot.h"
#include "ui/controls/scroll_view.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

class AppWindow;
class Box;
class Button;
class Flex;
class Label;
class Segmented;
class Slider;
struct KeyboardEvent;

namespace markup_app {

  // One finished picture in, one back. It writes no file and no clipboard: whoever asked does that with what it gets.
  class MarkupWindow {
  public:
    struct Request {
      markup::Picture picture;
      std::string title;
      std::filesystem::path folder; // the earlier pictures; empty: none
      bool onDisk = false;          // the picture is a file already
    };
    // Runs once. The picture is empty when the user cancelled.
    using Answer = std::function<void(markup_wire::How how, markup::Picture picture)>;
    struct Export {
      std::shared_ptr<const markup::Picture> picture;
      markup::AnnotationDocument document;
      double unit = 1.0;
      markup::AnnotationFrame frame;
      markup_wire::How how = markup_wire::How::Done;
      Answer answer;
    };
    using HandOver = std::function<void(Export job)>;

    MarkupWindow(AppWindow& window, Request request, std::function<bool()> hour24, Answer answer, HandOver handOver);
    ~MarkupWindow();
    MarkupWindow(const MarkupWindow&) = delete;
    MarkupWindow& operator=(const MarkupWindow&) = delete;

    [[nodiscard]] AppWindow& window() noexcept { return m_window; }
    [[nodiscard]] Canvas& canvas() noexcept { return m_canvas; }
    // Hands the picture that shows back at its full size and closes; asks first when that loses another one.
    void deliver(markup_wire::How how);
    void pickTool(markup::AnnotationTool tool);
    // The window is gone: without a picture handed back it was cancelled.
    void closed();
    // Answers nothing any more: someone else does.
    void abandon() { m_answer = nullptr; }

  private:
    [[nodiscard]] std::unique_ptr<Node> build(Renderer& renderer, float width, float height);
    [[nodiscard]] std::unique_ptr<Flex> buildHeader(float width);
    [[nodiscard]] std::unique_ptr<Flex> buildTools();
    [[nodiscard]] std::unique_ptr<Node> buildSidebar(Renderer& renderer, float width, float height);
    [[nodiscard]] std::unique_ptr<Flex> buildBackgrounds(Renderer& renderer);
    [[nodiscard]] std::unique_ptr<Flex> buildSlider(const char* key, double Look::* value);
    [[nodiscard]] std::unique_ptr<Flex> buildEarlier(Renderer& renderer);
    [[nodiscard]] std::unique_ptr<Node> buildColors(float scale);
    void openColors();
    void openShapes();
    [[nodiscard]] std::unique_ptr<Node> buildShapes(float scale);
    // Brings the controls in line with the shot.
    void sync();
    void refreshNowThumb();
    void setLook(const Look& look);
    void readEarlier();
    // An earlier picture by its place in the list, or the one that was handed over.
    void openShot(const std::filesystem::path& path);
    void showShot(Shot& shot);
    bool askBeforeClose();
    void handOver(markup_wire::How how);
    [[nodiscard]] std::string takenText(const EarlierPicture& picture) const;
    [[nodiscard]] bool changed() const;

    struct ThumbKey {
      std::uint64_t generation = 0;
      int width = 0;
      int height = 0;
      double scale = 1.0;
      bool operator==(const ThumbKey&) const = default;
    };

    AppWindow& m_window;
    std::filesystem::path m_folder;
    std::function<bool()> m_hour24;
    Answer m_answer;
    HandOver m_handOver;
    Painter m_painter;
    Canvas m_canvas;
    Shots m_shots;
    bool m_onDisk = false; // the one that was handed over
    Shot* m_shot = nullptr;
    markup::AnnotationTool m_shape = markup::AnnotationTool::Rectangle;
    std::vector<EarlierPicture> m_earlier;
    std::filesystem::path m_opening;
    std::set<std::filesystem::path> m_loading;
    ScrollViewState m_scroll;
    bool m_leaves = false; // the close needs no question any more
    bool m_syncing = false;

    Image* m_nowImage = nullptr;
    std::shared_ptr<const markup::Picture> m_nowThumb;
    std::optional<ThumbKey> m_nowThumbDone;
    std::optional<ThumbKey> m_nowThumbWant;
    float m_nowThumbWidth = 0.0F;
    float m_nowThumbHeight = 0.0F;

    Label* m_title = nullptr;
    Label* m_size = nullptr;
    Button* m_undo = nullptr;
    std::map<markup::AnnotationTool, Button*> m_tools;
    Node* m_color = nullptr;
    Box* m_ink = nullptr;
    std::vector<Box*> m_rings;
    Slider* m_space = nullptr;
    Slider* m_corners = nullptr;
    Slider* m_shadow = nullptr;
    Segmented* m_shapes = nullptr;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };

} // namespace markup_app
