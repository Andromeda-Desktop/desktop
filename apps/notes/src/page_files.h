#pragma once

#include "page.h"

#include <string>
#include <vector>

class AppWindow;
class Display;
class Surface;

namespace desk {
  class FileChooser;
}

// The window's side of the page's files: PageEvents::pickPictures and pastePicture, and drops.
namespace notes {

  void pickPictures(desk::FileChooser& chooser, AppWindow& window, Files files);

  // The clipboard's picture, when it offers one.
  void pastePicture(Display& display, Files files);

  // Whether the types a clipboard offers hold a picture pastePicture() takes.
  [[nodiscard]] bool offersPicture(const std::vector<std::string>& types);

  // Files dropped on the window go where they land on the page.
  class PageDrop {
  public:
    PageDrop(Display& display, AppWindow& window, Page& page);
    ~PageDrop();
    PageDrop(const PageDrop&) = delete;
    PageDrop& operator=(const PageDrop&) = delete;
    // Call once the window has a surface, and after it got a new one.
    void follow();

  private:
    Display& m_display;
    AppWindow& m_window;
    Page& m_page;
    const Surface* m_surface = nullptr;
  };

} // namespace notes
