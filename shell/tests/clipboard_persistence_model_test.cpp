// Model test for clipboard persistence: random captures, pins, removals, clears, retention toggles, key re-syncs and
// recovery resets, with storage jobs delivered at random points. After the jobs settle, memory and disk agree: the
// next session reads the same history, every payload file is listed and decrypts to its entry. A clear reaches the
// entries that were saved before the store opened. The journal of changes survives a crash, damage and a full disk.

#include "security/encrypted_file_store.h"
#include "security/storage_key_provider.h"
#include "clipboard/clipboard_service.h"
#include "core/deferred_call.h"
#include "tests/clipboard_fake_compositor.h"
#include "tests/test_deferred.h"
#include "tests/test_main.h"

#include <algorithm>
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

  struct SavedEntry {
    std::string id;
    std::string text;
    std::int64_t capturedAtMs = 0;
    bool pinned = false;
    bool operator==(const SavedEntry&) const = default;
  };

  std::vector<SavedEntry> entriesOf(const ClipboardService& clipboard) {
    std::vector<SavedEntry> entries;
    for (const auto& entry : clipboard.history()) {
      entries.push_back({
          .id = entry.storageId,
          // As JSON holds it: a byte that is not UTF-8 is replaced.
          .text = nlohmann::json(entry.textPreview).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace),
          .capturedAtMs =
              std::chrono::duration_cast<std::chrono::milliseconds>(entry.capturedAt.time_since_epoch()).count(),
          .pinned = entry.pinned,
      });
    }
    return entries;
  }

  std::vector<std::string> textsOf(const std::vector<SavedEntry>& entries) {
    std::vector<std::string> texts;
    for (const auto& entry : entries) {
      texts.push_back(nlohmann::json::parse(entry.text).get<std::string>());
    }
    return texts;
  }

  bool settle(const ClipboardService& clipboard) {
    return runDeferredUntil([&clipboard] { return !clipboard.persistenceBusy(); });
  }

  fs::path storeOf(const fs::path& stateHome) { return stateHome / "andromeda/shell/clipboard"; }

  // Runs `body` with a service that has opened the store in `stateHome`.
  template <typename Body> void withStore(const fs::path& stateHome, const fs::path& keyFile, unsigned seed, Body body) {
    ::setenv("ANDROMEDA_STATE_HOME", stateHome.c_str(), 1);
    security::SecretStore store{std::make_unique<UnavailableSecretBackend>()};
    security::StorageKeyProvider keys{store};
    ClipboardService clipboard{keys};
    keys.setChangeCallback([&clipboard] { clipboard.syncPersistence(); });
    (void)clipboard.bind(&gManager, &fakeOps(), gSeat);
    keys.configure(StorageKeySource::File, keyFile.string(), false);
    expect(settle(clipboard) && clipboard.persistenceState() == ClipboardPersistenceState::Ready,
           "the store did not open", seed);
    body(clipboard, keys);
  }

  // What the next session would show if this one ended now without a clean exit: read from a copy of the store.
  std::vector<SavedEntry> savedEntries(const fs::path& stateHome, const fs::path& keyFile, unsigned seed) {
    const std::string current = std::getenv("ANDROMEDA_STATE_HOME");
    const fs::path copy = stateHome.string() + "-next";
    fs::remove_all(copy);
    fs::create_directories(copy);
    if (fs::exists(stateHome)) {
      fs::copy(stateHome, copy, fs::copy_options::recursive);
    }
    std::vector<SavedEntry> entries;
    withStore(copy, keyFile, seed, [&entries](ClipboardService& clipboard, auto&) { entries = entriesOf(clipboard); });
    ::setenv("ANDROMEDA_STATE_HOME", current.c_str(), 1);
    fs::remove_all(copy);
    return entries;
  }

  void checkInvariants(ClipboardService& clipboard, security::StorageKeyProvider& keys, const fs::path& stateHome,
                       const fs::path& keyFile, unsigned seed) {
    if (!expect(runDeferredUntil([&clipboard] { return !clipboard.persistenceBusy(); }), "jobs did not settle", seed)
        || !expect(clipboard.persistenceState() == ClipboardPersistenceState::Ready, "state is not Ready", seed)) {
      return;
    }
    const fs::path dir = storeOf(stateHome);
    const auto key = keys.deriveKey(security::StorageKeyPurpose::ClipboardHistory);
    if (!expect(key.has_value(), "no key", seed)) {
      return;
    }
    expect(savedEntries(stateHome, keyFile, seed) == entriesOf(clipboard), "the saved history differs from memory", seed);

    std::set<std::string> files;
    std::error_code ec;
    for (const auto& file : fs::directory_iterator(dir / "entries", ec)) {
      if (file.path().extension() == ".enc") {
        files.insert(file.path().stem().string());
      }
    }
    std::set<std::string> listed;
    for (const auto& entry : clipboard.history()) {
      listed.insert(entry.storageId);
    }
    std::string diff;
    for (const auto& id : files) {
      diff += listed.contains(id) ? "" : " extra:" + id;
    }
    for (const auto& id : listed) {
      diff += files.contains(id) ? "" : " missing:" + id;
    }
    expect(diff.empty(), "payload files differ from the history:" + diff, seed);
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
    if (seed % 2 == 0) {
      clipboard.setMaxHistoryBytesForTesting(60); // room for about five copies, so most push an old one out
    }
    bool retention = true;
    // A recovery drops the key at once and clears the history when its delete lands.
    bool recovering = false;

    for (int op = 0; op < kOps; ++op) {
      const std::size_t size = clipboard.history().size();
      switch (rng() % 16) {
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
      case 13:
        if (size > 0) {
          (void)clipboard.promoteEntry(rng() % size);
        }
        break;
      default:
        runSomeDeferred(rng);
        break;
      }
      if (retention && rng() % 16 == 0) {
        checkInvariants(clipboard, keys, stateHome, keyFile, seed);
      }
    }
    clipboard.setHistoryRetentionEnabled(true);
    checkInvariants(clipboard, keys, stateHome, keyFile, seed);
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
      checkInvariants(clipboard, keys, stateHome, keyFile, 0);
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
            checkInvariants(clipboard, keys, stateHome, keyFile, run);
            std::vector<std::string> texts;
            for (const auto& entry : clipboard.history()) {
              texts.push_back(entry.textPreview);
            }
            return texts;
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

  std::string contentOf(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
  }

  void replaceContent(const fs::path& path, std::string_view content) {
    std::ofstream(path, std::ios::binary | std::ios::trunc) << content;
  }

  void copyText(ClipboardService& clipboard, std::string_view text) {
    static int offers[2048] = {};
    static std::size_t next = 0;
    simulateCopy(clipboard, &offers[next++ % std::size(offers)], "text/plain;charset=utf-8", {text.begin(), text.end()});
    expect(settle(clipboard), "a copy did not settle", 0);
  }

  // A copy, a second copy of an old text and a pin add to the journal and leave the index alone. A store that was
  // left without a clean exit continues its journal; a clean exit folds it into the index.
  void runJournalContinues(const fs::path& root, const fs::path& keyFile) {
    const fs::path stateHome = root / "journal";
    const fs::path index = storeOf(stateHome) / "index.enc";
    const fs::path journal = storeOf(stateHome) / "index.log";
    const fs::path crashed = root / "journal-crashed";
    std::string firstIndex;
    withStore(stateHome, keyFile, 0, [&](ClipboardService& clipboard, auto&) {
      copyText(clipboard, "one");
      firstIndex = contentOf(index);
      copyText(clipboard, "two");
      copyText(clipboard, "three");
      (void)clipboard.promoteEntry(2);
      (void)clipboard.setEntryPinned(1, true);
      expect(settle(clipboard), "the changes did not settle", 0);
      expect(textsOf(entriesOf(clipboard)) == Texts{"three", "one", "two"}, "the order is wrong", 0);
      expect(contentOf(index) == firstIndex, "a change wrote the index again", 0);
      expect(savedEntries(stateHome, keyFile, 0) == entriesOf(clipboard), "the journal lacks a change", 0);
      fs::copy(stateHome, crashed, fs::copy_options::recursive);
    });
    expect(!fs::exists(journal), "a clean exit left a journal", 0);
    expect(textsOf(savedEntries(stateHome, keyFile, 0)) == Texts{"three", "one", "two"}, "a clean exit lost a change", 0);

    withStore(crashed, keyFile, 0, [&](ClipboardService& clipboard, auto&) {
      copyText(clipboard, "four");
      expect(contentOf(storeOf(crashed) / "index.enc") == firstIndex, "a reopened store wrote its index again", 0);
      expect(textsOf(savedEntries(crashed, keyFile, 0)) == Texts{"three", "four", "one", "two"},
             "a reopened store lost a change", 0);
    });
  }

  // A journal cut anywhere in its last record holds all or none of that change; a damaged record loses only its own.
  // The next copy saves everything again.
  void runJournalDamaged(const fs::path& root, const fs::path& keyFile) {
    const fs::path stateHome = root / "damaged";
    const fs::path journal = storeOf(stateHome) / "index.log";
    const fs::path tried = root / "damaged-tried";
    std::vector<std::string> logs;
    withStore(stateHome, keyFile, 0, [&](ClipboardService& clipboard, auto&) {
      copyText(clipboard, "one");
      for (const std::string_view text : {"two", "three", "four"}) {
        copyText(clipboard, text);
        logs.push_back(contentOf(journal));
      }
      fs::copy(stateHome, tried, fs::copy_options::recursive);
    });
    if (!expect(logs[0].size() < logs[1].size() && logs[1].size() < logs[2].size(), "the journal did not grow", 0)) {
      return;
    }
    const fs::path triedJournal = storeOf(tried) / "index.log";
    for (std::size_t size = logs[1].size(); size <= logs[2].size(); ++size) {
      replaceContent(triedJournal, std::string_view(logs[2]).substr(0, size));
      const Texts want = size == logs[2].size() ? Texts{"four", "three", "two", "one"} : Texts{"three", "two", "one"};
      expect(textsOf(savedEntries(tried, keyFile, 0)) == want, "wrong history for a cut of " + std::to_string(size), 0);
    }
    for (std::size_t size = 0; size < 48; ++size) {
      replaceContent(triedJournal, std::string_view(logs[2]).substr(0, size));
      expect(textsOf(savedEntries(tried, keyFile, 0)) == Texts{"one"}, "a cut header lost the index", 0);
    }
    std::string flipped = logs[2];
    flipped[logs[1].size() - 1] = static_cast<char>(flipped[logs[1].size() - 1] ^ 1);
    replaceContent(triedJournal, flipped);
    withStore(tried, keyFile, 0, [&](ClipboardService& clipboard, auto&) {
      expect(textsOf(entriesOf(clipboard)) == Texts{"four", "two", "one"}, "a damaged record took others with it", 0);
      copyText(clipboard, "five");
      expect(!fs::exists(triedJournal), "a damaged journal stayed in use", 0);
      expect(savedEntries(tried, keyFile, 0) == entriesOf(clipboard), "the copy after the damage was not saved", 0);
    });
  }

  // What the user deletes leaves the disk at once, and a journal that belongs to an older index brings nothing back.
  void runJournalForgets(const fs::path& root, const fs::path& keyFile) {
    const fs::path stateHome = root / "forgets";
    const fs::path journal = storeOf(stateHome) / "index.log";
    withStore(stateHome, keyFile, 0, [&](ClipboardService& clipboard, auto&) {
      for (const bool all : {false, true}) {
        copyText(clipboard, "keep");
        copyText(clipboard, "secret");
        const std::string old = contentOf(journal);
        expect(!old.empty(), "no journal to leave behind", 0);
        if (all) {
          clipboard.clearHistory();
        } else {
          (void)clipboard.removeHistoryEntry(0);
        }
        expect(settle(clipboard), "the removal did not settle", 0);
        expect(!fs::exists(journal), "a removed entry is still in the journal", 0);
        // A crash between the new index and the removal of the old journal.
        replaceContent(journal, old);
        expect(savedEntries(stateHome, keyFile, 0) == entriesOf(clipboard), "an old journal brought an entry back", 0);
        copyText(clipboard, "after");
        expect(savedEntries(stateHome, keyFile, 0) == entriesOf(clipboard), "a copy after an old journal is lost", 0);
      }
    });
  }

  // The index of an older shell names no journal: it opens as it is, whatever journal lies next to it.
  void runIndexWithoutJournal(const fs::path& root, const fs::path& keyFile) {
    const fs::path stateHome = root / "older";
    const fs::path index = storeOf(stateHome) / "index.enc";
    const fs::path journal = storeOf(stateHome) / "index.log";
    const security::EncryptionContext context{.purpose = "clipboard-manifest-v1", .objectId = "index"};
    std::string stray;
    withStore(stateHome, keyFile, 0, [&](ClipboardService& clipboard, auto&) {
      copyText(clipboard, "one");
      copyText(clipboard, "two");
      stray = contentOf(journal);
    });
    withStore(stateHome, keyFile, 0, [&](ClipboardService&, security::StorageKeyProvider& keys) {
      const auto key = keys.deriveKey(security::StorageKeyPurpose::ClipboardHistory);
      const auto read = security::readEncryptedFile(index, *key, context, 1U << 20U);
      auto json = nlohmann::json::parse(read.plaintext.begin(), read.plaintext.end());
      json.erase("journal");
      const std::string content = json.dump(2);
      expect(security::writeEncryptedFile(
                 index, std::span(reinterpret_cast<const std::uint8_t*>(content.data()), content.size()), *key, context
             ),
             "the older index was not written", 0);
    });
    replaceContent(journal, stray);
    withStore(stateHome, keyFile, 0, [&](ClipboardService& clipboard, auto&) {
      expect(textsOf(entriesOf(clipboard)) == Texts{"two", "one"}, "an older index did not open", 0);
      expect(!fs::exists(journal), "a stray journal stayed", 0);
      copyText(clipboard, "three");
      expect(savedEntries(stateHome, keyFile, 0) == entriesOf(clipboard), "a copy into an older store is lost", 0);
    });
  }

  // A disk that fills up in the middle of a record keeps what was saved, and the next copy saves both.
  void runJournalDiskFull(const fs::path& root, const fs::path& keyFile) {
    const fs::path stateHome = root / "full";
    const fs::path journal = storeOf(stateHome) / "index.log";
    withStore(stateHome, keyFile, 0, [&](ClipboardService& clipboard, auto&) {
      for (const std::string_view text : {"one", "two", "three"}) {
        copyText(clipboard, text);
      }
      const auto before = entriesOf(clipboard);
      const std::string log = contentOf(journal);
      rlimit whole{};
      (void)::getrlimit(RLIMIT_FSIZE, &whole);
      const rlimit full{.rlim_cur = log.size() + 10, .rlim_max = whole.rlim_max};
      const auto previous = std::signal(SIGXFSZ, SIG_IGN);
      (void)::setrlimit(RLIMIT_FSIZE, &full);
      copyText(clipboard, "four");
      (void)::setrlimit(RLIMIT_FSIZE, &whole);
      (void)std::signal(SIGXFSZ, previous);
      expect(contentOf(journal) == log, "a failed write left part of a record", 0);
      expect(savedEntries(stateHome, keyFile, 0) == before, "a full disk damaged the saved history", 0);
      copyText(clipboard, "five");
      expect(clipboard.history().size() == 5 && savedEntries(stateHome, keyFile, 0) == entriesOf(clipboard),
             "the copies after a full disk were not saved", 0);
    });
  }

  // A saved history that cannot be read stays as it is while the user copies, and comes back once it can be read. Clear
  // all replaces it.
  void runUnreadableStore(const fs::path& root, const fs::path& keyFile) {
    const std::string damage(200, 'x');
    struct Case {
      std::string name;
      std::string_view broken;
      bool damaged;
    };
    for (const auto& [name, broken, damaged] :
         {Case{"journal", "index.log", false}, Case{"index", "index.enc", false}, Case{"damage", "index.enc", true}}) {
      const fs::path stateHome = root / ("unreadable-" + name);
      const fs::path file = storeOf(stateHome) / broken;
      const fs::path aside = stateHome / "aside";
      const fs::path crashed = root / ("unreadable-crashed-" + name);
      withStore(stateHome, keyFile, 0, [&](ClipboardService& clipboard, auto&) {
        copyText(clipboard, "one");
        copyText(clipboard, "two");
        fs::copy(stateHome, crashed, fs::copy_options::recursive);
      });
      fs::remove_all(stateHome);
      fs::rename(crashed, stateHome);

      fs::rename(file, aside);
      if (damaged) {
        replaceContent(file, damage);
      } else {
        fs::create_directory(file); // a read of it fails, for root too
      }
      ::setenv("ANDROMEDA_STATE_HOME", stateHome.c_str(), 1);
      security::SecretStore store{std::make_unique<UnavailableSecretBackend>()};
      security::StorageKeyProvider keys{store};
      ClipboardService clipboard{keys};
      keys.setChangeCallback([&clipboard] { clipboard.syncPersistence(); });
      (void)clipboard.bind(&gManager, &fakeOps(), gSeat);
      keys.configure(StorageKeySource::File, keyFile.string(), false);
      expect(settle(clipboard) && clipboard.persistenceState() != ClipboardPersistenceState::Ready,
             "a store with a broken " + name + " opened", 0);
      copyText(clipboard, "three");
      expect(damaged ? contentOf(file) == damage : fs::is_directory(file), "a copy wrote over a " + name + " it did not read", 0);
      fs::remove(file);
      fs::rename(aside, file);
      expect(textsOf(savedEntries(stateHome, keyFile, 0)) == Texts{"two", "one"}, "a copy replaced an unread history", 0);
      clipboard.syncPersistence();
      expect(settle(clipboard) && textsOf(entriesOf(clipboard)) == Texts{"three", "two", "one"},
             "the history did not come back", 0);
      expect(savedEntries(stateHome, keyFile, 0) == entriesOf(clipboard), "the copy was not saved with it", 0);
      expect(std::ranges::distance(fs::directory_iterator(storeOf(stateHome) / "entries")) == 3,
             "a copy deleted what an unread history holds", 0);
    }

    const fs::path stateHome = root / "unreadable-index";
    replaceContent(storeOf(stateHome) / "index.enc", damage);
    ::setenv("ANDROMEDA_STATE_HOME", stateHome.c_str(), 1);
    security::SecretStore store{std::make_unique<UnavailableSecretBackend>()};
    security::StorageKeyProvider keys{store};
    ClipboardService clipboard{keys};
    keys.setChangeCallback([&clipboard] { clipboard.syncPersistence(); });
    (void)clipboard.bind(&gManager, &fakeOps(), gSeat);
    keys.configure(StorageKeySource::File, keyFile.string(), false);
    expect(settle(clipboard) && clipboard.persistenceState() == ClipboardPersistenceState::RecoveryRequired,
           "a damaged index opened", 0);
    copyText(clipboard, "before");
    clipboard.clearHistory();
    copyText(clipboard, "after");
    expect(textsOf(savedEntries(stateHome, keyFile, 0)) == Texts{"after"}, "a clear did not replace a damaged index", 0);
    checkInvariants(clipboard, keys, stateHome, keyFile, 0);
  }

  // A clear made between two failures of a full disk is written.
  void runClearAfterFailure(const fs::path& root, const fs::path& keyFile) {
    const fs::path stateHome = root / "clear-after-failure";
    withStore(stateHome, keyFile, 0, [&](ClipboardService& clipboard, auto&) {
      copyText(clipboard, "one");
      copyText(clipboard, "secret");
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
      if (!expect(reports.size() == 2, "the two writes did not report", 0)) {
        return;
      }
      reports[0]();
      clipboard.clearHistory();
      reports[1]();
      expect(settle(clipboard) && savedEntries(stateHome, keyFile, 0).empty(), "a clear after a failure was skipped", 0);
    });
  }

  // The journal does not grow without end.
  void runJournalFolds(const fs::path& root, const fs::path& keyFile) {
    const fs::path stateHome = root / "folds";
    const fs::path journal = storeOf(stateHome) / "index.log";
    withStore(stateHome, keyFile, 0, [&](ClipboardService& clipboard, auto&) {
      std::size_t largest = 0;
      std::size_t folds = 0;
      std::size_t last = 0;
      for (int i = 0; i < 1100; ++i) {
        copyText(clipboard, "copy " + std::to_string(i));
        std::error_code ec;
        const std::size_t size = fs::exists(journal) ? fs::file_size(journal, ec) : 0;
        folds += size < last ? 1U : 0U;
        largest = std::max(largest, size);
        last = size;
      }
      expect(folds == 2, "the journal was folded " + std::to_string(folds) + " times in 1100 copies", 0);
      expect(largest < 1024U * 1024U, "the journal grew to " + std::to_string(largest), 0);
      expect(savedEntries(stateHome, keyFile, 0) == entriesOf(clipboard), "a fold lost a change", 0);
    });
  }

  void runJournal(const fs::path& root, const fs::path& keyFile) {
    FakeCompositor fake;
    gFake = &fake;
    runJournalContinues(root, keyFile);
    runJournalDamaged(root, keyFile);
    runJournalForgets(root, keyFile);
    runIndexWithoutJournal(root, keyFile);
    runJournalDiskFull(root, keyFile);
    runUnreadableStore(root, keyFile);
    runClearAfterFailure(root, keyFile);
    runJournalFolds(root, keyFile);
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
  runJournal(root, keyFile);
  ::unsetenv("ANDROMEDA_STATE_HOME");
  fs::remove_all(root);
  return gFailures == 0 ? 0 : 1;
}
