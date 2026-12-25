#pragma once

#include "core/timer_manager.h"
#include "system/accessibility_bus.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

class Node;

// What lies under the pointer, as far as accessibility can tell.
struct PointedText {
  enum class Kind : std::uint8_t {
    Text,    // `text` says it
    Secret,  // a password field: nothing of it is shown, neither as text nor enlarged
    Unknown, // accessibility is silent there
  };
  Kind kind = Kind::Unknown;
  std::string text;
  bool operator==(const PointedText&) const = default;
};

// What the card shows of `line` for the character at `offset`: a long line starts shortly before it.
[[nodiscard]] PointedText pointedLine(std::string_view line, std::int32_t offset);

// The text at a surface-local point of one of our own scenes.
[[nodiscard]] PointedText pointedInScene(const Node& root, float x, float y);

// Reads the text at a point of another program's window over the accessibility bus, one question at a time.
class AccessibilityText final : public AccessibilityBus::Client {
public:
  using Done = std::function<void(const PointedText&)>;
  // Inside the compositor's 100 ms, with room for the answer and the card.
  static constexpr std::chrono::milliseconds kDeadline{80};

  explicit AccessibilityText(AccessibilityBus& bus) : m_bus(bus) {}
  ~AccessibilityText();
  AccessibilityText(const AccessibilityText&) = delete;
  AccessibilityText& operator=(const AccessibilityText&) = delete;

  // Off: detached from the bus.
  void setEnabled(sdbus::IConnection& sessionBus, bool enabled);
  // `x`, `y`: window coordinates of the window `title` of process `pid`. Replaces the question in flight, which is never
  // answered. `done` may run before ask() returns, and must not ask again from within.
  void ask(std::uint32_t pid, std::string title, std::int32_t x, std::int32_t y, Done done);
  void cancel();

  void accessibilityConnected(sdbus::IConnection& bus) override { m_connection = &bus; }
  void accessibilityDisconnected() override;

private:
  struct Ref {
    std::string app; // bus name
    std::string path;
    bool operator==(const Ref&) const = default;
  };
  struct Window {
    Ref object;
    std::string name;
    bool showing = false;
  };
  struct Query {
    std::uint32_t pid = 0;
    std::string title;
    std::int32_t x = 0;
    std::int32_t y = 0;
    Done done; // empty once answered
    // They live as long as the question, so a reply never outlives it.
    std::vector<std::unique_ptr<sdbus::IProxy>> proxies;
    int pending = 0;
    std::vector<Ref> apps;
    std::vector<Window> windows;
    // The object being visited, and what it said.
    bool roleKnown = false;
    std::uint32_t role = 0;
    Ref child;
  };

  template <typename Then, typename... Args>
  void call(const Ref& object, const char* interfaceName, const char* method, Then then, Args&&... args);
  // Runs one step of the question; a bus error ends it.
  template <typename Step> void step(Step&& run);
  [[nodiscard]] bool asking() const { return m_query != nullptr && m_query->done != nullptr; }
  void findApps();
  void findPids();
  void findWindows();
  void chooseWindow();
  void visit(const Ref& object, int depth);
  void readObject(const Ref& object);
  void readLine(const Ref& object, std::int32_t offset);
  void readName(const Ref& object);
  void finish(const PointedText& result);

  AccessibilityBus& m_bus;
  bool m_enabled = false;
  sdbus::IConnection* m_connection = nullptr;
  // Unique bus names are never reused, so their process is asked once.
  std::unordered_map<std::string, std::uint32_t> m_pids;
  std::unique_ptr<Query> m_query;
  Timer m_deadline;
};
