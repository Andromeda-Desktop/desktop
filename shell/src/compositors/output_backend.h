#pragma once

struct wl_output;

// The part of an output that no bar or dock reserves, from the output's top left in logical pixels.
struct OutputWorkArea {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;

  bool operator==(const OutputWorkArea&) const = default;
};

class OutputLifecycleObserver {
public:
  virtual ~OutputLifecycleObserver() = default;
  virtual void onOutputAdded(wl_output* output) = 0;
  virtual void onOutputRemoved(wl_output* output) = 0;
};
