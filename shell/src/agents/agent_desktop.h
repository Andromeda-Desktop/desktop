#pragma once

#include "core/poll_source.h"
#include "platform/input_events.h"
#include "protocols/ipc_channel.h"
#include "render/core/texture_handle.h"
#include "wayland/wayland_seat.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class TextureManager;

// The user's end of an agent's own desktop while they are in control of it: what it shows, live, and their pointer,
// keys and copied text. It is a second Wayland connection, to the hidden compositor. That one can be stopped at any
// time, so no call here waits for it.
class AgentDesktop final : public PollSource {
public:
  struct Hooks {
    std::function<void()> changed; // a new picture waits, or a buffer is due: call update()
    std::function<void()> lost;    // the desktop is gone; runs once
  };

  explicit AgentDesktop(Hooks hooks);
  ~AgentDesktop() override;
  AgentDesktop(const AgentDesktop&) = delete;
  AgentDesktop& operator=(const AgentDesktop&) = delete;

  bool connect(const std::string& display);
  void disconnect();

  // With the GL context current: takes the newest picture and asks for the next one, which comes once something
  // changed. An invalid handle until the first one.
  TextureHandle update(TextureManager& textures);
  // With the GL context current, or after its loss with `contextLost`.
  void releaseTextures(TextureManager& textures, bool contextLost);

  // A place on the desktop, 0..1 from the top left.
  void movePointer(double x, double y);
  void button(std::uint32_t button, bool pressed);
  void scroll(const PointerEvent& event);

  void setKeymap(const std::string& text);
  void setModifiers(const WaylandSeat::ModifierMasks& masks);
  void key(std::uint32_t key, bool pressed);
  [[nodiscard]] bool holdsButton() const noexcept { return !m_buttons.empty(); }
  void releaseButtons();
  // Lifts every key and button that is down.
  void releaseInput();

  // What a paste there gives, and what any app there can read. It goes with this connection.
  void offerText(const std::string& text);

  void dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) override;

protected:
  void doAddPollFds(std::vector<pollfd>& fds) override;

private:
  struct Wire;
  struct Buffer;
  struct Paste {
    ipc::Fd fd;
    std::string text;
    std::size_t sent = 0;
  };

  void begin();
  void capture();
  void allocate(TextureManager& textures);
  [[nodiscard]] bool allocateGpu(TextureManager& textures);
  [[nodiscard]] bool allocateShared();
  void useMemory(const char* why);
  void dropBuffers();
  void lose(const char* why);

  Hooks m_hooks;
  std::unique_ptr<Wire> m_wire;
  std::vector<std::unique_ptr<Buffer>> m_buffers;
  std::vector<unsigned> m_deadTextures; // deleted with the next current context
  std::vector<Paste> m_pastes;
  std::string m_offered;
  std::string m_keymap;
  std::vector<std::uint32_t> m_keys;
  std::vector<std::uint32_t> m_buttons;
  WaylandSeat::ModifierMasks m_modifiers;
  TextureHandle m_uploaded; // the picture from shared memory
  Buffer* m_shown = nullptr;
  Buffer* m_fresh = nullptr; // filled, and not shown yet
  Buffer* m_filling = nullptr;
  bool m_gpu = true;
  bool m_lost = false;
};
