#pragma once

#include "ui/files/photo_parts.h"

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

typedef struct _GSubprocess GSubprocess;

// Finds the thing at a point of one photo with andromeda-photo-parts, a helper without network or files that looks at the
// photo once and then answers each press. Its model is a download that the person starts.
class PhotoFinder final : public photo_parts::Finder {
public:
  PhotoFinder();
  ~PhotoFinder() override; // ends the helper
  PhotoFinder(const PhotoFinder&) = delete;
  PhotoFinder& operator=(const PhotoFinder&) = delete;

  [[nodiscard]] State state() const override { return m_state; }
  [[nodiscard]] float progress() const override { return m_progress; }
  [[nodiscard]] std::string size() const override;
  void start(std::shared_ptr<const photo_parts::Edges> photo) override;
  void download() override;
  void cancelDownload() override;
  void find(float u, float v, std::function<void(photo_parts::MaskPtr)> done) override;

private:
  struct Question {
    float u = 0.0F;
    float v = 0.0F;
    std::function<void(photo_parts::MaskPtr)> done; // on the UI thread only
  };
  // Shared with the helper's thread.
  struct Line {
    std::mutex mutex;
    std::condition_variable wake;
    std::optional<Question> next;
    bool ends = false;
    GSubprocess* helper = nullptr;
  };

  void look(); // whether the model is here
  void set(State state);
  static void end(Line& line, std::jthread& thread);
  static void serve(const std::shared_ptr<Line>& line, const std::shared_ptr<const photo_parts::Edges>& photo, const std::weak_ptr<PhotoFinder*>& self);
  static void fetch(const std::shared_ptr<Line>& line, std::uint64_t bytes, const std::weak_ptr<PhotoFinder*>& self);

  State m_state = State::None;
  bool m_here = false;    // the model
  bool m_started = false; // looking at the photo, or done with it
  float m_progress = 0.0F;
  std::uint64_t m_bytes = 0; // of the download
  std::shared_ptr<Line> m_serving = std::make_shared<Line>();
  std::shared_ptr<Line> m_fetching = std::make_shared<Line>();
  std::jthread m_server;
  std::jthread m_fetcher;
  std::shared_ptr<PhotoFinder*> m_self = std::make_shared<PhotoFinder*>(this);
};
