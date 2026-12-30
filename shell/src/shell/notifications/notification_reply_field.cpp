#include "shell/notifications/notification_reply_field.h"

#include "i18n/i18n.h"
#include "render/animation/animation_manager.h"
#include "tokens/field.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/input.h"
#include "ui/style.h"
#include "util/string_utils.h"

#include <xkbcommon/xkbcommon-keysyms.h>

std::unique_ptr<Flex> notificationReplyField(const NotificationReplyFieldProps& props) {
  const float s = props.scale;
  const float h = Tokens::componentFieldHeight * s;
  auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
  Button* send = nullptr;
  Input* input = nullptr;
  row->addChild(ui::input({
      .out = &input,
      .placeholder = i18n::tr("notifications.inline-reply.placeholder"),
      .controlHeight = h,
      .surfaceRole = ColorRole::Fill2,
      .flexGrow = 1.0F,
      .configure = [s](Input& field) { field.setFrameRadius(Style::scaledRadius(Tokens::componentFieldRadius, s)); },
  }));
  row->addChild(ui::button({
      .out = &send,
      .glyph = "arrow-up",
      .glyphSize = Tokens::sizeSymbol * s,
      .controlHeight = h,
      .enabled = false,
      .variant = ButtonVariant::Primary,
      .tooltip = i18n::tr("notifications.inline-reply.send"),
      .radius = h * 0.5F,
      .width = h,
      .height = h,
  }));
  const auto submit = [onSend = props.onSend](const std::string& text) {
    if (!StringUtils::isBlank(text) && onSend) {
      onSend(text);
    }
  };
  input->setOnChange([send, onChange = props.onChange](const std::string& text) {
    send->setEnabled(!StringUtils::isBlank(text));
    if (onChange) {
      onChange(text);
    }
  });
  input->setOnSubmit(submit);
  input->setOnKeyEvent([onCancel = props.onCancel](std::uint32_t sym, std::uint32_t /*modifiers*/) {
    if (sym != XKB_KEY_Escape || !onCancel) {
      return false;
    }
    onCancel();
    return true;
  });
  send->setOnClick([input, submit] { submit(input->value()); });
  if (!props.text.empty()) {
    input->setValue(props.text);
    send->setEnabled(!StringUtils::isBlank(props.text));
  }
  if (props.input != nullptr) {
    *props.input = input;
  }
  return row;
}

void clearNotificationReplyField(Flex& field) {
  for (const auto& child : field.children()) {
    if (auto* input = dynamic_cast<Input*>(child.get()); input != nullptr) {
      input->setValue("");
    } else if (auto* send = dynamic_cast<Button*>(child.get()); send != nullptr) {
      send->setEnabled(false);
    }
  }
}

void fadeInReplyPart(Node& part, AnimationManager* animations) {
  if (animations == nullptr) {
    return;
  }
  part.setOpacity(0.0F);
  animations->animateSpring(
      0.0F, 1.0F, Style::spring(Tokens::springFade), [&part](float v) { part.setOpacity(v); }, {}, &part, 0.0F, Unit::Opacity
  );
}
