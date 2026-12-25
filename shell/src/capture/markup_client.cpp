#include "capture/markup_client.h"

#include "core/blocking_pool.h"
#include "core/log.h"
#include "dbus/session_bus.h"

#include <cstdint>
#include <map>
#include <optional>
#include <sdbus-c++/Error.h>
#include <sdbus-c++/IProxy.h>
#include <sdbus-c++/Types.h>
#include <utility>

namespace capture {
  namespace {

    constexpr Logger kLog("markup");
    using Options = std::map<std::string, sdbus::Variant>;
    // The call lasts as long as the window is open.
    constexpr std::uint64_t kNoTimeout = UINT64_MAX;

  } // namespace

  MarkupClient::MarkupClient(SessionBus& bus)
      : m_proxy(
            sdbus::createProxy(
                bus.connection(), sdbus::ServiceName{markup_wire::kApp}, sdbus::ObjectPath{markup_wire::kPath}
            )
        ) {}

  MarkupClient::~MarkupClient() = default;

  // Tens of megabytes are copied into and out of the call, away from the main loop.
  void MarkupClient::edit(Job job, Done done) {
    // The picture stays until the answer: when the window can't open or dies, nothing is lost.
    auto image = std::make_shared<ScreencopyImage>(std::move(job.image));
    auto fail =
        std::make_shared<std::function<void(std::string, bool)>>([image, done](std::string reason, bool opened) {
          kLog.warn("{}: {}", opened ? "the marked picture did not come back" : "no mark-up window", reason);
          done(std::unexpected(Failed{.reason = std::move(reason), .opened = opened, .image = std::move(*image)}));
        });
    Options options{
        {markup_wire::kFolder, sdbus::Variant{job.folder.string()}},
        {markup_wire::kOnDisk, sdbus::Variant{job.onDisk}},
    };
    if (!job.title.empty()) {
      options.emplace(markup_wire::kTitle, sdbus::Variant{std::move(job.title)});
    }
    BlockingPool::instance().run<std::optional<sdbus::UnixFd>>(
        m_alive, [image] { return markup_wire::seal(image->rgba); },
        [this, image, options = std::move(options), done, fail](std::optional<sdbus::UnixFd> sealed) {
          if (!sealed) {
            (*fail)("no memory to hand over the picture", false);
            return;
          }
          try {
            m_proxy->callMethodAsync(markup_wire::kEdit)
                .onInterface(markup_wire::kInterface)
                .withTimeout(kNoTimeout)
                .withArguments(
                    *sealed, static_cast<std::uint32_t>(image->width), static_cast<std::uint32_t>(image->height),
                    options
                )
                .uponReplyInvoke([alive = std::weak_ptr<const void>(m_alive), done, fail](
                                     std::optional<sdbus::Error> error, std::uint32_t how, const sdbus::UnixFd& fd,
                                     std::uint32_t width, std::uint32_t height
                                 ) {
                  if (error.has_value()) {
                    (*fail)(std::string(error->getMessage()), !markup_wire::neverOpened(std::string(error->getName())));
                    return;
                  }
                  if (how != static_cast<std::uint32_t>(markup_wire::How::Copy)
                      && how != static_cast<std::uint32_t>(markup_wire::How::Done)) {
                    done(Edited{});
                    return;
                  }
                  BlockingPool::instance().run<std::optional<ScreencopyImage>>(
                      alive,
                      [fd, width, height]() -> std::optional<ScreencopyImage> {
                        auto pixels = markup_wire::read(fd, width, height);
                        if (!pixels) {
                          return std::nullopt;
                        }
                        return ScreencopyImage{
                            .width = static_cast<int>(width),
                            .height = static_cast<int>(height),
                            .rgba = std::move(*pixels),
                        };
                      },
                      [done, fail, how](std::optional<ScreencopyImage> edited) {
                        if (!edited) {
                          (*fail)("it could not be read", true);
                          return;
                        }
                        done(Edited{.how = static_cast<markup_wire::How>(how), .image = std::move(*edited)});
                      }
                  );
                });
          } catch (const sdbus::Error& e) {
            (*fail)(e.what(), false);
          }
        }
    );
  }

} // namespace capture
