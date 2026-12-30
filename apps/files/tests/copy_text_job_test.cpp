// Copy Text over several pictures, with a fake service and a fake decoder.
#include "copy_text_job.h"
#include "tests/test_main.h"

#include <cstdio>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace {
  int gFailed = 0;

#define CHECK(condition)                                                                                               \
  do {                                                                                                                 \
    if (!(condition)) {                                                                                                \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                                        \
      ++gFailed;                                                                                                       \
    }                                                                                                                  \
  } while (false)

  struct FakeClient final : picture_text::Client {
    std::map<ReadId, picture_text::Reading> live;
    std::vector<ReadId> stopped;
    ReadId last = 0;

    ReadId read(const picture_text::Picture&, const std::vector<std::string>&, picture_text::Reading reading) override {
      live.emplace(++last, std::move(reading));
      return last;
    }
    void focus(ReadId, const picture_text::Area&) override {}
    void stop(ReadId id) override {
      stopped.push_back(id);
      live.erase(id);
    }
    void finish(ReadId) override {}
    void models(picture_text::Models) override {}
    void download(const std::string&, std::function<void(std::optional<picture_text::Error>)>) override {}
    void remove(const std::string&, std::function<void(std::optional<picture_text::Error>)>) override {}
    void setModelListener(picture_text::ModelChanged) override {}

    // Ends the read in flight; `lines`: the text of each line, all in one block.
    void end(picture_text::End how, const std::vector<std::string>& lines = {}, std::vector<std::string> missing = {}) {
      const auto reading = std::move(live.begin()->second);
      live.erase(live.begin());
      std::vector<picture_text::Line> read;
      for (const std::string& text : lines) {
        read.push_back({.number = static_cast<std::uint32_t>(read.size()), .block = 0, .quad = {}, .text = text,
                        .words = {}, .confidence = 1.0});
      }
      reading.lines(read);
      reading.ended(how, missing);
    }
  };

  struct Run {
    FakeClient client;
    std::vector<std::string> decoded;
    std::vector<std::function<void(std::optional<CopyTextJob::Raster>)>> decodes;
    std::vector<std::size_t> progress;
    std::optional<CopyTextJob::Result> result;
    bool keepBreaks = true;
    std::unique_ptr<CopyTextJob> job;

    explicit Run(std::vector<std::filesystem::path> pictures) {
      job = std::make_unique<CopyTextJob>(
          client, std::move(pictures),
          CopyTextJob::Hooks{
              .decode =
                  [this](const std::filesystem::path& path,
                         std::function<void(std::optional<CopyTextJob::Raster>)> done) {
                    decoded.push_back(path.string());
                    decodes.push_back(std::move(done));
                  },
              .keepLineBreaks = [this] { return keepBreaks; },
              .progress = [this](std::size_t index, std::size_t) { progress.push_back(index); },
              .done = [this](CopyTextJob::Result r) { result = std::move(r); },
          }
      );
      job->start();
    }

    void decode() { decodes.back()(CopyTextJob::Raster{}); }
  };

  void joinsPicturesInOrder() {
    Run run({"/a.png", "/empty.png", "/b.png"});
    run.decode();
    run.client.end(picture_text::End::Done, {"first", "second"}, {"cyrillic"});
    run.decode();
    run.client.end(picture_text::End::Done, {});
    run.decode();
    run.keepBreaks = false; // the setting that holds when the text is put together
    run.client.end(picture_text::End::Done, {"third"}, {"cyrillic", "devanagari"});
    CHECK((run.decoded == std::vector<std::string>{"/a.png", "/empty.png", "/b.png"}));
    CHECK((run.progress == std::vector<std::size_t>{0, 1, 2}));
    CHECK(run.result && run.result->kind == CopyTextJob::Result::Kind::Text);
    CHECK(run.result && run.result->text == "first second\n\nthird");
    CHECK((run.result && run.result->missing == std::vector<std::string>{"cyrillic", "devanagari"}));
  }

  void noTextAnywhere() {
    Run run({"/a.png"});
    run.decode();
    run.client.end(picture_text::End::Done, {""});
    CHECK(run.result && run.result->kind == CopyTextJob::Result::Kind::Nothing);
  }

  void unreadablePicturesDoNotLoseTheOthers() {
    Run run({"/a.png", "/undecodable.png", "/failing.png", "/d.png"});
    run.decode();
    run.client.end(picture_text::End::Done, {"first"});
    run.decodes.back()(std::nullopt);
    run.decode();
    run.client.end(picture_text::End::Failed, {"half read"});
    run.decode();
    run.client.end(picture_text::End::Done, {"last"});
    CHECK(run.result && run.result->kind == CopyTextJob::Result::Kind::Text);
    CHECK(run.result && run.result->text == "first\n\nlast" && run.result->unread == 2);

    Run blank({"/a.png", "/b.png"});
    blank.decodes.back()(std::nullopt);
    blank.decode();
    blank.client.end(picture_text::End::Done, {});
    CHECK(blank.result && blank.result->kind == CopyTextJob::Result::Kind::Nothing && blank.result->unread == 1);
  }

  void noReadablePictureIsAFailure() {
    Run run({"/a.png", "/b.png"});
    run.decodes.back()(std::nullopt);
    run.decode();
    run.client.end(picture_text::End::Unavailable);
    CHECK(run.result && run.result->kind == CopyTextJob::Result::Kind::Failed);
    CHECK(run.result && run.result->unread == 2 && run.result->firstUnread == "/a.png" && run.result->text.empty());
  }

  void cancelStopsAtOnce() {
    Run reading({"/a.png", "/b.png"});
    reading.decode();
    reading.job.reset();
    CHECK(reading.client.stopped.size() == 1);
    CHECK(reading.client.live.empty());
    CHECK(!reading.result);

    Run decoding({"/a.png"});
    decoding.job.reset();
    decoding.decode(); // the decode that was under way
    CHECK(decoding.client.last == 0);
    CHECK(!decoding.result);
  }
} // namespace

TEST_MAIN(copy_text_job) {
  joinsPicturesInOrder();
  noTextAnywhere();
  unreadablePicturesDoNotLoseTheOthers();
  noReadablePictureIsAFailure();
  cancelStopsAtOnce();
  if (gFailed != 0) {
    return 1;
  }
  std::puts("copy_text_job_test: ok");
  return 0;
}
