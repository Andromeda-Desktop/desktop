#pragma once

#include "dbus/picture_text/picture_text_client.h"

#include <functional>
#include <memory>
#include <string>

// The notice for a script that is not on this computer: its name, its size and Download (docs/copy-text.md §1).
namespace script_notice {

  // Shows the app's short message, with an optional button.
  using Show = std::function<void(std::string text, std::string actionLabel, std::function<void()> action)>;
  // A message of the caller's own around the model's title and size.
  using Words = std::function<std::string(const std::string& script, const std::string& size)>;

  // Offers the model `name`, under `words` or "{script}: not on this computer yet, {size}". `otherwise` shows when
  // there is nothing to download, and nothing when it is empty. Nothing shows once `alive` expired. `client` outlives
  // the message.
  void offer(
      picture_text::Client& client, std::string name, Words words, std::string otherwise,
      std::weak_ptr<const void> alive, Show show
  );

} // namespace script_notice
