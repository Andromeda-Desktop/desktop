#pragma once

#include <functional>
#include <memory>
#include <string>

class Flex;
class NmHotspot;

// What the hotspot's page shows and does, for a host that draws it its own way. The page keeps the state and the clock.
struct HotspotView {
  const NmHotspot& hotspot;
  std::string status; // one line under the switch: the state, or what turning it on does
  bool regenerating = false;
  std::string regenerateError;
  std::function<void(bool)> setEnabled;
  std::function<void()> retry;
  std::function<void()> regenerate;
};

using HotspotLayout = std::function<std::unique_ptr<Flex>(const HotspotView&)>;
