#pragma once

#include "markup/annotation_document.h"
#include "markup/annotation_frame.h"
#include "markup/picture.h"

#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace markup_app {

  // Draws on a thread of its own, so a picture of 4K never holds up the window. Callbacks come back on the main loop,
  // and none comes after the painter is gone.
  class Painter {
  public:
    struct View {
      std::shared_ptr<const markup::Picture> picture;
      std::vector<markup::Annotation> marks;
      // The part that shows, in units; the whole picture while the user crops it.
      markup::AnnotationRect part;
      double unit = 1.0;
      markup::AnnotationFrame frame; // in picture pixels
      double scale = 1.0;            // screen pixels to a picture pixel, at most 1
    };
    struct Painted {
      markup::Picture picture; // the part with its marks
      // The background and the shadow, drawn again only when they changed.
      std::shared_ptr<const markup::Picture> frame;
      markup::FrameLayout layout; // of this drawing, in screen pixels
    };

    Painter();
    ~Painter();
    Painter(const Painter&) = delete;
    Painter& operator=(const Painter&) = delete;

    // Shows the newest view: one that waits behind it is dropped.
    void show(View view, std::function<void(Painted)> done);
    // The finished picture at its full resolution.
    void finish(
        std::shared_ptr<const markup::Picture> picture, markup::AnnotationDocument document, double unit,
        markup::AnnotationFrame frame, std::function<void(markup::Picture)> done
    );
    // Any other work, in order. `work` runs on the thread and returns what then runs on the main loop.
    void run(std::function<std::function<void()>()> work);

  private:
    struct Canvas;
    void loop();

    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::deque<std::function<std::function<void()>()>> m_queue;
    std::function<std::function<void()>()> m_view;
    bool m_stop = false;
    std::shared_ptr<Canvas> m_canvas; // the thread's own
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
    std::thread m_thread;
  };

  // What Painter::show draws, for one that needs no thread.
  [[nodiscard]] markup::Picture paintPart(const Painter::View& view);

} // namespace markup_app
