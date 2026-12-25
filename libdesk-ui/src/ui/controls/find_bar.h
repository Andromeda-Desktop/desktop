#pragma once

#include "ui/controls/flex.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class Button;
class Input;
class Label;
class Renderer;

namespace ui {

  struct FindCount {
    enum class Problem : std::uint8_t { None, InvalidPattern, TooComplex };
    std::size_t total = 0;
    std::optional<std::size_t> current; // 1-based
    bool more = false;                  // the search stopped counting at total
    Problem problem = Problem::None;
  };

  // The count's words, from the app's strings "<keys>.none", ".matches", ".position", ".over", ".invalid" and
  // ".too-complex".
  [[nodiscard]] std::string findCountText(std::string_view keys, const FindCount& count);

  struct FindOption {
    std::string glyph;
    std::string tooltip;
    bool on = false;
    char key = 0;                  // Alt + this key toggles it; 0: no key
    std::function<void()> toggled; // after the button shows the new state
  };

  struct FindBarProps {
    // The app's string group; also ".title" (the placeholder), ".previous", ".next" and ".close".
    std::string keys;
    std::string query;
    std::vector<FindOption> options;
    float scale = 1.0F;
    std::function<void(const std::string& query)> changed;
    std::function<void()> next;
    std::function<void()> previous;
    std::function<void()> close;
    // The bar is going away with its scene: the owner drops its pointer, which a rebuild can outlive.
    std::function<void(const class FindBar* bar)> gone;
  };

  // Search in a document or a scrollback: the query in a search capsule, the option toggles, the count, previous, next
  // and close, on one line; on two where one line does not hold them. The field's tab focus key keeps the keyboard and
  // the caret across a scene rebuild.
  class FindBar final : public Flex {
  public:
    explicit FindBar(FindBarProps props);
    ~FindBar() override;

    [[nodiscard]] Input& field() const noexcept { return *m_field; }
    // nullopt: not counted yet.
    void setCount(const std::optional<FindCount>& count);
    // The narrowest width that holds it on one line.
    [[nodiscard]] float lineWidth(Renderer& renderer);

  protected:
    void doLayout(Renderer& renderer) override;
    LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override;
    void doArrange(Renderer& renderer, const LayoutRect& rect) override;

  private:
    void fit(Renderer& renderer, float width);
    void toggle(std::size_t index);

    std::string m_keys;
    std::vector<FindOption> m_options;
    std::function<void(const FindBar*)> m_gone;
    float m_scale;
    Flex* m_capsule = nullptr;
    Flex* m_tools = nullptr;
    Input* m_field = nullptr;
    Label* m_count = nullptr;
    std::vector<Button*> m_toggles;
    std::vector<Button*> m_buttons; // every button of the tools row
    Button* m_previous = nullptr;
    Button* m_next = nullptr;
    // Never in the scene: what the placeholder and a long count measure.
    std::unique_ptr<Label> m_placeholderSample;
    std::unique_ptr<Label> m_countSample;
  };

} // namespace ui
