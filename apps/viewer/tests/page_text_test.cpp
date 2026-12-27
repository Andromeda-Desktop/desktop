// What the Viewer asks of the picture text reader and when, with a fake service and a clock turned by hand.
#include "page_text.h"

#include <cstdio>
#include <map>
#include <string>
#include <utility>
#include <vector>

using namespace viewer;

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

    void finish(picture_text::End how, const std::vector<std::string>& missing = {}) {
      const auto reading = std::move(live.begin()->second);
      live.erase(live.begin());
      if (how == picture_text::End::Done) {
        reading.lines({{.number = 0, .block = 0, .quad = {}, .text = "text", .words = {}, .confidence = 1.0}});
      }
      reading.ended(how, missing);
    }
  };

  TextKey page(std::size_t number) { return {.path = "/scan.pdf", .version = std::nullopt, .page = number}; }

  struct View {
    FakeClient client;
    TextCache cache;
    std::function<void()> timer;
    std::chrono::milliseconds delay{0};
    std::vector<std::size_t> asked;
    PageReader reader{client, cache,
                      {.after =
                           [this](std::chrono::milliseconds wait, std::function<void()> call) {
                             delay = wait;
                             timer = std::move(call);
                           },
                       .cancel = [this] { timer = {}; },
                       .pixels =
                           [this](const TextKey& key, std::function<void(std::optional<PageReader::Raster>)> done) {
                             asked.push_back(key.page);
                             done(PageReader::Raster{.picture = {.pixels = {}, .width = 10, .height = 20}, .owner = {}});
                           },
                       .changed = [](const TextKey&) {}}};
    void rest() {
      if (auto call = std::exchange(timer, {})) {
        call();
      }
    }
  };

  void asksOnlyAfterTheViewRests() {
    View view;
    view.reader.show({page(0)});
    CHECK(view.client.live.empty() && view.delay == std::chrono::milliseconds(200));
    view.reader.moved();
    CHECK(view.client.live.empty());
    view.rest();
    CHECK(view.client.live.size() == 1);
    view.client.finish(picture_text::End::Done);
    const PageResult* result = view.cache.peek(page(0));
    CHECK(result != nullptr && result->done && result->width == 10 && result->lines.size() == 1);
    // Read once: moving over it asks for nothing.
    view.reader.moved();
    CHECK(!view.timer);
  }

  void readsOnePageAtATimeAndOnlyShownOnes() {
    View view;
    view.reader.show({page(0), page(1)});
    view.rest();
    CHECK(view.client.live.size() == 1);
    view.reader.show({page(2)});
    CHECK(view.client.stopped.size() == 1 && view.client.live.empty());
    view.rest();
    CHECK((view.asked == std::vector<std::size_t>{0, 2}));
    view.reader.show({});
    CHECK(view.client.live.empty() && !view.timer && view.cache.peek(page(2)) == nullptr);
  }

  void readsTheNextPageOnlyWhileAtRest() {
    View view;
    view.reader.show({page(0), page(1)});
    view.rest();
    view.reader.moved();
    view.client.finish(picture_text::End::Done);
    CHECK(view.client.live.empty());
    view.rest();
    CHECK((view.asked == std::vector<std::size_t>{0, 1}));
  }

  void keepsTheLastEightResults() {
    View view;
    for (std::size_t i = 0; i < 9; ++i) {
      view.reader.show({page(i)});
      view.rest();
      view.client.finish(picture_text::End::Done);
    }
    CHECK(view.cache.peek(page(0)) == nullptr && view.cache.peek(page(1)) != nullptr);
    // A page shown again counts as used, so the oldest other one goes first.
    view.reader.show({page(1)});
    view.reader.show({page(9)});
    view.rest();
    view.client.finish(picture_text::End::Done);
    CHECK(view.cache.peek(page(1)) != nullptr && view.cache.peek(page(2)) == nullptr);
  }

  void readsAChangedPageAnew() {
    View view;
    view.reader.show({page(0)});
    view.rest();
    view.client.finish(picture_text::End::Done);
    view.reader.drop(page(0));
    CHECK(view.cache.peek(page(0)) == nullptr);
    view.rest();
    CHECK((view.asked == std::vector<std::size_t>{0, 0}));
  }

  void readsATurnedPageAsItStands() {
    View view;
    view.reader.show({page(0)});
    view.rest();
    view.client.finish(picture_text::End::Done);
    TextKey turned = page(0);
    turned.turn = 1;
    view.reader.show({turned});
    view.rest();
    view.client.finish(picture_text::End::Done);
    CHECK((view.asked == std::vector<std::size_t>{0, 0}));
    CHECK(view.cache.peek(turned) != nullptr && view.cache.peek(page(0)) != nullptr);
    // Turned back, it is not read again.
    view.reader.show({page(0)});
    CHECK(!view.timer);
  }

  void readsAgainWhatMissedAScriptThatArrived() {
    View view;
    view.reader.show({page(0), page(1)});
    view.rest();
    view.client.finish(picture_text::End::Done, {"cyrillic"});
    view.client.finish(picture_text::End::Done);
    const PageResult* result = view.cache.peek(page(0));
    CHECK(result != nullptr && result->missing == std::vector<std::string>{"cyrillic"});
    CHECK(view.cache.dropMissing("devanagari").empty());
    CHECK(view.cache.dropMissing("cyrillic") == std::vector<TextKey>{page(0)});
    view.reader.moved();
    view.rest();
    CHECK((view.asked == std::vector<std::size_t>{0, 1, 0}));
  }

  void doesNotAskAgainUntilTheViewMovesAfterTheServiceFails() {
    View view;
    view.reader.show({page(0)});
    view.rest();
    view.client.finish(picture_text::End::Unavailable);
    CHECK(view.client.live.empty() && view.asked.size() == 1);
    view.reader.moved();
    view.rest();
    CHECK(view.asked.size() == 2);
    // A picture the reader cannot read stays without text.
    view.client.finish(picture_text::End::Failed);
    view.reader.moved();
    CHECK(!view.timer);
  }
} // namespace

int main() {
  asksOnlyAfterTheViewRests();
  readsOnePageAtATimeAndOnlyShownOnes();
  readsTheNextPageOnlyWhileAtRest();
  keepsTheLastEightResults();
  readsAChangedPageAnew();
  readsATurnedPageAsItStands();
  readsAgainWhatMissedAScriptThatArrived();
  doesNotAskAgainUntilTheViewMovesAfterTheServiceFails();
  if (gFailed != 0) {
    return 1;
  }
  std::puts("page_text_test: ok");
  return 0;
}
