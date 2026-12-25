#include "page_files.h"

#include "app/app_window.h"
#include "app/file_chooser.h"
#include "i18n/i18n.h"
#include "platform/display.h"
#include "platform/drop_target.h"
#include "platform/toplevel.h"
#include "protocols/uri.h"

#include <algorithm>
#include <array>
#include <string_view>
#include <utility>

namespace notes {

  namespace {

    // The types a copied picture comes as, best first, with the extension its file gets.
    constexpr std::array<std::pair<std::string_view, std::string_view>, 6> kPictureTypes{{
        {"image/png", ".png"},
        {"image/jpeg", ".jpg"},
        {"image/webp", ".webp"},
        {"image/gif", ".gif"},
        {"image/svg+xml", ".svg"},
        {"image/bmp", ".bmp"},
    }};

    std::vector<desk::notes::Attachment> at(const std::vector<std::filesystem::path>& paths) {
      std::vector<desk::notes::Attachment> files;
      files.reserve(paths.size());
      for (const std::filesystem::path& path : paths) {
        files.push_back({.source = path, .name = {}, .bytes = {}});
      }
      return files;
    }

  } // namespace

  void pickPictures(desk::FileChooser& chooser, AppWindow& window, Files files) {
    window.exportHandle([&chooser, files = std::move(files)](const std::string& handle) {
      chooser.openImages(
          handle, i18n::tr("notes.page.pictures-title"), i18n::tr("notes.page.pictures-type"),
          [files](const std::vector<std::filesystem::path>& picked) { files(at(picked)); }
      );
    });
  }

  void pastePicture(Display& display, Files files) {
    std::vector<std::string> types;
    for (const auto& [type, extension] : kPictureTypes) {
      types.emplace_back(type);
    }
    display.readClipboard(
        types,
        [files = std::move(files)](const std::string& mime, std::string bytes) {
          const auto type = std::ranges::find(kPictureTypes, mime, &std::pair<std::string_view, std::string_view>::first);
          if (type != kPictureTypes.end() && !bytes.empty()) {
            files({{.source = {}, .name = i18n::tr("notes.page.pasted-name") + std::string(type->second), .bytes = std::move(bytes)}});
          }
        },
        static_cast<std::size_t>(-1)
    );
  }

  bool offersPicture(const std::vector<std::string>& types) {
    return std::ranges::any_of(types, [](const std::string& offered) {
      return std::ranges::contains(kPictureTypes, offered, &std::pair<std::string_view, std::string_view>::first);
    });
  }

  PageDrop::PageDrop(Display& display, AppWindow& window, Page& page) : m_display(display), m_window(window), m_page(page) {}

  PageDrop::~PageDrop() {
    if (m_surface != nullptr && m_surface == m_window.surface()) {
      m_display.clearDropTarget(*m_surface);
    }
  }

  void PageDrop::follow() {
    Toplevel* surface = m_window.surface();
    if (surface == nullptr || surface == m_surface) {
      return;
    }
    const bool registered = m_display.setDropTarget(
        *surface, {uri::kUriListMime},
        {
            .enter = [](const std::vector<std::string>& mimes) { return std::ranges::contains(mimes, uri::kUriListMime); },
            .motion = [this](float x, float y) -> std::uint32_t {
              m_page.dragAt(x, y);
              return m_page.takesFiles(x, y) ? DropCopy : DropNone;
            },
            .leave = [this] { m_page.dragEnded(); },
            .drop =
                [this](float x, float y, std::uint32_t, const std::string&, const std::string& data, DropTarget::Done done) {
                  m_page.dragEnded();
                  std::vector<std::filesystem::path> paths;
                  for (const std::string& item : uri::parseUriList(data)) {
                    if (auto path = uri::pathFromFileUri(item)) {
                      paths.emplace_back(std::move(*path));
                    }
                  }
                  const Files files = m_page.filesAt(x, y);
                  if (!files || paths.empty() || !done.take()) {
                    done(false);
                    return;
                  }
                  files(at(paths));
                  done(true);
                },
        }
    );
    if (registered) {
      m_surface = surface;
    }
  }

} // namespace notes
