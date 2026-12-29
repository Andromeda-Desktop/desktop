#include "system/accessibility_text.h"

#include "core/log.h"
#include "dbus/caller.h"
#include "protocols/bus_names.h"
#include "render/scene/accessible.h"
#include "render/scene/node.h"

#include <algorithm>
#include <optional>
#include <utility>

namespace {

  constexpr Logger kLog("accessibility-text");

  constexpr auto kAccessible = "org.a11y.atspi.Accessible";
  constexpr auto kComponent = "org.a11y.atspi.Component";
  constexpr auto kText = "org.a11y.atspi.Text";
  constexpr auto kProperties = "org.freedesktop.DBus.Properties";
  constexpr auto kNullPath = "/org/a11y/atspi/null";
  // AtspiCoordType window, AtspiTextGranularity line, AtspiRole password text, AtspiStateType showing.
  constexpr std::uint32_t kWindowCoordinates = 1;
  constexpr std::uint32_t kLineGranularity = 3;
  constexpr std::uint32_t kPasswordRole = 40;
  constexpr std::uint32_t kShowingState = 1U << 25U;
  // A tree deeper than this repeats itself.
  constexpr int kMaxDepth = 64;
  // Characters the card's five lines hold, those kept before the pointed one, and the most it is given.
  constexpr std::int32_t kCardChars = 120;
  constexpr std::int32_t kBeforeChars = 40;
  constexpr std::int32_t kMaxChars = 240;
  // The stand-in of an embedded object, such as a link inside a paragraph.
  constexpr std::string_view kObjectMark = "\xEF\xBF\xBC";

  using Reference = sdbus::Struct<std::string, sdbus::ObjectPath>;

  bool blank(char c) noexcept { return c == ' ' || c == '\n' || c == '\t' || c == '\r'; }

  bool clippedAway(const Node& node, float x, float y) {
    for (const Node* parent = node.parent(); parent != nullptr; parent = parent->parent()) {
      float localX = 0.0F;
      float localY = 0.0F;
      if (parent->clipChildren() && !Node::mapFromScene(parent, x, y, localX, localY)) {
        return true;
      }
    }
    return false;
  }

} // namespace

PointedText pointedLine(std::string_view line, std::int32_t offset) {
  std::string text(line);
  for (std::size_t at = text.find(kObjectMark); at != std::string::npos; at = text.find(kObjectMark, at)) {
    if (accessibleCharCount(std::string_view(text).substr(0, at)) < offset) {
      --offset;
    }
    text.erase(at, kObjectMark.size());
  }
  std::size_t first = 0;
  while (first < text.size() && blank(text[first])) {
    ++first;
  }
  std::size_t last = text.size();
  while (last > first && blank(text[last - 1])) {
    --last;
  }
  offset -= accessibleCharCount(std::string_view(text).substr(0, first));
  text = text.substr(first, last - first);
  if (text.empty()) {
    return {};
  }
  const std::int32_t count = accessibleCharCount(text);
  if (count <= kCardChars) {
    return {PointedText::Kind::Text, std::move(text)};
  }
  std::size_t from = accessibleByteOffset(text, std::max(0, std::min(offset, count - 1) - kBeforeChars));
  if (from != 0) {
    const std::size_t space = text.rfind(' ', from);
    if (space != std::string::npos && from - space <= static_cast<std::size_t>(kBeforeChars)) {
      from = space + 1;
    }
  }
  std::string shown = text.substr(from);
  shown.resize(accessibleByteOffset(shown, kMaxChars));
  return {PointedText::Kind::Text, from != 0 ? "\u2026" + shown : shown};
}

PointedText pointedInScene(const Node& root, float x, float y) {
  const std::vector<AccessibleEntry> tree = buildAccessibleTree(root);
  int at = 0;
  for (int next = 0; next >= 0;) {
    next = -1;
    // The last child paints on top.
    for (const int child : tree[static_cast<std::size_t>(at)].children) {
      const AccessibleEntry& entry = tree[static_cast<std::size_t>(child)];
      if (entry.showing && x >= entry.x && y >= entry.y && x < entry.x + entry.width && y < entry.y + entry.height
          && !clippedAway(*entry.node, x, y)) {
        next = child;
      }
    }
    if (next >= 0) {
      at = next;
    }
  }
  if (at == 0) {
    return {};
  }
  const Node& node = *tree[static_cast<std::size_t>(at)].node;
  const Accessible& accessible = *node.accessible();
  if (accessible.role == AccessibleRole::PasswordField) {
    return {PointedText::Kind::Secret, {}};
  }
  if (accessible.text && !accessible.text->empty()) {
    if (!accessible.offsetAtPoint) {
      return {};
    }
    if (const std::int32_t offset = accessible.offsetAtPoint(x, y); offset >= 0) {
      const TextPiece piece = accessibleTextAt(*accessible.text, offset, TextUnit::Line);
      if (PointedText line = pointedLine(piece.text, offset - piece.start); line.kind == PointedText::Kind::Text) {
        return line;
      }
    }
  }
  return pointedLine(accessibleName(node), 0);
}

AccessibilityText::~AccessibilityText() {
  cancel();
  if (m_enabled) {
    m_bus.detach(*this);
  }
}

void AccessibilityText::setEnabled(sdbus::IConnection& sessionBus, bool enabled) {
  if (enabled == m_enabled) {
    return;
  }
  m_enabled = enabled;
  if (enabled) {
    m_bus.attach(sessionBus, *this);
    return;
  }
  cancel();
  m_connection = nullptr;
  m_pids.clear();
  m_bus.detach(*this);
}

void AccessibilityText::accessibilityDisconnected() {
  finish({});
  cancel();
  m_connection = nullptr;
  m_pids.clear();
}

void AccessibilityText::ask(std::uint32_t pid, std::string title, std::int32_t x, std::int32_t y, Done done) {
  cancel();
  if (m_connection == nullptr) {
    done({});
    return;
  }
  m_query = std::make_unique<Query>();
  m_query->pid = pid;
  m_query->title = std::move(title);
  m_query->x = x;
  m_query->y = y;
  m_query->done = std::move(done);
  m_deadline.start(kDeadline, [this] { finish({}); });
  step([this] { findApps(); });
}

void AccessibilityText::cancel() {
  m_deadline.stop();
  m_query.reset();
}

void AccessibilityText::finish(const PointedText& result) {
  if (!asking()) {
    return;
  }
  m_deadline.stop();
  // The question stays until the next one: this may run inside one of its replies.
  std::exchange(m_query->done, nullptr)(result);
}

template <typename Step> void AccessibilityText::step(Step&& run) {
  try {
    run();
  } catch (const sdbus::Error& error) {
    kLog.debug("cannot read the text: {}", error.getMessage());
    finish({});
  }
}

template <typename Then, typename... Args>
void AccessibilityText::call(
    const Ref& object, const char* interfaceName, const char* method, Then then, Args&&... args
) {
  m_query->proxies.push_back(
      sdbus::createProxy(*m_connection, sdbus::ServiceName{object.app}, sdbus::ObjectPath{object.path})
  );
  m_query->proxies.back()
      ->callMethodAsync(method)
      .onInterface(interfaceName)
      .withArguments(std::forward<Args>(args)...)
      .uponReplyInvoke(std::move(then));
}

void AccessibilityText::findApps() {
  call(
      {"org.a11y.atspi.Registry", "/org/a11y/atspi/accessible/root"}, kAccessible, "GetChildren",
      [this](std::optional<sdbus::Error> error, std::vector<Reference> apps) {
        if (!asking()) {
          return;
        }
        if (error) {
          finish({});
          return;
        }
        for (const Reference& app : apps) {
          m_query->apps.push_back({app.get<0>(), app.get<1>()});
        }
        step([this] { findPids(); });
      }
  );
}

void AccessibilityText::findPids() {
  std::vector<std::string> unknown;
  for (const Ref& app : m_query->apps) {
    if (!m_pids.contains(app.app) && std::ranges::find(unknown, app.app) == unknown.end()) {
      unknown.push_back(app.app);
    }
  }
  if (unknown.empty()) {
    findWindows();
    return;
  }
  m_query->pending = static_cast<int>(unknown.size());
  m_query->proxies.push_back(
      sdbus::createProxy(
          *m_connection, sdbus::ServiceName{busname::kDaemon}, sdbus::ObjectPath{busname::kDaemonPath}
      )
  );
  sdbus::IProxy& daemon = *m_query->proxies.back();
  for (const std::string& name : unknown) {
    findPeerPid(daemon, name, [this, name](std::optional<std::uint32_t> pid) {
      if (!asking()) {
        return;
      }
      if (pid.has_value()) {
        m_pids.insert_or_assign(name, *pid);
      }
      if (--m_query->pending == 0) {
        step([this] { findWindows(); });
      }
    });
  }
}

void AccessibilityText::findWindows() {
  std::erase_if(m_query->apps, [this](const Ref& app) {
    const auto pid = m_pids.find(app.app);
    return pid == m_pids.end() || pid->second != m_query->pid;
  });
  if (m_query->apps.empty()) {
    finish({});
    return;
  }
  m_query->pending = static_cast<int>(m_query->apps.size());
  for (const Ref& app : m_query->apps) {
    call(
        app, kAccessible, "GetChildren",
        [this, name = app.app](std::optional<sdbus::Error> error, std::vector<Reference> windows) {
          if (!asking()) {
            return;
          }
          if (!error) {
            for (const Reference& window : windows) {
              m_query->windows.push_back({.object = {window.get<0>(), window.get<1>()}, .name = {}});
            }
          }
          if (--m_query->pending != 0) {
            return;
          }
          step([this] {
            // Name and state of each window, then the choice.
            m_query->pending = static_cast<int>(m_query->windows.size()) * 2;
            if (m_query->pending == 0) {
              finish({});
              return;
            }
            for (std::size_t i = 0; i < m_query->windows.size(); ++i) {
              const Ref object = m_query->windows[i].object;
              call(
                  object, kProperties, "Get",
                  [this, i](std::optional<sdbus::Error> failed, sdbus::Variant value) {
                    if (!asking()) {
                      return;
                    }
                    if (!failed && value.containsValueOfType<std::string>()) {
                      m_query->windows[i].name = value.get<std::string>();
                    }
                    if (--m_query->pending == 0) {
                      step([this] { chooseWindow(); });
                    }
                  },
                  std::string(kAccessible), std::string("Name")
              );
              call(
                  object, kAccessible, "GetState",
                  [this, i](std::optional<sdbus::Error> failed, std::vector<std::uint32_t> states) {
                    if (!asking()) {
                      return;
                    }
                    m_query->windows[i].showing
                        = !failed && !states.empty() && (states.front() & kShowingState) != 0;
                    if (--m_query->pending == 0) {
                      step([this] { chooseWindow(); });
                    }
                  }
              );
            }
          });
        }
    );
  }
}

void AccessibilityText::chooseWindow() {
  std::vector<const Window*> matches;
  for (const Window& window : m_query->windows) {
    if (window.name == m_query->title) {
      matches.push_back(&window);
    }
  }
  // A process with one window needs no title to tell it.
  if (matches.empty() && m_query->windows.size() == 1) {
    matches.push_back(&m_query->windows.front());
  }
  if (matches.size() > 1) {
    std::erase_if(matches, [](const Window* window) { return !window->showing; });
  }
  // Two windows of one name: either could be under the pointer, and the other one's text would be wrong.
  if (matches.size() != 1) {
    finish({});
    return;
  }
  visit(matches.front()->object, 0);
}

void AccessibilityText::visit(const Ref& object, int depth) {
  m_query->pending = 2;
  m_query->roleKnown = false;
  m_query->child = {};
  const auto answered = [this, object, depth] {
    if (--m_query->pending != 0) {
      return;
    }
    const Ref child = m_query->child;
    if (!m_query->roleKnown) {
      finish({});
    } else if (m_query->role == kPasswordRole) {
      finish({PointedText::Kind::Secret, {}});
    } else if (!child.app.empty() && child.path != kNullPath && child != object && depth < kMaxDepth) {
      step([this, child, depth] { visit(child, depth + 1); });
    } else if (depth == 0) {
      finish({}); // nothing of the window there, and its title is not the text under the pointer
    } else {
      step([this, object] { readObject(object); });
    }
  };
  call(object, kAccessible, "GetRole", [this, answered](std::optional<sdbus::Error> error, std::uint32_t role) {
    if (!asking()) {
      return;
    }
    m_query->roleKnown = !error;
    m_query->role = role;
    answered();
  });
  call(
      object, kComponent, "GetAccessibleAtPoint",
      [this, answered](std::optional<sdbus::Error> error, Reference child) {
        if (!asking()) {
          return;
        }
        // An object without the interface is the last one there.
        if (!error) {
          m_query->child = {child.get<0>(), child.get<1>()};
        }
        answered();
      },
      m_query->x, m_query->y, kWindowCoordinates
  );
}

void AccessibilityText::readObject(const Ref& object) {
  call(
      object, kAccessible, "GetInterfaces",
      [this, object](std::optional<sdbus::Error> error, std::vector<std::string> interfaces) {
        if (!asking()) {
          return;
        }
        if (error) {
          finish({});
          return;
        }
        step([this, &object, &interfaces] {
          if (std::ranges::find(interfaces, kText) == interfaces.end()) {
            readName(object);
            return;
          }
          call(
              object, kText, "GetOffsetAtPoint",
              [this, object](std::optional<sdbus::Error> failed, std::int32_t offset) {
                if (!asking()) {
                  return;
                }
                if (failed) {
                  finish({});
                } else if (offset < 0) {
                  step([this, &object] { readName(object); });
                } else {
                  step([this, &object, offset] { readLine(object, offset); });
                }
              },
              m_query->x, m_query->y, kWindowCoordinates
          );
        });
      }
  );
}

void AccessibilityText::readLine(const Ref& object, std::int32_t offset) {
  call(
      object, kText, "GetStringAtOffset",
      [this, object, offset](
          std::optional<sdbus::Error> error, std::string line, std::int32_t start, std::int32_t /*end*/
      ) {
        if (!asking()) {
          return;
        }
        if (error) {
          finish({});
          return;
        }
        if (const PointedText shown = pointedLine(line, offset - start); shown.kind == PointedText::Kind::Text) {
          finish(shown);
        } else {
          step([this, &object] { readName(object); });
        }
      },
      offset, kLineGranularity
  );
}

void AccessibilityText::readName(const Ref& object) {
  call(
      object, kProperties, "Get",
      [this](std::optional<sdbus::Error> error, sdbus::Variant value) {
        if (!asking()) {
          return;
        }
        finish(
            !error && value.containsValueOfType<std::string>() ? pointedLine(value.get<std::string>(), 0)
                                                               : PointedText{}
        );
      },
      std::string(kAccessible), std::string("Name")
  );
}
