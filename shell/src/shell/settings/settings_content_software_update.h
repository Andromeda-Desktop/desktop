#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class Flex;
class SoftwareUpdateService;
enum class SoftwareUpdateChannel;

namespace settings {

  struct SoftwareUpdateActions {
    std::function<void()> check;
    std::function<void()> markNewsRead;
    std::function<void()> upgrade;
    std::function<void()> upgradeAndromeda;
    // Try Again: the last update, full or Andromeda-only.
    std::function<void()> retry;
    // Accept and Update: "yes" to the questions of a NeedsChoice result.
    std::function<void()> accept;
    // "Yes" to what the newer version of one app wants.
    std::function<void(const std::string& id)> allowApp;
    std::function<void(bool enable)> scheduleTonight;
    std::function<void()> restart;
    std::function<void(const std::string& url)> openLink;
    // Opens a list or a failure of this page: `what` is a group ("system"), "error:<source>" or "history:<time>".
    std::function<void(const std::string& title, const std::string& what)> openDetail;
    std::function<void(const std::string& text)> copy;
    std::function<void(bool on)> setCheckDaily;
    std::function<void(SoftwareUpdateChannel)> setChannel;
    // Shows or hides the technical text of a failure; `failure` is the key addSoftwareUpdate takes back.
    std::function<void(const std::string& failure)> toggleDetails;
  };

  // The newest unread news, with Open and I Have Read This; nothing without news. The card it added, else null.
  Flex* addUpdateNews(
      Flex& content, float scale, const SoftwareUpdateService& service, const SoftwareUpdateActions& actions
  );

  // Settings › Software Update (.agent/DESIGN.md "Software Update page (U3)", direction A). `detail` non-empty shows
  // what SoftwareUpdateActions::openDetail opened. `hookFailures`: (event, script) of user hooks that failed.
  void addSoftwareUpdate(
      Flex& content, float scale, const SoftwareUpdateService* service, std::string_view detail,
      std::string_view shownDetails, const std::vector<std::pair<std::string, std::string>>& hookFailures,
      bool checkDaily, bool options, const SoftwareUpdateActions& actions
  );

} // namespace settings
