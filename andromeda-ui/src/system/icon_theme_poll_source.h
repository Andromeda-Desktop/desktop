#pragma once

#include "core/poll_source.h"

#include <cstdint>
#include <functional>
#include <memory>

// Re-checks the icon theme when something that decides it changes: a theme installed or removed, the GTK settings
// files, or dconf's database behind GSettings. Nothing runs while nothing changes.
class DirectoryWatcher;

class IconThemePollSource final : public PollSource {
public:
  enum class Scope : std::uint8_t {
    Content, // the theme choice, installed themes and every icon in them
    Choice,  // only which theme the user picks; nothing is read until a lookup has loaded the theme
  };

  explicit IconThemePollSource(DirectoryWatcher& dirs, Scope scope = Scope::Content);
  ~IconThemePollSource() override;

  IconThemePollSource(const IconThemePollSource&) = delete;
  IconThemePollSource& operator=(const IconThemePollSource&) = delete;

  // Reads the theme and watches its folders, over a thousand with Scope::Content. Before the first icon lookup.
  void start();
  void setChangeCallback(std::function<void()> callback);
  [[nodiscard]] int pollTimeoutMs() const override;
  void dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) override;

protected:
  void doAddPollFds(std::vector<pollfd>& fds) override;

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};
