#pragma once

#include "compare_list.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

class AppLoop;
class Flex;

namespace preview {
  class HelperClient;
  class SharedFd;
} // namespace preview

namespace viewer {

  class ViewerWindow;

  // Two versions of a document side by side: where they differ, which difference is in hand, and scrolling that keeps the
  // same words level. Both windows outlive it.
  class Comparison {
  public:
    // `ended`: the button in the bar puts the comparing away.
    Comparison(AppLoop& loop, ViewerWindow& older, ViewerWindow& newer, std::function<void()> ended);
    ~Comparison();
    Comparison(const Comparison&) = delete;
    Comparison& operator=(const Comparison&) = delete;

    [[nodiscard]] ViewerWindow& side(std::size_t i) const { return *m_docs[i]; }
    // Nothing while a document is being changed.
    [[nodiscard]] const CompareList* list() const { return m_list && !m_stale ? &*m_list : nullptr; }
    [[nodiscard]] std::optional<std::size_t> current() const { return m_current; }
    // A document changed. They are compared again() once it is only read.
    void changed();
    void again();
    void step(int by);
    // `side` was scrolled by hand: the other one follows.
    void scrolled(std::size_t side);
    // The differences, and the way through them, for the bar of the newer version.
    void addTools(Flex& bar, bool wide, float scale);

  private:
    void start();
    void ask();
    void askLooks(std::size_t pair);
    void dropHelper();
    void failed();
    void told(); // both draw again
    // The pages up to this pair are looked at.
    void begin(std::size_t pair);
    void show(std::size_t index);

    AppLoop& m_loop;
    std::array<ViewerWindow*, 2> m_docs;
    std::function<void()> m_ended;
    std::unique_ptr<preview::HelperClient> m_helper;
    std::array<std::shared_ptr<preview::SharedFd>, 2> m_files;
    std::optional<CompareList> m_list;
    std::optional<std::size_t> m_current;
    bool m_looking = false; // pages are still being looked at
    bool m_begin = true; // nothing was found yet: the first change comes into view by itself
    bool m_failed = false;
    bool m_stale = false; // a document is not the one that was compared
    bool m_following = false; // one moves because the other did
    std::uint64_t m_generation = 0;
    std::chrono::steady_clock::time_point m_since; // the words are known
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

} // namespace viewer
