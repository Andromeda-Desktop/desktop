#pragma once

#include "core/process/process.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace qr_scan {

  enum class Security : std::uint8_t { Wpa, Wep, Sae, Nopass, Eap };

  struct EapInfo {
    std::string method;
    std::string anonymousIdentity;
    std::string identity;
  };

  // What a scanned code holds, as the helper reports it. The password lives here until the join or the page closes.
  struct Payload {
    enum class Kind : std::uint8_t { Wifi, Text };

    Kind kind = Kind::Text;
    std::string ssid;
    Security security = Security::Wpa;
    std::optional<std::string> password;
    bool hidden = false;
    std::optional<EapInfo> eap;
    std::string text;

    void wipe();
  };

  // The helper's JSON line; nothing for garbage, an {"error": ...} line, an unknown kind or security, or a Wi-Fi code
  // without a name.
  [[nodiscard]] std::optional<Payload> parsePayload(std::string_view json);

  struct Result {
    enum class Kind : std::uint8_t { Found, NotFound, NoCamera, Failed };

    Kind kind = Kind::Failed;
    Payload payload;
    std::string error; // Failed: the helper's error name, or why the scan did not run

    void wipe() { payload.wipe(); }
  };

  // The outcome of a finished helper run. Each wipes the run's captured bytes once read.
  [[nodiscard]] Result resultFromCameraRun(process::RunResult& run, bool invalidPreview);
  [[nodiscard]] Result resultFromImageRun(process::RunResult& run);

  // One preview image, 4 bytes per pixel (R, G, B, A).
  struct Frame {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;
  };

  inline constexpr int kMaxPreviewSide = 4096;
  inline constexpr std::size_t kMaxPreviewPacketBytes = 4U << 20;
  inline constexpr std::uintmax_t kMaxImageBytes = 16U << 20;

  // Reassembles the camera preview stream: packets of u32 LE width, u32 LE height and width*height gray bytes, in
  // chunks split anywhere. Only the newest finished frame is kept.
  class FrameReader {
  public:
    enum class Status : std::uint8_t { Ok, Invalid };

    // Invalid (and from then on): a side of 0 or above kMaxPreviewSide, or a packet above kMaxPreviewPacketBytes.
    Status feed(std::string_view chunk);
    [[nodiscard]] bool hasFrame() const noexcept { return m_hasReady; }
    // The newest finished frame as RGBA; nothing when none finished since the last take.
    [[nodiscard]] std::optional<Frame> take();

  private:
    std::uint8_t m_header[8] = {};
    std::size_t m_headerFill = 0;
    int m_width = 0;
    int m_height = 0;
    std::vector<std::uint8_t> m_gray;
    std::size_t m_grayFill = 0;
    std::vector<std::uint8_t> m_ready;
    int m_readyWidth = 0;
    int m_readyHeight = 0;
    bool m_hasReady = false;
    bool m_invalid = false;
  };

  struct ScanSession;

  // One scan at a time. Starting a scan, or stop(), drops the previous one: its callbacks never run afterwards. Every
  // callback runs on the main loop.
  class Scanner {
  public:
    using FrameCallback = std::function<void(Frame&&)>;
    using ResultCallback = std::function<void(Result&&)>;

    Scanner() = default;
    ~Scanner();
    Scanner(const Scanner&) = delete;
    Scanner& operator=(const Scanner&) = delete;

    // Runs the camera helper: `onFrame` gets the newest preview frame (older ones are dropped), `onResult` the outcome.
    void startCamera(FrameCallback onFrame, ResultCallback onResult);
    // Reads the picture off the main thread and runs the helper on it.
    void scanImage(const std::string& path, ResultCallback onResult);
    // Ends the helper and silences the callbacks.
    void stop();

  private:
    std::shared_ptr<ScanSession> m_session;
  };

} // namespace qr_scan
