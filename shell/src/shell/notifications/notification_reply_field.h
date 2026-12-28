#pragma once

#include <functional>
#include <memory>
#include <string>

class AnimationManager;
class Flex;
class Input;
class Node;

// The reply row of a notification that takes an inline reply (rulebook §9.2 banner reply): a text field and the send
// button, off while the text is blank. Enter or send passes the text to onSend; Esc calls onCancel.
struct NotificationReplyFieldProps {
  Input** input = nullptr;
  // A draft the field starts with (a rebuilt list keeps the typed text).
  std::string text;
  float scale = 1.0F;
  std::function<void(const std::string&)> onChange = nullptr;
  std::function<void(const std::string&)> onSend = nullptr;
  std::function<void()> onCancel = nullptr;
};

[[nodiscard]] std::unique_ptr<Flex> notificationReplyField(const NotificationReplyFieldProps& props);
// Empties a field that notificationReplyField built and turns its send button off.
void clearNotificationReplyField(Flex& field);
// The buttons, the field and the "Sent" note take each other's place: the one that comes fades in.
void fadeInReplyPart(Node& part, AnimationManager* animations);
