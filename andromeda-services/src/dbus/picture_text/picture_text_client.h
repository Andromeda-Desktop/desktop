#pragma once

#include "dbus/model_state.h"
#include "dbus/picture_text/picture_text.h"

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace picture_text {

  enum class PixelFormat : std::uint8_t { Bgrx, Bgra, Rgba, Rgb };

  // `pixels` holds `height` rows of `stride` bytes; read() copies them before it returns.
  struct Picture {
    std::span<const std::uint8_t> pixels;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t stride = 0;
    PixelFormat format = PixelFormat::Rgba;
  };
  // The service reads no larger picture: a caller scales it first.
  inline constexpr std::uint64_t kMaxPixels = 64'000'000;

  // In pixels of the picture handed over.
  struct Area {
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
  };

  // How one read ended. Unavailable: the service is not installed, cannot start, or left the bus.
  enum class End : std::uint8_t { Done, Stopped, Failed, Unavailable, TooLarge, BadPicture, Busy, NotAllowed };
  enum class Error : std::uint8_t { Unavailable, NotAllowed, Included, Failed };

  struct Reading {
    // Every line of the picture so far, in reading order, each time some arrived.
    std::function<void(const std::vector<Line>&)> lines;
    // The last call. `missing`: models that are not on this computer and whose scripts the picture seems to have.
    std::function<void(End, const std::vector<std::string>& missing)> ended;
  };

  struct Model {
    std::string name;
    std::vector<std::string> scripts;
    std::string title;
    std::string licence;
    std::string author;
    std::uint64_t size = 0;
    ModelState state = ModelState::Absent;
    std::uint64_t loaded = 0;
    bool operator==(const Model&) const = default;
  };
  using Models = std::function<void(std::expected<std::vector<Model>, Error>)>;
  // `failure`: why a download ended without the model. An empty name: the service went away.
  using ModelChanged = std::function<
      void(const std::string& name, ModelState state, std::uint64_t loaded, std::optional<ModelFailure> failure)>;

  // What a caller asks of org.andromeda.PictureText1 (system/data/org.andromeda.PictureText1.xml).
  class Client {
  public:
    // The names a list of downloadable models takes from its client.
    using Model = picture_text::Model;
    using Error = picture_text::Error;
    // Never 0, never used twice.
    using ReadId = std::uint64_t;

    virtual ~Client() = default;

    // No callback runs before this returns. Empty `scripts`: all that are ready.
    virtual ReadId read(const Picture& picture, const std::vector<std::string>& scripts, Reading reading) = 0;
    // Lines that touch `area` come first; the last call counts.
    virtual void focus(ReadId id, const Area& area) = 0;
    // Ends the read: none of its callbacks run afterwards.
    virtual void stop(ReadId id) = 0;
    // Reads nothing more; `ended` still runs, with what is missing so far.
    virtual void finish(ReadId id) = 0;

    virtual void models(Models done) = 0;
    virtual void download(const std::string& name, std::function<void(std::optional<Error>)> done) = 0;
    virtual void remove(const std::string& name, std::function<void(std::optional<Error>)> done) = 0;
    // Empty: the model signals are not followed.
    virtual void setModelListener(ModelChanged listener) = 0;
  };

} // namespace picture_text
