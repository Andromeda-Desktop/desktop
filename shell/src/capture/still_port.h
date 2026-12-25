#pragma once

#include "capture/capture_session_owner.h"
#include "core/poll_source.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <vector>

class RenderContext;
class ShellWaylandConnection;

namespace capture {

  // Runs work on the main loop once the GPU's fence fds signal.
  class FenceWatch final : public PollSource {
  public:
    ~FenceWatch() override;

    // Calls `ready` once `fd` is readable, soon when it is -1. Takes the fd.
    [[nodiscard]] std::uint64_t wait(int fd, std::function<void()> ready);
    void cancel(std::uint64_t wait);

    [[nodiscard]] int pollTimeoutMs() const override;
    void dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) override;

  protected:
    void doAddPollFds(std::vector<pollfd>& fds) override;

  private:
    struct Wait {
      int fd;
      std::function<void()> ready;
    };
    std::map<std::uint64_t, Wait> m_waits;
    // The waits of the fds that the last doAddPollFds appended, in order.
    std::vector<std::uint64_t> m_polled;
    std::uint64_t m_last = 0;
  };

  class ScreencopyStill;

  // The still of the compositor; on a compositor from before dsk_shell_v1 15, pictures taken through screencopy while
  // the screens go on.
  class ScreenStillPort final : public StillPort {
  public:
    ScreenStillPort(ShellWaylandConnection& wayland, std::function<RenderContext*()> renderContext);
    ~ScreenStillPort() override;

    [[nodiscard]] std::unique_ptr<HeldStill>
    take(bool pointer, bool toggle, std::function<void(std::optional<StillFailure>)> done) override;

    // Builds what the first still's read back needs, while the shell is idle.
    void prepare();
    // A screencopy still fails when one of its screens leaves; the compositor's fails on its own.
    void outputsChanged();
    // The fences of the reads under way; for the main loop.
    [[nodiscard]] PollSource& fences() noexcept { return m_fences; }

  private:
    ShellWaylandConnection& m_wayland;
    std::function<RenderContext*()> m_renderContext;
    FenceWatch m_fences;
    // The driver took no dmabuf of the compositor's: every still asks for shared memory from then on.
    bool m_sharedMemory = false;
    // The live screencopy still, which unregisters itself.
    ScreencopyStill* m_screencopy = nullptr;
  };

} // namespace capture
