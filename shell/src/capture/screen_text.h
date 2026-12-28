#pragma once

#include "capture/capture_selection.h"
#include "compositors/screencopy_capture.h"
#include "dbus/picture_text/picture_text_client.h"
#include "picture_text/picture_text_models.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace capture {

  // What is copied: the text in a frame, or the block of text under a click.
  using TextTarget = std::variant<LogicalRect, capture_selection::Point>;

  // Reads the text of the held screens (docs/copy-text.md): from the start on, so that a frame over them can be marked
  // while it is drawn, and after copy() only as far as the target needs. The pixels and the text stay in memory.
  class ScreenText {
  public:
    // The service takes this many pictures of one caller at once.
    static constexpr std::size_t kMostReads = 4;

    struct Hooks {
      // Hands over the held pixels of a screen, upright; nothing when there are none. `done` runs once.
      std::function<void(const std::string& output, std::function<void(std::optional<ScreencopyImage>)> done)> pixels;
      // What marks() or summary() return changed.
      std::function<void()> changed;
      // After copy(): the held screens are not needed any more.
      std::function<void()> letGo;
      // The one answer to copy(), unless stop() or another start() comes first.
      std::function<void(PictureTextRead)> copied;
      std::function<bool()> keepBreaks;
    };

    struct Summary {
      // With text in the frame.
      std::size_t lines = 0;
      // Not every screen under the frame has said where its text is.
      bool looking = false;
      bool operator==(const Summary&) const = default;
    };

    ScreenText(picture_text::Client& client, Hooks hooks);
    ~ScreenText();
    ScreenText(const ScreenText&) = delete;
    ScreenText& operator=(const ScreenText&) = delete;

    // The screens are held. Ends what an earlier start() began.
    void start(std::vector<capture_selection::Screen> screens);
    // The text in the frame is read first.
    void follow(const std::optional<LogicalRect>& frame);
    // False when it is known that no text is under the point.
    [[nodiscard]] bool hasText(capture_selection::Point point) const;
    void copy(const TextTarget& target);
    // The screens are not held any more: ends what still needs them.
    void stillGone();
    // Ends everything; nothing is copied.
    void stop();

    // Where the text in the frame is on one screen, in the screen's own logical pixels.
    [[nodiscard]] std::vector<picture_text::Quad> marks(const std::string& output, const LogicalRect& frame) const;
    [[nodiscard]] Summary summary(const LogicalRect& frame) const;

  private:
    using ReadId = picture_text::Client::ReadId;

    // How far the text of one screen is.
    struct Grabbing {};
    struct Queued {
      ScreencopyImage image;
    };
    struct Reading {
      ReadId read = 0;
      // The places of the lines are known.
      bool found = false;
      // The lines that the last focus() was for.
      std::vector<std::uint32_t> focus = {};
    };
    // Every line of the target is read; the names of missing scripts are on their way.
    struct Closing {
      ReadId read = 0;
    };
    struct Ended {
      picture_text::End end = picture_text::End::Done;
      std::vector<std::string> missing = {};
    };
    struct Source {
      std::string output;
      LogicalRect logical;
      // Of the picture that was read; the places of the lines are its pixels.
      int width = 0;
      int height = 0;
      std::vector<picture_text::Line> lines = {};
      std::variant<Grabbing, Queued, Reading, Closing, Ended> progress = Grabbing{};
    };

    struct Idle {};
    struct Following {
      std::vector<Source> sources;
      std::optional<LogicalRect> frame = {};
    };
    // After copy(), while pixels of the target are still on their way.
    struct Taking {
      std::vector<Source> sources;
      TextTarget target;
    };
    // The same with all pixels here.
    struct Finishing {
      std::vector<Source> sources;
      TextTarget target;
    };
    using Phase = std::variant<Idle, Following, Taking, Finishing>;

    [[nodiscard]] static picture_text::Box pixels(const Source& source, const LogicalRect& area);
    [[nodiscard]] static picture_text::Point pixel(const Source& source, capture_selection::Point point);
    [[nodiscard]] static std::vector<const picture_text::Line*> wanted(const Source& source, const TextTarget& target);
    [[nodiscard]] static std::string text(const Source& source, const TextTarget& target, bool keepBreaks);
    [[nodiscard]] static bool complete(const Source& source, const TextTarget& target);
    [[nodiscard]] static bool unreadable(const Source& source, const TextTarget& target);

    [[nodiscard]] std::vector<Source>* sources();
    [[nodiscard]] const std::vector<Source>* sources() const;
    [[nodiscard]] Source* source(std::uint64_t run, const std::string& output);
    [[nodiscard]] std::optional<TextTarget> target() const;

    void grabbed(const std::string& output, std::optional<ScreencopyImage> image);
    void ended(Source& source, picture_text::End how, std::vector<std::string> missing);
    void startReads();
    void focus(Source& source, const TextTarget& target);
    void release(Source& source);
    void advance();
    void deliver(const Finishing& finishing);

    picture_text::Client& m_client;
    Hooks m_hooks;
    Phase m_phase;
    // Of the last start(): what an earlier one asked for finds nothing here.
    std::uint64_t m_run = 0;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };

} // namespace capture
