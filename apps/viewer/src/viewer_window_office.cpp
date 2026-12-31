#include "viewer_window.h"

#include "app/app_loop.h"
#include "app/app_window.h"
#include "core/blocking_pool.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "new_file.h"
#include "office_file.h"
#include "protocols/async_file_writer.h"
#include "system/launch_context.h"
#include "ui/builders.h"
#include "ui/controls/spinner.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/wayland_connection.h"

#include <filesystem>
#include <gio/gio.h>
#include <system_error>

// A Word, Excel or PowerPoint file becomes a PDF beside it, and that is what opens.
namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");

    // The PDF that somebody made of it before, with nothing changed in it since.
    std::filesystem::path madeBefore(const std::filesystem::path& source) {
      const std::filesystem::path pdf = writableFolder(source.parent_path()) / (source.stem().string() + ".pdf");
      std::error_code none;
      std::error_code gone;
      const auto made = std::filesystem::last_write_time(pdf, none);
      const auto changed = std::filesystem::last_write_time(source, gone);
      return !none && !gone && made >= changed ? pdf : std::filesystem::path{};
    }

    // Copies it to a name of its own beside the source.
    std::filesystem::path put(const std::filesystem::path& source, const std::filesystem::path& pdf) {
      std::filesystem::path target = freeName(writableFolder(source.parent_path()) / (source.stem().string() + ".pdf"));
      const std::filesystem::path part = target.parent_path() / ("." + target.filename().string() + ".part");
      std::error_code ec;
      std::filesystem::copy_file(pdf, part, std::filesystem::copy_options::overwrite_existing, ec);
      if (!ec && !andromeda::syncPublishedPath(part)) {
        ec = std::make_error_code(std::errc::io_error);
      }
      if (!ec) {
        std::filesystem::rename(part, target, ec);
      }
      if (!ec && !andromeda::syncPublishedPath(target.parent_path())) {
        std::filesystem::remove(target, ec);
        return {};
      }
      if (ec) {
        std::error_code ignored;
        std::filesystem::remove(part, ignored);
        return {};
      }
      return target;
    }

    struct Made {
      std::filesystem::path path;
      bool missing = false;
      bool locked = false;
      bool before = false;
    };
  } // namespace

  void ViewerWindow::openOffice(const std::string& password) {
    m_mode = Mode::Loading;
    m_making = true;
    BlockingPool::instance().run<Made>(
        m_path, m_alive,
        [source = m_path, password, again = std::exchange(m_makeAgain, false) || !password.empty()]() -> Made {
          if (!again) {
            if (auto pdf = madeBefore(source); !pdf.empty()) {
              return {.path = std::move(pdf), .before = true};
            }
          }
          const preview::OfficePdf made = preview::officePdf(source, password);
          Made out{.path = made.path.empty() ? std::filesystem::path{} : put(source, made.path), .missing = made.missing, .locked = made.locked};
          if (!password.empty() && !made.path.empty()) {
            std::error_code ec;
            std::filesystem::remove(made.path, ec);
          }
          return out;
        },
        [this, source = m_path, withPassword = !password.empty(), generation = m_generation](const Made& made) {
          if (generation != m_generation) {
            return;
          }
          m_making = false;
          if (made.locked) {
            m_mode = Mode::Locked;
            m_lockedOffice = true;
            m_focusPassword = true;
            m_error = withPassword ? i18n::tr("viewer.locked.wrong") : "";
            rebuild();
            return;
          }
          if (made.path.empty()) {
            m_noOffice = made.missing;
            fail(i18n::tr(made.missing ? "viewer.office.missing" : "viewer.office.failed"));
            return;
          }
          kLog.info("a PDF of {} {}", Private{source.filename().string()}, made.before ? "was there" : "is made");
          if (made.before && m_goTo && m_goTo(made.path)) {
            return;
          }
          open(made.path, FileId::read(made.path), {made.path});
          if (!m_toast) {
            return;
          }
          if (made.before) {
            m_toast(i18n::tr("viewer.office.before", "name", made.path.filename().string()), i18n::tr("viewer.office.again"),
                    [this, source, alive = std::weak_ptr<const void>(m_alive)] {
                      if (!alive.expired() && !unsaved()) {
                        m_makeAgain = true;
                        open(source, FileId::read(source), {source});
                      }
                    });
          } else {
            m_toast(i18n::tr(withPassword ? "viewer.office.made-open" : "viewer.scans.made", "name", made.path.filename().string(), "folder", made.path.parent_path().filename().string()),
                    i18n::tr("viewer.scans.show"), [path = made.path] { showInFiles(path); });
          }
        });
  }

  void ViewerWindow::getOffice() {
    const auto mint = [this](const std::string& appId) {
      return m_loop.wayland().requestActivationToken(m_window.wlSurface(), appId);
    };
    GError* error = nullptr;
    if (!app_launch::openUri("appstream:org.libreoffice.LibreOffice", mint, &error)) {
      kLog.warn("no store: {}", error != nullptr ? error->message : "?");
      g_clear_error(&error);
    }
  }

  std::unique_ptr<Node> ViewerWindow::buildMaking() {
    const float s = m_window.uiScale();
    auto turning = ui::spinner({.spinnerSize = Tokens::sizeControlM * s});
    turning->start();
    return ui::emptyState({.glyph = "file", .title = i18n::tr("viewer.office.making", "name", m_path.filename().string()), .body = {},
                           .titleEllipsize = TextEllipsize::Middle, .action = std::move(turning), .scale = s});
  }

} // namespace viewer
