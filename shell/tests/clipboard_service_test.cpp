// Drives the data-control callbacks with a fake compositor, covering two things
// that are otherwise only observable against a live compositor: what happens to
// the selection when the client owning it exits, and which entries history gives
// up when it runs out of budget.

#include "clipboard/clipboard_poll_source.h"
#include "clipboard/clipboard_service.h"
#include "core/deferred_call.h"
#include "security/secret_store.h"
#include "security/storage_key_provider.h"
#include "tests/clipboard_fake_compositor.h"
#include "tests/test_deferred.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <poll.h>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

  constexpr std::string_view kWatched = "first";
  std::atomic<bool> gWatchFrees = false;
  std::atomic<bool> gFreedReadable = false;

} // namespace

// Sees each block as it is freed, the last moment its bytes may be read.
void operator delete(void* block, std::size_t size) noexcept {
  if (gWatchFrees && std::string_view(static_cast<const char*>(block), size).contains(kWatched)) {
    gFreedReadable = true;
  }
  ::operator delete(block);
}

namespace {

  using namespace clipboard_test;

  int gFailures = 0;

  bool expect(bool condition, std::string_view message) {
    if (!condition) {
      std::println(stderr, "clipboard_service_test: {}", message);
      ++gFailures;
    }
    return condition;
  }

  std::vector<std::uint8_t> bytesOf(std::string_view text) { return {text.begin(), text.end()}; }

  // filler distinguishes payloads: identical bytes are deduplicated against the
  // most recent entry, so same-content images would never reach the budget.
  std::vector<std::uint8_t> pngPayloadOfSize(std::size_t bytes, bool complete, std::uint8_t filler = 0x40) {
    std::vector<std::uint8_t> data = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    data.resize(bytes, filler);
    if (complete) {
      const std::vector<std::uint8_t> trailer = {0x00, 0x00, 0x00, 0x00, 0x49, 0x45,
                                                 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82};
      data.insert(data.end(), trailer.begin(), trailer.end());
    }
    return data;
  }

  std::vector<std::uint8_t> pngPayload(bool complete) { return pngPayloadOfSize(256, complete); }


  void flushDeferredAdopt(ClipboardService& clipboard) {
    std::vector<pollfd> fds;
    clipboard.dispatchPollEvents(fds, 0, {});
  }


  struct Harness {
    security::SecretStore store{std::make_unique<UnavailableSecretBackend>()};
    security::StorageKeyProvider keys{store};
    ClipboardService clipboard{keys};

    Harness() { (void)clipboard.bind(&gManager, &fakeOps(), gSeat); }
  };

  // Another client's paste of the current selection.
  class Paste {
  public:
    explicit Paste(ClipboardService& clipboard) {
      expect(::pipe2(m_fds, O_NONBLOCK | O_CLOEXEC) == 0, "no pipe for a paste");
      clipboard.handleSourceSend(&gSource, "image/png", m_fds[1]);
    }
    Paste(const Paste&) = delete;
    Paste& operator=(const Paste&) = delete;
    ~Paste() { ::close(m_fds[0]); }

    [[nodiscard]] bool waits() const {
      std::uint8_t byte = 0;
      return ::read(m_fds[0], &byte, 1) < 0 && errno == EAGAIN;
    }
    [[nodiscard]] bool ended() const {
      std::uint8_t byte = 0;
      return ::read(m_fds[0], &byte, 1) == 0;
    }
    [[nodiscard]] std::vector<std::uint8_t> readAll(ClipboardService& clipboard) const {
      std::vector<std::uint8_t> out;
      std::uint8_t buffer[512];
      for (int attempt = 0; attempt < 100; ++attempt) {
        std::vector<pollfd> fds;
        std::vector<ClipboardService::PollTicket> tickets;
        clipboard.addPollFds(fds, tickets);
        if (!tickets.empty() && ::poll(fds.data(), static_cast<nfds_t>(fds.size()), 500) > 0) {
          clipboard.dispatchPollEvents(fds, 0, tickets);
        }
        const ssize_t count = ::read(m_fds[0], buffer, sizeof buffer);
        if (count == 0) {
          break;
        }
        if (count > 0) {
          out.insert(out.end(), buffer, buffer + count);
        }
      }
      return out;
    }

  private:
    int m_fds[2] = {-1, -1};
  };

} // namespace

int main() {
  FakeCompositor fake;
  gFake = &fake;

  int offerIds[8] = {};

  {
    // A complete image whose owner exits is claimed back by the shell.
    Harness harness;
    fake.claims = 0;
    simulateCopy(harness.clipboard, &offerIds[0], "image/png", pngPayload(/*complete=*/true));
    expect(fake.claims == 0, "claimed the selection while the owner was still alive");

    harness.clipboard.handleSelection(nullptr);
    flushDeferredAdopt(harness.clipboard);
    expect(fake.claims == 1, "did not claim the selection after the owner exited");
    expect(
        fake.offeredMimeTypes == std::vector<std::string>{"image/png"},
        "adopted selection did not offer exactly the type it holds bytes for"
    );
  }

  {
    // Text keeps its aliases, because those are the same bytes.
    Harness harness;
    fake.claims = 0;
    simulateCopy(harness.clipboard, &offerIds[1], "text/plain;charset=utf-8", bytesOf("hello"));
    harness.clipboard.handleSelection(nullptr);
    flushDeferredAdopt(harness.clipboard);
    expect(fake.claims == 1, "did not adopt an orphaned text selection");
    expect(
        std::ranges::find(fake.offeredMimeTypes, "text/plain") != fake.offeredMimeTypes.end(),
        "adopted text selection did not offer the text/plain alias"
    );
  }

  {
    // A payload cut short by the owner dying mid-transfer must not be re-offered.
    Harness harness;
    fake.claims = 0;
    simulateCopy(harness.clipboard, &offerIds[2], "image/png", pngPayload(/*complete=*/false));
    harness.clipboard.handleSelection(nullptr);
    flushDeferredAdopt(harness.clipboard);
    expect(fake.claims == 0, "adopted a truncated image payload");
  }

  {
    // Off means off.
    Harness harness;
    harness.clipboard.setKeepFromClosedApps(false);
    fake.claims = 0;
    simulateCopy(harness.clipboard, &offerIds[3], "image/png", pngPayload(/*complete=*/true));
    harness.clipboard.handleSelection(nullptr);
    flushDeferredAdopt(harness.clipboard);
    expect(fake.claims == 0, "adopted a selection while the setting was disabled");
  }

  {
    // Only the current selection is eligible: a superseded one must not come
    // back when a later owner exits.
    Harness harness;
    fake.claims = 0;
    simulateCopy(harness.clipboard, &offerIds[4], "text/plain;charset=utf-8", bytesOf("first"));
    simulateCopy(harness.clipboard, &offerIds[5], "text/plain;charset=utf-8", bytesOf("second"));
    harness.clipboard.handleSelection(nullptr);
    flushDeferredAdopt(harness.clipboard);
    expect(fake.claims == 1, "did not adopt the most recent selection");

    const auto& history = harness.clipboard.history();
    expect(!history.empty(), "history did not record the copies");
    if (!history.empty()) {
      const auto& newest = history.front();
      expect(
          std::string(newest.data.begin(), newest.data.end()) == "second",
          "the adopted selection was not the most recent one"
      );
    }
  }

  {
    // Larger than the old single 10 MiB cap and than any sane text item, but
    // ordinary for a full-screen screenshot: read in full, adopted, and kept in
    // history under the image limit.
    constexpr std::size_t kTwelveMiB = 12U * 1024U * 1024U;
    Harness harness;
    fake.claims = 0;
    simulateCopy(harness.clipboard, &offerIds[6], "image/png", pngPayloadOfSize(kTwelveMiB, /*complete=*/true));

    const auto& history = harness.clipboard.history();
    expect(!history.empty(), "a 12 MiB image was dropped instead of being read in full");
    if (!history.empty()) {
      expect(history.front().byteSize >= kTwelveMiB, "the stored image payload was truncated");
    }

    harness.clipboard.handleSelection(nullptr);
    flushDeferredAdopt(harness.clipboard);
    expect(fake.claims == 1, "did not adopt a 12 MiB image after its owner exited");
  }

  {
    // Text gets the much lower limit: too large for history, but still worth
    // keeping alive so it can be pasted.
    constexpr std::size_t kFiveMiB = 5U * 1024U * 1024U;
    Harness harness;
    fake.claims = 0;
    simulateCopy(harness.clipboard, &offerIds[7], "text/plain;charset=utf-8", std::vector<std::uint8_t>(kFiveMiB, 'x'));
    expect(harness.clipboard.history().empty(), "a 5 MiB text item was stored despite the 4 MiB text limit");

    harness.clipboard.handleSelection(nullptr);
    flushDeferredAdopt(harness.clipboard);
    expect(fake.claims == 1, "did not adopt an oversized text selection");
  }

  {
    // A transient null selection during handoff must not re-offer stale backup
    // before the replacement offer arrives in the same dispatch batch.
    Harness harness;
    fake.claims = 0;
    simulateCopy(harness.clipboard, &offerIds[0], "text/plain;charset=utf-8", bytesOf("old"));
    harness.clipboard.handleSelection(nullptr);
    simulateCopy(harness.clipboard, &offerIds[1], "text/plain;charset=utf-8", bytesOf("new"));
    expect(fake.claims == 0, "re-offered stale backup during selection handoff");

    const auto& history = harness.clipboard.history();
    expect(!history.empty(), "handoff did not record the new selection");
    if (!history.empty()) {
      expect(
          std::string(history.front().data.begin(), history.front().data.end()) == "new",
          "handoff history kept the previous selection"
      );
    }
  }

  {
    // A readiness snapshot is specific to one transfer, even if its descriptor matches the next selection.
    Harness harness;
    const auto startRead = [&](void* offer, std::string_view text) {
      fake.payload = bytesOf(text);
      harness.clipboard.handleDataOffer(offer);
      harness.clipboard.handleOfferMimeType(offer, "text/plain;charset=utf-8");
      harness.clipboard.handleSelection(offer);
    };
    std::vector<pollfd> oldFds;
    std::vector<ClipboardService::PollTicket> oldTickets;
    startRead(&offerIds[0], "first");
    harness.clipboard.addPollFds(oldFds, oldTickets);

    std::vector<pollfd> newFds;
    std::vector<ClipboardService::PollTicket> newTickets;
    startRead(&offerIds[1], "replacement");
    harness.clipboard.addPollFds(newFds, newTickets);
    if (expect(oldTickets.size() == 1 && newTickets.size() == 1, "missing selection poll tickets")) {
      expect(oldTickets.front().generation != newTickets.front().generation, "replacement reused a poll ticket");
      newFds.front().revents = POLLHUP;
      harness.clipboard.dispatchPollEvents(newFds, 0, oldTickets);
      expect(harness.clipboard.history().empty(), "old readiness settled a newer selection");
    }
    drainReads(harness.clipboard);
    const auto& history = harness.clipboard.history();
    if (expect(!history.empty(), "replacement selection was lost")) {
      expect(std::string(history.front().data.begin(), history.front().data.end()) == "replacement",
             "replacement selection did not finish on its own readiness");
    }
  }

  {
    // The adoption queued by a NULL selection has to survive a main loop that
    // dispatches a source only on a ready fd or an advertised timeout: with no
    // transfer in flight the clipboard has no fd to be woken on.
    Harness harness;
    ClipboardPollSource source(harness.clipboard);
    fake.claims = 0;
    simulateCopy(harness.clipboard, &offerIds[2], "text/plain;charset=utf-8", bytesOf("orphan"));
    expect(source.pollTimeoutMs() < 0, "poll source asked for a timed wake with nothing pending");

    harness.clipboard.handleSelection(nullptr);
    std::vector<pollfd> fds;
    const std::size_t start = source.addPollFds(fds);
    expect(fds.empty(), "clipboard held a poll fd with no transfer in flight");
    expect(source.pollTimeoutMs() == 0, "poll source did not request an immediate wake for a queued adoption");

    source.dispatch(fds, start);
    expect(fake.claims == 1, "the queued adoption was never flushed");
    expect(source.pollTimeoutMs() < 0, "poll source kept requesting immediate wakes after adopting");
  }

  {
    // Byte pressure must give up images, not the text behind them: the text was
    // copied first, so an oldest-first policy would drop it.
    constexpr std::size_t kImageBytes = 512U * 1024U;
    Harness harness;
    harness.clipboard.setMaxHistoryBytesForTesting(1024U * 1024U);

    simulateCopy(harness.clipboard, &offerIds[0], "text/plain;charset=utf-8", bytesOf("keep me"));
    for (int i = 0; i < 3; ++i) {
      simulateCopy(
          harness.clipboard, &offerIds[1 + i], "image/png",
          pngPayloadOfSize(kImageBytes, true, static_cast<std::uint8_t>(0x10 + i))
      );
    }

    const auto& history = harness.clipboard.history();
    const bool textSurvived = std::ranges::any_of(history, [](const ClipboardEntry& entry) {
      return !entry.isImage() && std::string(entry.data.begin(), entry.data.end()) == "keep me";
    });
    const auto images = std::ranges::count_if(history, [](const ClipboardEntry& entry) { return entry.isImage(); });

    expect(textSurvived, "an image evicted the text entry instead of an older image");
    expect(images == 1, "byte-budget eviction did not drop the oldest images");
  }

  {
    // With no images left to give up, the budget still has to be honoured, and
    // eviction has to terminate.
    Harness harness;
    harness.clipboard.setMaxHistoryBytesForTesting(16);

    for (int i = 0; i < 3; ++i) {
      simulateCopy(
          harness.clipboard, &offerIds[i], "text/plain;charset=utf-8",
          bytesOf(std::string("0123456789abcdefghi") + static_cast<char>('a' + i))
      );
    }
    expect(harness.clipboard.history().empty(), "text-only history ignored the byte budget");
  }

  {
    // clearUnpinnedHistory() is the whole of what a clear offers: pinned entries are
    // the only thing it spares, so with nothing pinned it empties the history and
    // callers need no "clear everything" special case.
    Harness harness;

    for (int i = 0; i < 3; ++i) {
      simulateCopy(
          harness.clipboard, &offerIds[i], "text/plain;charset=utf-8",
          bytesOf(std::string("entry ") + static_cast<char>('a' + i))
      );
    }
    expect(harness.clipboard.history().size() == 3, "three distinct copies did not produce three entries");

    harness.clipboard.clearUnpinnedHistory();
    expect(harness.clipboard.history().empty(), "clearing an unpinned history left entries behind");

    for (int i = 0; i < 3; ++i) {
      simulateCopy(
          harness.clipboard, &offerIds[3 + i], "text/plain;charset=utf-8",
          bytesOf(std::string("entry ") + static_cast<char>('x' + i))
      );
    }
    // Newest first, so "entry z" sits at the front.
    expect(harness.clipboard.setEntryPinned(2, true), "pinning the oldest entry failed");

    harness.clipboard.clearUnpinnedHistory();
    const auto& survivors = harness.clipboard.history();
    expect(survivors.size() == 1, "clearing dropped or kept the wrong number of entries");
    expect(
        !survivors.empty()
            && survivors.front().pinned
            && std::string(survivors.front().data.begin(), survivors.front().data.end()) == "entry x",
        "clearing did not spare the pinned entry"
    );
  }

  {
    // A password manager marks its copies with a hint (#4457): they must paste
    // into shell fields, yet never reach history or outlive their owner.
    Harness harness;
    fake.claims = 0;
    simulateCopy(harness.clipboard, &offerIds[0], "text/plain;charset=utf-8", bytesOf("old"));

    fake.payload = bytesOf("secret");
    fake.written = 0;
    harness.clipboard.handleDataOffer(&offerIds[1]);
    harness.clipboard.handleOfferMimeType(&offerIds[1], "text/plain;charset=utf-8");
    harness.clipboard.handleOfferMimeType(&offerIds[1], "x-kde-passwordManagerHint");
    harness.clipboard.handleSelection(&offerIds[1]);
    drainReads(harness.clipboard);

    expect(harness.clipboard.clipboardText() == "secret", "password-hinted copy did not paste");
    const auto& history = harness.clipboard.history();
    expect(
        history.size() == 1 && std::string(history.front().data.begin(), history.front().data.end()) == "old",
        "password-hinted copy reached history"
    );

    harness.clipboard.handleSelection(nullptr);
    flushDeferredAdopt(harness.clipboard);
    expect(fake.claims == 0, "adopted a password-hinted selection after its owner exited");
    expect(!harness.clipboard.clipboardText().has_value(), "cleared selection still pastes the secret");
  }

  {
    // Copying text equal to a pin is deduplicated out of history, but it is
    // still the live selection and has to be what pastes.
    Harness harness;
    simulateCopy(harness.clipboard, &offerIds[0], "text/plain;charset=utf-8", bytesOf("pinned"));
    expect(harness.clipboard.setEntryPinned(0, true), "pinning failed");
    simulateCopy(harness.clipboard, &offerIds[1], "text/plain;charset=utf-8", bytesOf("other"));
    simulateCopy(harness.clipboard, &offerIds[2], "text/plain;charset=utf-8", bytesOf("pinned"));
    expect(harness.clipboard.clipboardText() == "pinned", "copy matching a pin pasted an older entry");
  }

  {
    // Scripts copy with an explicit type; text still gets the aliases GTK apps paste from.
    Harness harness;
    expect(harness.clipboard.copyText("100.64.0.1", "text/plain"), "copying text with a MIME type failed");
    expect(
        fake.offeredMimeTypes == std::vector<std::string>{"text/plain", "text/plain;charset=utf-8"},
        "text copied with an explicit MIME type did not offer the UTF-8 alias"
    );

    expect(harness.clipboard.copyText("<b>hi</b>", "text/html"), "copying html with a MIME type failed");
    expect(
        fake.offeredMimeTypes == std::vector<std::string>{"text/html"},
        "non-plain text copied with an explicit MIME type was widened"
    );

    // A one-time code copied from a notification carries the password-manager hint, so no history keeps it.
    expect(harness.clipboard.copySecretText("482913"), "copying secret text failed");
    expect(
        fake.offeredMimeTypes
            == std::vector<std::string>{"text/plain;charset=utf-8", "text/plain", "x-kde-passwordManagerHint"},
        "secret text was offered without the password-manager hint"
    );
  }

  {
    // A file manager copy (URI list plus the same paths as text) stays files: pasting the entry again pastes files.
    Harness harness;
    fake.claims = 0;
    gFake->payload = bytesOf("file:///tmp/a%20b.txt\r\nfile:///tmp/c\r\n");
    gFake->written = 0;
    harness.clipboard.handleDataOffer(&offerIds[3]);
    for (const char* mime : {"x-special/gnome-copied-files", "text/uri-list", "text/plain"}) {
      harness.clipboard.handleOfferMimeType(&offerIds[3], mime);
    }
    harness.clipboard.handleSelection(&offerIds[3]);
    drainReads(harness.clipboard);
    expect(!harness.clipboard.history().empty() && harness.clipboard.history().front().isFiles(),
           "a file manager copy was not kept as files");
    expect(!harness.clipboard.history().empty() && harness.clipboard.history().front().textPreview == "2\n/tmp/a b.txt\n/tmp/c",
           "copied files did not preview as their paths");
    harness.clipboard.handleSelection(nullptr);
    flushDeferredAdopt(harness.clipboard);
    expect(
        fake.offeredMimeTypes
            == std::vector<std::string>{"text/uri-list", "x-special/gnome-copied-files",
                                        "application/vnd.portal.filetransfer", "text/plain;charset=utf-8",
                                        "text/plain"},
        "adopted copied files did not offer files and their paths"
    );
  }

  {
    // A screenshot takes the selection before it is encoded: a paste in between gets the whole picture.
    Harness harness;
    fake.claims = 0;
    const auto offer = harness.clipboard.offerImagePng();
    expect(offer.has_value() && fake.claims == 1, "an image offer did not take the selection");
    const Paste paste(harness.clipboard);
    expect(paste.waits(), "a paste did not wait for the picture");
    const auto png = pngPayload(/*complete=*/true);
    harness.clipboard.fillImageOffer(offer.value_or(0), std::make_shared<const std::vector<std::uint8_t>>(png));
    expect(paste.readAll(harness.clipboard) == png, "the waiting paste did not get the picture");
  }

  {
    // An encode that fails ends the offer: the waiting paste reads nothing instead of hanging.
    Harness harness;
    const auto offer = harness.clipboard.offerImagePng();
    const Paste paste(harness.clipboard);
    harness.clipboard.endImageOffer(offer.value_or(0));
    expect(paste.ended(), "a paste of an ended offer was left waiting");
  }

  {
    // Read aloud takes the primary selection without keyboard focus, and never a secret.
    Harness harness;
    const auto select = [&](void* offer, const std::vector<const char*>& types, std::string_view text) {
      fake.payload = bytesOf(text);
      harness.clipboard.handleDataOffer(offer);
      for (const char* type : types) {
        harness.clipboard.handleOfferMimeType(offer, type);
      }
      harness.clipboard.handlePrimarySelection(offer);
    };
    const auto read = [&] {
      std::optional<std::optional<std::string>> result;
      harness.clipboard.readPrimarySelection([&](std::optional<std::string> text) { result = std::move(text); });
      for (int attempt = 0; attempt < 5000 && !result.has_value(); ++attempt) {
        for (auto& call : DeferredCall::takePending()) {
          call();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      expect(result.has_value(), "the primary selection was never answered");
      return result.value_or(std::nullopt);
    };
    select(&offerIds[0], {"text/plain;charset=utf-8"}, "marked text");
    expect(read() == std::optional<std::string>("marked text"), "did not read the marked text");
    select(&offerIds[1], {"text/plain", "x-kde-passwordManagerHint"}, "hunter2");
    expect(!read().has_value(), "read a selection marked as a secret");
    harness.clipboard.handlePrimarySelection(nullptr);
    expect(!read().has_value(), "read a selection that is gone");
  }

  {
    // Payload bytes stay in memory only while a hold lives, unless disk cannot give them back yet.
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / ("clipboard-service-holds-" + std::to_string(::getpid()));
    fs::create_directories(root);
    std::ofstream(root / "key") << "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f\n";
    ::setenv("ANDROMEDA_STATE_HOME", root.c_str(), 1);
    expect(security::initializeSecurityPrimitives(), "libsodium init failed");

    ClipboardService::PayloadHold outlives;
    {
      Harness harness;
      ClipboardService& clipboard = harness.clipboard;
      harness.keys.setChangeCallback([&clipboard] { clipboard.syncPersistence(); });
      harness.keys.configure(StorageKeySource::File, (root / "key").string(), false);
      const auto settle = [&clipboard] {
        expect(
            runDeferredUntil([&clipboard] {
              return clipboard.persistenceState() == ClipboardPersistenceState::Ready && !clipboard.persistenceBusy();
            }),
            "storage did not settle"
        );
      };
      const auto newest = [&clipboard] {
        const ClipboardBytes& data = clipboard.history().front().data;
        return std::string(data.begin(), data.end());
      };
      // The bytes `done` gets for the newest entry.
      const auto load = [&clipboard] {
        std::optional<std::string> seen;
        clipboard.withEntryPayload(clipboard.history().front().storageId, [&seen](const ClipboardEntry* entry) {
          seen = entry != nullptr ? std::string(entry->data.begin(), entry->data.end()) : std::string();
        });
        // A payload in memory comes at once; running the queue then would let the write land and evict it.
        expect(
            seen.has_value() || runDeferredUntil([&seen] { return seen.has_value(); }), "the payload was never delivered"
        );
        return seen.value_or(std::string());
      };
      settle();

      simulateCopy(clipboard, &offerIds[0], "text/plain;charset=utf-8", bytesOf("first"));
      if (expect(clipboard.history().size() == 1, "the copy was not recorded")) {
        (void)clipboard.holdPayloads();
        expect(load() == "first" && newest() == "first", "a payload that is not on disk yet was evicted");
        settle();
        expect(!clipboard.history().front().payloadLoaded, "a written capture stayed in memory");

        {
          const auto first = clipboard.holdPayloads();
          {
            const auto second = clipboard.holdPayloads();
            expect(load() == "first", "a held payload did not load");
          }
          expect(newest() == "first", "a payload left memory while a hold lived");
        }
        expect(
            !clipboard.history().front().payloadLoaded && clipboard.history().front().data.empty(),
            "the last hold to go left the payload in memory"
        );

        expect(load() == "first", "an evicted payload did not load again");
        expect(clipboard.history().front().data.empty(), "a payload loaded without a hold stayed after done");

        {
          auto hold = clipboard.holdPayloads();
          expect(load() == "first", "an evicted payload did not load again");
          gWatchFrees = true;
          hold = {};
          gWatchFrees = false;
          expect(!gFreedReadable, "an evicted payload was freed without being overwritten");
        }

        outlives = clipboard.holdPayloads();
        simulateCopy(clipboard, &offerIds[1], "text/plain;charset=utf-8", bytesOf("second"));
        settle();
        expect(newest() == "second", "a capture left memory while a hold lived");
      }
    }
    outlives = {};

    ::unsetenv("ANDROMEDA_STATE_HOME");
    fs::remove_all(root);
  }

  gFake = nullptr;
  if (gFailures != 0) {
    std::println(stderr, "clipboard_service_test: {} failure(s)", gFailures);
    return 1;
  }
  return 0;
}
