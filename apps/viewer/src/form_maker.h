#pragma once

#include "annotations.h"
#include "core/input/cursor_shape.h"
#include "form_fields.h"
#include "helper_client.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

class AppWindow;
class Button;
class Flex;
class Input;
class Node;
struct KeyboardEvent;

namespace viewer {

  // Making a form: the boxes of the document are drawn, moved, sized, named and taken away. What the page itself shows as
  // a place to write on is a box from the start. Places are points of the page as it shows.
  class FormMaker {
  public:
    struct Host {
      AppWindow* window = nullptr;
      std::function<const std::vector<Field>&()> fields; // of the document
      std::function<float()> zoom;
      std::function<std::pair<float, float>(std::size_t page)> size;
      std::function<RectF(std::size_t page, const RectF&)> toFile;
      std::function<void(preview::HelperMsg msg, std::vector<std::uint8_t> body, std::function<void(bool made)> done)> change;
      std::function<void()> bars;
      std::function<void(std::size_t page)> draw; // the boxes of the page again
      std::function<void(std::size_t page, const RectF&)> reveal;
      std::function<void(std::string)> toast;
      std::function<void()> look; // for places on every page; found() gets them
      std::function<void()> done;
    };
    explicit FormMaker(Host host);
    ~FormMaker();
    FormMaker(const FormMaker&) = delete;
    FormMaker& operator=(const FormMaker&) = delete;

    void start();
    void stop();
    void found(std::vector<Making> places); // of every page
    void fieldsRead(); // Host::fields has others now

    void press(std::size_t page, annot::Point at, bool pressed, bool more); // `more`: beside what is taken up
    void motion(std::size_t page, annot::Point at);
    [[nodiscard]] CursorShape cursor(std::size_t page, annot::Point at) const;
    [[nodiscard]] bool onKey(const KeyboardEvent& event);
    void takeAll(std::size_t page);

    void build(Node& layer, std::size_t page) const;
    void addTools(Flex& bar, bool wide);
    void forgetBar();

  private:
    using Kind = Field::Kind;
    struct Sides {
      bool left = false, top = false, right = false, bottom = false;
      [[nodiscard]] bool any() const { return left || top || right || bottom; }
    };
    struct Drag {
      enum class What : std::uint8_t { New, Move, Size, Take };
      What what = What::New;
      std::size_t page = 0;
      annot::Point from;
      annot::Point to;
      Sides sides;
      bool moved = false;
    };
    [[nodiscard]] const Field* at(std::size_t page, annot::Point p) const;
    [[nodiscard]] const Field* byId(std::uint32_t id) const;
    [[nodiscard]] const Field* only() const; // the one that is taken up
    [[nodiscard]] std::vector<const Field*> taken() const;
    [[nodiscard]] Sides sidesAt(std::size_t page, annot::Point p) const; // of the one that is taken up
    [[nodiscard]] RectF boxOf(const Field& f) const; // where it is, or is being put
    [[nodiscard]] RectF drawn() const;               // the box being drawn
    [[nodiscard]] float snapped(float v, bool across, std::size_t page) const; // to the sides of its neighbours
    void take(std::set<std::uint32_t> ids);
    void redraw(std::size_t page) const;
    void make(std::vector<Making> all, bool takeUp);
    void put(std::vector<std::pair<const Field*, RectF>> boxes);
    void add(std::size_t page, RectF box);
    void change(const std::function<void(Making&)>& how); // all that are taken up
    void toKind(Kind kind);
    void remove();
    void rename();
    void openOptions();
    [[nodiscard]] std::unique_ptr<Node> buildOptions(float s);
    void closeOptions();
    [[nodiscard]] std::uint32_t questionNear(std::size_t page, const RectF& box) const;

    Host m_host;
    Kind m_kind = Kind::Text; // of the next one
    std::set<std::uint32_t> m_taken;
    std::vector<std::pair<std::size_t, RectF>> m_takeUp; // once they are read
    std::vector<std::pair<std::uint32_t, RectF>> m_put; // on their way to the document
    std::optional<Drag> m_drag;
    std::uint32_t m_nextQuestion = Field::kPlace;
    bool m_looking = false;
    bool m_working = false;

    Input* m_name = nullptr;
    std::uint32_t m_nameOf = 0;
    Button* m_optionsButton = nullptr;
    std::string m_options; // one to a line, while they are open
    bool m_several = false;
    std::uint32_t m_optionsOf = 0;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

} // namespace viewer
