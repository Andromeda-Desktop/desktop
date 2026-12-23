#pragma once

#include "platform/popup.h"
#include "ui/popup_chrome.h"

#include <cstdint>
#include <optional>

class Display;
class Node;
class RenderContext;

// The way out of a dismissed popup (rulebook P10 Return). A native grab lives as long as its popup, so the popup goes
// at once and a picture of it, on a popup with no grab and no input, fades and shrinks in its place. The picture holds
// nothing of the owner: the owner sees the popup as gone and may open another one or be destroyed.
namespace popup_return {

  // Where the popup is on its way in; the way out goes on from there.
  struct Motion {
    // Surface-local: the anchor corner the popup came from.
    float originX = 0.0F;
    float originY = 0.0F;
    float scale = 1.0F;
    float opacity = 1.0F;
    float scaleVelocity = 0.0F;
    float opacityVelocity = 0.0F;
  };

  struct Place {
    PopupParent parent;
    // The popup's surface, relative to `parent`.
    std::int32_t x = 0;
    std::int32_t y = 0;
  };

  // Draws `scene`, the content of `popup`, once more and shows the picture in the popup's place; destroy both right
  // after. `glass` is the compositor glass behind the card, if any. Nothing shows when the popup never did, when motion
  // is off, or from inside a frame. Calls back into nothing of the caller.
  void play(
      Display& display, RenderContext& context, Popup& popup, Node& scene, const Place& place, const Motion& motion,
      const std::optional<popup_chrome::CardShape>& glass
  );

  // Ends every return over `parent` now: a menu that swaps with the last one covers it.
  void endOver(const Surface* parent);

} // namespace popup_return
