#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <vector>

namespace shell {

  enum class ChromeEdge : std::uint8_t { Top, Bottom, Left, Right };

  struct ChromeOffset {
    float dx = 0.0F;
    float dy = 0.0F;
    friend bool operator==(const ChromeOffset&, const ChromeOffset&) = default;
  };

  // Full surface extent plus the margin toward the anchored edge, signed toward that edge.
  [[nodiscard]] ChromeOffset chromeEdgeOffset(ChromeEdge edge, float surfaceWidth, float surfaceHeight, float edgeMargin);

  enum class ChromeRole : std::uint8_t { Bar, Dock };

  struct ChromeArrivalPlan {
    bool animate = false;
    bool translate = false;
    float delayMs = 0.0F;
  };

  // Motion off: arrive at rest. Reduced motion: opacity only, no stagger. Otherwise bars and the dock arrive after their
  // motion.chrome_*_delay_ms tokens. The speed multiplier divides every delay.
  [[nodiscard]] ChromeArrivalPlan chromeArrivalPlan(ChromeRole role, bool motionEnabled, bool reduced, float speed);

  struct ChromeRetirePlan {
    bool animate = false;
    bool translate = false;
  };

  [[nodiscard]] ChromeRetirePlan chromeRetirePlan(bool motionEnabled, bool reduced);

  // Owns the lifetime of instances that are leaving. The owner keeps the instances; this tracks ids and states and
  // decides when each retiring instance is destroyed: when its exit ends for any reason, at once when motion is off,
  // when its output goes away, and on dispose. A callback that arrives after the instance or the owner is gone does
  // nothing.
  class ChromeTransition {
  public:
    using Id = std::uint64_t;
    enum class State : std::uint8_t { Arriving, Resting, Retiring };
    enum class EndReason : std::uint8_t { Finished, Retargeted, Cancelled };
    using Finish = std::function<void(EndReason)>;

    struct Hooks {
      std::function<bool()> motionEnabled;
      // Starts the exit and calls finish when it ends. Returns false when it cannot animate; the instance is then
      // destroyed at once.
      std::function<bool(Id, Finish)> animateOut;
      std::function<void(Id)> destroy;
    };

    explicit ChromeTransition(Hooks hooks);
    ~ChromeTransition();
    ChromeTransition(const ChromeTransition&) = delete;
    ChromeTransition& operator=(const ChromeTransition&) = delete;

    // A new instance on this output. It arrives when motion is on, otherwise it is at rest.
    Id add(std::uint32_t output);
    void arrived(Id id);
    // Moves a live instance into the exit. Retiring or unknown ids are ignored.
    void retire(Id id);
    // Retires every arriving or resting instance on the output, so only one live set exists per output.
    void retireLive(std::uint32_t output);
    // The owner destroyed this instance itself (live or retiring).
    void forget(Id id);
    // The output is gone: retiring instances on it are destroyed at once, live records are dropped.
    void outputGone(std::uint32_t output);
    // Destroys at once every retiring instance whose output fails outputPresent.
    void retiringOutputsGone(const std::function<bool(std::uint32_t)>& outputPresent);
    // Destroys every retiring instance at once. Callbacks for them do nothing afterwards.
    void flushRetiring();
    // flushRetiring and drop every record. Nothing fires after this.
    void dispose();

    [[nodiscard]] bool contains(Id id) const;
    [[nodiscard]] State state(Id id) const;
    [[nodiscard]] std::vector<Id> live(std::uint32_t output) const;
    [[nodiscard]] std::size_t retiringCount() const;

  private:
    struct Record {
      std::uint32_t output = 0;
      State state = State::Resting;
    };

    void finish(Id id);
    void destroyNow(Id id);

    Hooks m_hooks;
    std::map<Id, Record> m_records;
    Id m_nextId = 1;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };

} // namespace shell
