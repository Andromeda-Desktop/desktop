// Model test for clipboard persistence: random captures, pins, removals, clears, retention toggles, key re-syncs and
// recovery resets, with storage jobs delivered at random points. After the jobs settle, memory and disk agree: the
// manifest decrypts and lists the history in order, every payload file is listed and decrypts to its entry. A clear
// reaches the entries that were saved before the store opened.

#include "security/encrypted_file_store.h"
#include "security/storage_key_provider.h"
#include "clipboard/clipboard_service.h"
#include "core/deferred_call.h"
#include "tests/clipboard_fake_compositor.h"
#include "tests/test_deferred.h"
#include "tests/test_main.h"

#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <optional>
#include <print>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <sys/resource.h>
#include <vector>

namespace {
  using namespace clipboard_test;
  namespace fs = std::filesystem;

  constexpr int kSeeds = 64;
  constexpr int kOps = 200;

  int gFailures = 0;

  bool expect(bool condition, const std::string& message, unsigned seed) {
    if (!condition) {
      std::println(stderr, "clipboard_persistence_model_test: seed {}: {}", seed, message);
      ++gFailures;
    }
    return condition;
  }

  void runSomeDeferred(std::mt19937& rng) {
    auto calls = DeferredCall::takePending();
    const std::size_t keep = calls.empty() ? 0 : rng() % (calls.size() + 1);
    for (std::size_t i = 0; i < keep; ++i) {
      calls[i]();
    }
    for (std::size_t i = keep; i < calls.size(); ++i) {
      DeferredCall::callLater(std::move(calls[i]));
    }
  }

  void checkInvariants(ClipboardService& clipboard, security::StorageKeyProvider& keys, const fs::path& stateHome,
                       unsigned seed) {
    if (!expect(runDeferredUntil([&clipboard] { return !clipboard.persistenceBusy(); }), "jobs did not settle", seed)
        || !expect(clipboard.persistenceState() == ClipboardPersistenceState::Ready, "state is not Ready", seed)) {
      return;
    }
    const fs::path dir = stateHome / "andromeda/shell/clipboard";
    const auto key = keys.deriveKey(security::StorageKeyPurpose::ClipboardHistory);
    if (!expect(key.has_value(), "no key", seed)) {
      return;
    }
    const auto manifest = security::readEncryptedFile(
        dir / "index.enc", *key, security::EncryptionContext{.purpose = "clipboard-manifest-v1", .objectId = "index"},
        64U * 1024U * 1024U
    );
    std::vector<std::string> manifestIds;
    std::vector<bool> manifestPins;
    if (manifest.status == security::EncryptedReadStatus::NotFound) {
      // Nothing persisted yet: the history may only hold nothing.
      expect(clipboard.history().empty(), "history without a manifest", seed);
    } else {
      if (!expect(manifest.succeeded(), "manifest does not decrypt", seed)) {
        return;
      }
      const auto json = nlohmann::json::parse(manifest.plaintext.begin(), manifest.plaintext.end());
      for (const auto& item : json.at("entries")) {
        manifestIds.push_back(item.at("id").get<std::string>());
        manifestPins.push_back(item.value("pinned", false));
      }
    }
    std::vector<std::string> historyIds;
    std::vector<bool> historyPins;
    for (const auto& entry : clipboard.history()) {
      historyIds.push_back(entry.storageId);
      historyPins.push_back(entry.pinned);
    }
    expect(manifestIds == historyIds, "manifest ids differ from history", seed);
    expect(manifestPins == historyPins, "manifest pins differ from history", seed);

    std::set<std::string> files;
    std::error_code ec;
    for (const auto& file : fs::directory_iterator(dir / "entries", ec)) {
      if (file.path().extension() == ".enc") {
        files.insert(file.path().stem().string());
      }
    }
    const std::set<std::string> listed(manifestIds.begin(), manifestIds.end());
    std::string diff;
    for (const auto& id : files) {
      diff += listed.contains(id) ? "" : " extra:" + id;
    }
    for (const auto& id : listed) {
      diff += files.contains(id) ? "" : " missing:" + id;
    }
    expect(diff.empty(), "payload files differ from manifest:" + diff, seed);
    for (const auto& entry : clipboard.history()) {
      const auto payload = security::readEncryptedFile(
          dir / "entries" / (entry.storageId + ".enc"), *key,
          security::EncryptionContext{.purpose = "clipboard-payload-v1", .objectId = entry.storageId},
          64U * 1024U * 1024U
      );
      if (!expect(payload.succeeded() && payload.plaintext.size() == entry.byteSize, "payload does not decrypt", seed)) {
        continue;
      }
      if (entry.payloadLoaded) {
        expect(std::ranges::equal(payload.plaintext, entry.data.span()), "payload bytes differ", seed);
      }
    }
  }

  void runSeed(unsigned seed, const fs::path& root, const fs::path& keyFile) {
    const fs::path stateHome = root / std::to_string(seed);
    ::setenv("ANDROMEDA_STATE_HOME", stateHome.c_str(), 1);
    std::mt19937 rng(seed);
    FakeCompositor fake;
    gFake = &fake;
    int offers[kOps] = {};

    security::SecretStore store{std::make_unique<UnavailableSecretBackend>()};
    security::StorageKeyProvider keys{store};
    ClipboardService clipboard{keys};
    keys.setChangeCallback([&clipboard] { clipboard.syncPersistence(); });
    (void)clipboard.bind(&gManager, &fakeOps(), gSeat);
    keys.configure(StorageKeySource::File, keyFile.string(), false);
    bool retention = true;
    // A recovery drops the key at once and clears the history when its delete lands.
    bool recovering = false;

    for (int op = 0; op < kOps; ++op) {
      const std::size_t size = clipboard.history().size();
      switch (rng() % 15) {
      case 0:
      case 1:
      case 2:
      case 3: {
        const std::string text = "seed" + std::to_string(seed) + "-op" + std::to_string(op);
        simulateCopy(clipboard, &offers[op], "text/plain;charset=utf-8", {text.begin(), text.end()});
        break;
      }
      case 4:
        if (size > 0) {
          const std::size_t index = rng() % size;
          (void)clipboard.setEntryPinned(index, !clipboard.history()[index].pinned);
        }
        break;
      case 5:
        if (size > 0) {
          (void)clipboard.removeHistoryEntry(rng() % size);
        }
        break;
      case 6:
        if (rng() % 3 == 0) {
          clipboard.clearHistory();
        } else {
          clipboard.clearUnpinnedHistory();
        }
        break;
      case 7:
        clipboard.syncPersistence();
        break;
      case 8:
        if (rng() % 4 == 0) {
          recovering = true;
          clipboard.clearEncryptedPersistenceForRecovery([&keys, &recovering](bool cleared) {
            recovering = false;
            if (cleared) {
              keys.resetAfterEncryptedDataCleared([](bool) {});
            }
          });
        }
        break;
      case 9:
        retention = !retention;
        clipboard.setHistoryRetentionEnabled(retention);
        break;
      case 10:
        (void)clipboard.holdPayloads(); // dropped at once, so it evicts
        break;
      case 11:
        // Copying a pinned entry again (its payload maybe evicted) adds nothing.
        if (size > 0 && clipboard.history().front().pinned) {
          const std::string text = clipboard.history().front().textPreview;
          simulateCopy(clipboard, &offers[op], "text/plain;charset=utf-8", {text.begin(), text.end()});
          expect(clipboard.history().size() == size, "a pinned entry's copy was added again", seed);
        }
        break;
      case 12:
        if (size > 0) {
          const std::string id = clipboard.history()[rng() % size].storageId;
          clipboard.withEntryPayload(id, [&clipboard, &recovering, id, seed](const ClipboardEntry* loaded) {
            const bool present = std::ranges::find(clipboard.history(), id, &ClipboardEntry::storageId)
                != clipboard.history().end();
            if (loaded == nullptr) {
              expect(!present || recovering || clipboard.persistenceState() != ClipboardPersistenceState::Ready,
                     "a listed payload did not load", seed);
              return;
            }
            expect(std::string(loaded->data.begin(), loaded->data.end()) == loaded->textPreview,
                   "a loaded payload differs from its text", seed);
          });
        }
        break;
      default:
        runSomeDeferred(rng);
        break;
      }
      if (retention && rng() % 16 == 0) {
        checkInvariants(clipboard, keys, stateHome, seed);
      }
    }
    clipboard.setHistoryRetentionEnabled(true);
    checkInvariants(clipboard, keys, stateHome, seed);
    gFake = nullptr;
  }

  // Text in an old encoding is saved like any other, and so is what is copied after it.
  void runNotUtf8(const fs::path& root, const fs::path& keyFile) {
    const fs::path stateHome = root / "not-utf8";
    ::setenv("ANDROMEDA_STATE_HOME", stateHome.c_str(), 1);
    FakeCompositor fake;
    gFake = &fake;
    int offers[2] = {};
    security::SecretStore store{std::make_unique<UnavailableSecretBackend>()};
    security::StorageKeyProvider keys{store};
    ClipboardService clipboard{keys};
    keys.setChangeCallback([&clipboard] { clipboard.syncPersistence(); });
    (void)clipboard.bind(&gManager, &fakeOps(), gSeat);
    keys.configure(StorageKeySource::File, keyFile.string(), false);
    int op = 0;
    for (const std::string text : {"caf\xE9 noir", "tea"}) {
      simulateCopy(clipboard, &offers[op++], "text/plain", {text.begin(), text.end()});
      checkInvariants(clipboard, keys, stateHome, 0);
    }
    expect(clipboard.history().size() == 2, "a copy is missing", 0);
    gFake = nullptr;
  }

  // A clear from before the saved history is in memory takes it too: this session and the next one show only what the
  // clear spares and what was copied after it.
  void runClearBeforeOpen(const fs::path& root, const fs::path& keyFile) {
    enum class When { Locked, Opening, NotKept };
    FakeCompositor fake;
    gFake = &fake;
    unsigned run = 0;
    for (const When when : {When::Locked, When::Opening, When::NotKept}) {
      for (const bool all : {false, true}) {
        for (const bool copies : {false, true}) {
          const fs::path stateHome = root / ("clear-" + std::to_string(++run));
          ::setenv("ANDROMEDA_STATE_HOME", stateHome.c_str(), 1);
          int offers[4] = {};
          const auto copy = [&offers](ClipboardService& clipboard, int offer, std::string_view text) {
            simulateCopy(clipboard, &offers[offer], "text/plain;charset=utf-8", {text.begin(), text.end()});
          };
          const auto session = [&](auto&& body) {
            security::SecretStore store{std::make_unique<UnavailableSecretBackend>()};
            security::StorageKeyProvider keys{store};
            ClipboardService clipboard{keys};
            keys.setChangeCallback([&clipboard] { clipboard.syncPersistence(); });
            (void)clipboard.bind(&gManager, &fakeOps(), gSeat);
            const auto open = [&keys, &keyFile] { keys.configure(StorageKeySource::File, keyFile.string(), false); };
            body(clipboard, open);
            checkInvariants(clipboard, keys, stateHome, run);
            std::vector<std::string> texts;
            for (const auto& entry : clipboard.history()) {
              texts.push_back(entry.textPreview);
            }
            return texts;
          };
          const auto settle = [](const ClipboardService& clipboard) {
            (void)runDeferredUntil([&clipboard] { return !clipboard.persistenceBusy(); });
          };

          const auto saved = session([&](ClipboardService& clipboard, const auto& open) {
            open();
            settle(clipboard);
            copy(clipboard, 0, "pinned");
            copy(clipboard, 1, "plain");
            (void)clipboard.setEntryPinned(1, true);
          });
          expect(saved == std::vector<std::string>{"pinned", "plain"}, "the history to clear was not saved", run);

          std::vector<std::string> left;
          if (!all) {
            left.emplace_back("pinned");
          }
          if (copies) {
            left.emplace_back("after");
          }
          const auto cleared = session([&](ClipboardService& clipboard, const auto& open) {
            if (when != When::Locked) {
              open();
            }
            if (when == When::NotKept) {
              settle(clipboard);
              clipboard.setHistoryRetentionEnabled(false);
            }
            if (copies) {
              copy(clipboard, 2, "before");
            }
            if (all) {
              clipboard.clearHistory();
            } else {
              clipboard.clearUnpinnedHistory();
            }
            if (copies) {
              copy(clipboard, 3, "after");
            }
            if (when == When::Locked) {
              open();
            } else if (when == When::NotKept) {
              settle(clipboard);
              clipboard.setHistoryRetentionEnabled(true);
            }
          });
          expect(cleared == left, "a cleared entry came back when the store opened", run);
          const auto next = session([](ClipboardService&, const auto& open) { open(); });
          expect(next == left, "a cleared entry was still saved", run);
        }
      }
    }
    gFake = nullptr;
  }

  using Texts = std::vector<std::string>;

  // Runs `body` with a service on the store in `stateHome`, once its open has ended, and returns the history it shows.
  template <typename Body> Texts withStore(const fs::path& stateHome, const fs::path& keyFile, Body body) {
    ::setenv("ANDROMEDA_STATE_HOME", stateHome.c_str(), 1);
    security::SecretStore store{std::make_unique<UnavailableSecretBackend>()};
    security::StorageKeyProvider keys{store};
    ClipboardService clipboard{keys};
    keys.setChangeCallback([&clipboard] { clipboard.syncPersistence(); });
    (void)clipboard.bind(&gManager, &fakeOps(), gSeat);
    keys.configure(StorageKeySource::File, keyFile.string(), false);
    const auto settle = [&clipboard] { return runDeferredUntil([&clipboard] { return !clipboard.persistenceBusy(); }); };
    expect(settle(), "the store did not open", 0);
    body(clipboard);
    expect(settle(), "the changes did not settle", 0);
    Texts texts;
    for (const auto& entry : clipboard.history()) {
      texts.push_back(entry.textPreview);
    }
    return texts;
  }

  void copyText(ClipboardService& clipboard, std::string_view text) {
    static int offers[16] = {};
    static std::size_t next = 0;
    simulateCopy(clipboard, &offers[next++ % std::size(offers)], "text/plain;charset=utf-8", {text.begin(), text.end()});
  }

  // A saved history that cannot be read stays as it is while the user copies, and comes back once it can be read. Clear
  // all replaces it.
  void runUnreadableStore(const fs::path& root, const fs::path& keyFile) {
    FakeCompositor fake;
    gFake = &fake;
    const auto nothing = [](ClipboardService&) {};
    for (const bool damaged : {false, true}) {
      const fs::path stateHome = root / (damaged ? "damaged" : "unreadable");
      const fs::path index = stateHome / "andromeda/shell/clipboard/index.enc";
      const fs::path aside = stateHome / "aside";
      const auto breakIndex = [&] {
        fs::rename(index, aside);
        if (damaged) {
          std::ofstream(index) << std::string(200, 'x');
        } else {
          fs::create_directory(index); // a read of it fails, for root too
        }
      };
      const auto repairIndex = [&] {
        fs::remove(index);
        fs::rename(aside, index);
      };
      (void)withStore(stateHome, keyFile, [](ClipboardService& clipboard) {
        copyText(clipboard, "one");
        copyText(clipboard, "two");
      });

      breakIndex();
      const auto merged = withStore(stateHome, keyFile, [&](ClipboardService& clipboard) {
        expect(clipboard.persistenceState() != ClipboardPersistenceState::Ready, "a broken index opened", 0);
        copyText(clipboard, "three");
        (void)runDeferredUntil([&clipboard] { return !clipboard.persistenceBusy(); });
        expect(!damaged || fs::file_size(index) == 200, "a copy wrote over an index that was not read", 0);
        repairIndex();
        clipboard.syncPersistence();
      });
      expect(merged == Texts{"three", "two", "one"}, "a copy replaced an unread history", 0);
      expect(withStore(stateHome, keyFile, nothing) == merged, "the copy was not saved with the history", 0);
      const auto payloads = fs::directory_iterator(index.parent_path() / "entries");
      expect(std::ranges::distance(payloads) == 3, "a copy deleted what an unread history holds", 0);

      if (damaged) {
        breakIndex();
        (void)withStore(stateHome, keyFile, [](ClipboardService& clipboard) {
          copyText(clipboard, "before");
          clipboard.clearHistory();
          copyText(clipboard, "after");
        });
        expect(withStore(stateHome, keyFile, nothing) == Texts{"after"}, "a clear did not replace a damaged index", 0);
      }
    }
    gFake = nullptr;
  }

  // A clear made between the reports of two failed writes is written.
  void runClearAfterFailure(const fs::path& root, const fs::path& keyFile) {
    FakeCompositor fake;
    gFake = &fake;
    const fs::path stateHome = root / "clear-after-failure";
    (void)withStore(stateHome, keyFile, [](ClipboardService& clipboard) {
      copyText(clipboard, "one");
      copyText(clipboard, "secret");
      (void)runDeferredUntil([&clipboard] { return !clipboard.persistenceBusy(); });
      rlimit whole{};
      (void)::getrlimit(RLIMIT_FSIZE, &whole);
      const rlimit full{.rlim_cur = 1, .rlim_max = whole.rlim_max};
      const auto previous = std::signal(SIGXFSZ, SIG_IGN);
      (void)::setrlimit(RLIMIT_FSIZE, &full);
      (void)clipboard.promoteEntry(1);
      (void)clipboard.promoteEntry(1);
      std::vector<std::function<void()>> reports;
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (reports.size() < 2 && std::chrono::steady_clock::now() < deadline) {
        pollfd wake{.fd = DeferredCall::wakeFd(), .events = POLLIN, .revents = 0};
        (void)::poll(&wake, 1, 100);
        DeferredCall::drainWakeFd();
        for (auto& call : DeferredCall::takePending()) {
          reports.push_back(std::move(call));
        }
      }
      (void)::setrlimit(RLIMIT_FSIZE, &whole);
      (void)std::signal(SIGXFSZ, previous);
      if (expect(reports.size() == 2, "the two writes did not report", 0)) {
        reports[0]();
        clipboard.clearHistory();
        reports[1]();
      }
    });
    expect(withStore(stateHome, keyFile, [](ClipboardService&) {}).empty(), "a clear after a failed write was skipped", 0);
    gFake = nullptr;
  }

} // namespace

TEST_MAIN(clipboard_persistence_model) {
  if (!security::initializeSecurityPrimitives()) {
    std::println(stderr, "clipboard_persistence_model_test: libsodium init failed");
    return 1;
  }
  const auto serial = std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path root = fs::temp_directory_path() / ("clipboard-persistence-model-" + std::to_string(serial));
  fs::create_directories(root);
  const fs::path keyFile = root / "key";
  std::ofstream(keyFile) << "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f\n";

  for (unsigned seed = 1; seed <= kSeeds; ++seed) {
    runSeed(seed, root, keyFile);
  }
  runNotUtf8(root, keyFile);
  runClearBeforeOpen(root, keyFile);
  runUnreadableStore(root, keyFile);
  runClearAfterFailure(root, keyFile);
  ::unsetenv("ANDROMEDA_STATE_HOME");
  fs::remove_all(root);
  return gFailures == 0 ? 0 : 1;
}
