#pragma once

#include "picture_text/picture_text_client.h"
#include "shell/live_activity/live_activity_island.h"

#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <variant>
#include <vector>

// How one read of a picture ended: Ended of org.andromeda.PictureText1 with the read lines put together.
struct PictureTextRead {
  enum class End : std::uint8_t { Done, Stopped, Failed };
  End end = End::Done;
  std::string text;                 // joined as Keep Line Breaks says
  std::vector<std::string> missing; // names of the script models the picture seems to need
};

// Copying the text of a picture, from the end of a read to the island's notices. Draws nothing.
class CopyText {
public:
  struct Hooks {
    // Puts the text on the clipboard; false when that did not work.
    std::function<bool(const std::string&)> copy;
    // Empty: no Read Aloud.
    std::function<void(const std::string&)> readAloud;
    // Settings at Text in Pictures.
    std::function<void()> openSettings;
    // What notice() or download() return changed. May run from a button of the card it returned.
    std::function<void()> changed;
    // Calls tick() after this long; none cancels.
    std::function<void(std::optional<std::chrono::milliseconds>)> wake;
  };

  CopyText(PictureTextModels& models, Hooks hooks);
  ~CopyText();
  CopyText(const CopyText&) = delete;
  CopyText& operator=(const CopyText&) = delete;

  // A stopped read changes nothing. Else the notices of this read take the place of earlier ones.
  void copyTextResult(PictureTextRead read);
  // Reading text from the screen cannot be started here.
  void reportUnavailable();
  // The list of script models changed.
  void modelsChanged();
  // A download ended without its script, whoever started it. Silent while Settings shows the list.
  void downloadFailed(const std::string& model, ModelFailure failure);
  // The time of the shown notice is over.
  void tick();

  // The card that answers what the user just did; it leaves by itself.
  [[nodiscard]] std::optional<LiveActivity> notice();
  // The card of a script download that runs, which stays until it ends.
  [[nodiscard]] std::optional<LiveActivity> download();

private:
  struct Copied {
    std::string text;
  };
  struct NoText {};
  struct Unreadable {};
  struct NotCopied {};
  struct Unavailable {};
  struct Script {
    std::string model;
  };
  struct DownloadFailed {
    std::string model;
    ModelFailure failure;
  };
  using Notice = std::variant<Copied, NoText, Unreadable, NotCopied, Unavailable, Script, DownloadFailed>;

  void show(std::deque<Notice> notices);
  void next();
  // Drops a script that needs no notice, runs the timer of the shown one and follows the models while one needs them.
  void settle();
  // A notice about a script waits for the list: its title is the service's.
  [[nodiscard]] static bool needsModels(const Notice& notice);
  [[nodiscard]] const PictureTextClient::Model* shownModel() const;
  [[nodiscard]] bool downloading() const;
  [[nodiscard]] std::optional<LiveActivity> card();
  [[nodiscard]] std::optional<LiveActivity> scriptCard(const Script& script);
  [[nodiscard]] std::optional<LiveActivity> failureCard(const DownloadFailed& failed);
  // A click on a card about a script: Settings at Text in Pictures.
  [[nodiscard]] std::function<void(wl_output*)> opensSettings();

  PictureTextModels& m_models;
  Hooks m_hooks;
  // The front one shows.
  std::deque<Notice> m_notices;
  bool m_timed = false;
  bool m_held = false;
  // Grows when another notice takes the front: the buttons of an earlier card then do nothing.
  std::uint64_t m_shown = 0;
};
