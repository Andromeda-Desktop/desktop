#pragma once

#include "render/core/texture_handle.h"
#include "render/scene/node.h"
#include "ui/controls/focus_ring.h"
#include "ui/files/photo_edit.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

class Box;
class Flex;
class Glyph;
class InputArea;
class Label;
class Renderer;
class TextureShaderNode;

// The controls of the photo editor's bottom bar (rulebook 9.17).
namespace photo_dial {
  inline constexpr float kHead = 16.0F; // the name's row
  inline const float& kGap = Tokens::spaceP8;
  inline constexpr float kBody = 48.0F;
  inline float height() { return kHead + kGap + kBody; }
} // namespace photo_dial

// One value: a ruler that slides under a fixed mark, or a strip of the photo that shows every setting of the value, with
// a ring on the one in use.
class PhotoDial final : public Node {
public:
  struct Look {
    std::string id;
    std::string name;
    float photo_edit::Grade::* sweep = nullptr; // the strip's value; none = the ruler, on one line with its name
    float least = -1.0F;
    float reach = 1.0F;
    float rest = 0.0F; // what a double click brings back
    float step = 0.02F;
    int digits = 0;
    float shown = 100.0F; // the value's text is value * shown
    std::string unit;
    bool wedge = false; // a thickness or a letter's height in place of the photo
  };

  std::function<void()> onBegin;
  std::function<void(float)> onChange;
  std::function<void()> onEnd;
  std::function<void(const void*, float)> onStep; // one key press or wheel notch, by the new value

  PhotoDial(float scale, Look look);

  [[nodiscard]] const Look& look() const { return m_look; }
  [[nodiscard]] bool focused() const;
  void setEnabled(bool enabled);
  void show(float value);
  // The photo in the strip, with its `photo_edit::Beyond` if it has one, and the rest of its light as it is now.
  void setPicture(TextureHandle picture, TextureId beyond = {}, float top = 1.0F);
  void setGrade(const photo_edit::Grade& grade);
  // A wedge between lines and letters: another name and another range.
  void setWedge(const std::string& name, float least, float reach, float rest, bool letters);
  bool key(std::uint32_t sym);
  void appendGeometry(std::string& out) const;

protected:
  void doLayout(Renderer& renderer) override;
  void doArrange(Renderer& renderer, const LayoutRect& rect) override;

private:
  [[nodiscard]] bool ruler() const { return m_strip == nullptr; }
  [[nodiscard]] bool centred() const { return m_look.least < 0.0F; }
  [[nodiscard]] float clamped(float v) const;
  [[nodiscard]] float markX() const; // the middle of what a pointer takes hold of
  [[nodiscard]] float perUnit() const;
  void press(float x, bool pressed);
  void drag(float x);
  void stepBy(float steps);
  void stepTo(float v);
  void layoutTicks(float w, float h);
  void syncRing();

  float m_s;
  Look m_look;
  float m_value = 0.0F;
  bool m_enabled = true;
  bool m_held = false;
  float m_pressX = 0.0F;
  float m_pressValue = 0.0F;
  std::chrono::steady_clock::time_point m_pressedAt{};
  LayoutRect m_body; // the ruler or the strip
  Label* m_name = nullptr;
  Label* m_text = nullptr;
  Node* m_ticks = nullptr;
  Box* m_plate = nullptr; // under a wedge
  std::array<Label*, 2> m_letters{};
  std::vector<Box*> m_tickBoxes;
  TextureShaderNode* m_strip = nullptr;
  Box* m_mark = nullptr;
  Box* m_shade = nullptr;
  Box* m_ring = nullptr;
  InputArea* m_area = nullptr;
  FocusRing m_focus;
};

// One press: a name over a picture of what it gives, a symbol, or a shape's outline.
class PhotoTile final : public Node {
public:
  struct Look {
    std::string id;
    std::string name;
    std::string tip;
    std::string glyph;
    bool flipped = false; // the symbol, left for right
    // The outline, px; dashed = the crop keeps no shape.
    float frameW = 0.0F;
    float frameH = 0.0F;
    bool dashed = false;
    bool choice = false; // it can be on
    std::optional<std::uint32_t> ink; // a round of this colour
    std::string spoken; // for assistive technology, where the name on screen is not enough
  };

  PhotoTile(float scale, Look look, std::function<void()> onPress);

  [[nodiscard]] const Look& look() const { return m_look; }
  [[nodiscard]] bool focused() const;
  void activate();
  void setEnabled(bool enabled);
  void setOn(bool on);
  void setName(const std::string& name);
  void setFrame(float width, float height);
  void setPicture(TextureHandle picture);
  void setGrade(const photo_edit::Grade& grade);
  void appendGeometry(std::string& out) const;

protected:
  void doLayout(Renderer& renderer) override;
  void doArrange(Renderer& renderer, const LayoutRect& rect) override;

private:
  void sync();

  float m_s;
  Look m_look;
  std::function<void()> m_onPress;
  bool m_enabled = true;
  bool m_on = false;
  Label* m_name = nullptr;
  Box* m_plate = nullptr;
  TextureShaderNode* m_picture = nullptr;
  Glyph* m_glyph = nullptr;
  Flex* m_frame = nullptr;
  Box* m_ring = nullptr;
  InputArea* m_area = nullptr;
  FocusRing m_focus;
};
