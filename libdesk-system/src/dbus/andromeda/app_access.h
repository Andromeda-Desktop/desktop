#pragma once

#include <string>
#include <vector>

// What an app reaches without asking, in plain words: for the store, and for updates that want more.
namespace app_access {

  // One thing an app may touch without asking, as a list shows it.
  struct Access {
    std::string glyph;
    std::string label;
    // The service's words behind the row, without ":ro"; the switch takes or gives back all of them.
    std::vector<std::string> words;
    // The row reaches past the app's own box so far that the box protects little.
    bool wide = false;
    // Not the store's to take away.
    bool fixed = false;
  };

  // The rows for the words of StoreOffer::permissions, the widest first.
  [[nodiscard]] std::vector<Access> list(const std::vector<std::string>& permissions);
  // The widest of them and how many more ("All your files and 2 more"); empty for none.
  [[nodiscard]] std::string line(const std::vector<std::string>& permissions);
  // Each of them, for a place that asks for a yes: "Your home folder; Internet".
  [[nodiscard]] std::string all(const std::vector<std::string>& permissions);

} // namespace app_access
