#include "shelf/held_files.h"
#include "compositors/shell_wayland_connection.h"
#include "config/config_service.h"
#include "core/files/directory_watcher.h"
#include "platform/drop_target.h"
#include "protocols/async_file_writer.h"
#include "render/render_context.h"
#include "shelf/listing.h"
#include "shell/osd/toast_overlay.h"
#include "shell/shelf/shelf.h"
#include "shelf/shelf_store.h"
#include "tests/async_file_wait.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "tests/test_deferred.h"
#include "util/file_utils.h"

#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>
#include <sys/wait.h>
#include <unistd.h>

namespace {
  using namespace shelf;
  namespace fs = std::filesystem;

  std::string utf16le(const std::string& ascii, bool bom) {
    std::string out = bom ? "\xFF\xFE" : "";
    for (const char c : ascii) {
      out += c;
      out += '\0';
    }
    return out;
  }

  std::string reply(const Payload& payload, const std::string& mime) {
    std::string bytes;
    bool answered = false;
    payload.later(mime, [&](const std::string& data) {
      bytes = data;
      answered = true;
    });
    TEST_CHECK(runDeferredUntil([&] { return answered; }));
    TEST_CHECK(bytes == payload.data(mime));
    return bytes;
  }

  // A file on a drive that is not mounted stays; one that was deleted goes, its folder with it or not.
  void driveTests() {
    char home[] = "/tmp/shelf-drive-XXXXXX";
    TEST_CHECK(::mkdtemp(home));
    const fs::path base = home;
    ::setenv("XDG_DATA_HOME", (base / "data").c_str(), 1);
    ::setenv("ANDROMEDA_STATE_HOME", (base / "state").c_str(), 1);

    // /proc is a drive of its own everywhere; a plain folder is not one.
    TEST_CHECK(driveOf("/proc/self/status") == "/proc" && driveOf("/proc") == "/proc" && mounted("/proc"));
    TEST_CHECK(!driveOf("/no/such/file") && !mounted(base) && !mounted(base / "stick"));
    fs::create_directories(base / "gvfs/share");
    TEST_CHECK(mounted(base / "gvfs/share") && !mounted(base / "gvfs/other"));

    const auto stick = base / "stick";
    const auto file = stick / "photos/a.txt";
    HeldFiles files;
    TEST_CHECK(files.park({file, "/proc/deleted", base / "folder/deleted", "/proc/version", stick}, 1).empty());
    const auto ids = files.ids();
    TEST_CHECK(files.onDrives({{ids[0], stick}, {ids[1], "/proc"}, {ids[4], stick}}));
    TEST_CHECK(!files.onDrives({{ids[0], stick}, {99, stick}}));
    const auto found = look(files.entries());
    TEST_CHECK((found.gone == std::vector<Id>{ids[1], ids[2]}) && (found.away == std::set<fs::path>{file, stick}));
    TEST_CHECK((found.drives == std::vector<std::pair<Id, fs::path>>{{ids[3], "/proc"}}));
    fs::create_directories(stick); // the empty folder that a drive from fstab leaves
    TEST_CHECK((look(files.entries()).away == std::set<fs::path>{file, stick}));
    (void)files.remove({ids[4]}, 2);

    // The drive is saved with the file and survives Undo.
    const auto undo = files.remove({ids[0]}, 2);
    TEST_CHECK(files.restore(undo) == 1 && files.entries()[0].drive == stick);
    const auto state = fs::path(FileUtils::stateDir()) / "shelf.json";
    fs::create_directories(state.parent_path());
    std::ofstream(state) << files.encode();
    TEST_CHECK(HeldFiles::read(andromeda::StateFile(state), base / "data").encode() == files.encode());

    {
      DirectoryWatcher dirs;
      Store store([](Reason, const std::string&, const std::function<void()>&) {}, [] {});
      store.start(dirs);
      TEST_CHECK(runDeferredUntil([&] { return store.enabled(); }));
      TEST_CHECK(store.files().has(file) && store.files().has("/proc/version") && store.files().entries().size() == 2);
      TEST_CHECK(store.detail(file).info == nullptr);
      fs::create_directories(file.parent_path());
      std::ofstream(file) << "back";
      store.validate();
      TEST_CHECK(runDeferredUntil([&] { return store.detail(file).info != nullptr; }));
      TEST_CHECK(store.files().has(file) && store.detail(file).bytes == 4);
      fs::remove_all(stick);
      store.validate();
      TEST_CHECK(runDeferredUntil([&] { return !store.files().has(file); }));
    }
    removeTree(base);
  }

  // Recent holds what apps opened and the new files of Downloads, screenshots and Videos, newest first, each once.
  void recentTests() {
    char home[] = "/tmp/shelf-recent-XXXXXX";
    TEST_CHECK(::mkdtemp(home));
    const fs::path base = home;
    const pid_t child = ::fork(); // GLib keeps the first folders it is asked for
    TEST_CHECK(child >= 0);
    if (child == 0) {
      ::setenv("HOME", home, 1);
      ::setenv("XDG_DATA_HOME", (base / "data").c_str(), 1);
      ::setenv("XDG_CONFIG_HOME", (base / "config").c_str(), 1);
      ::setenv("XDG_RUNTIME_DIR", home, 1);
      const auto file = [&](const fs::path& path, int daysAgo) {
        fs::create_directories(path.parent_path());
        std::ofstream(path) << "x";
        fs::last_write_time(path, fs::file_time_type::clock::now() - std::chrono::days(daysAgo));
        return path;
      };
      const auto opened = file(base / "Downloads/opened.docx", 300);
      const auto download = file(base / "Downloads/new.zip", 3);
      const auto shot = file(base / "Shots/shot.png", 2);
      const auto video = file(base / "Videos/video.mp4", 1);
      (void)file(base / "Videos/.hidden", 0);
      const auto today = std::format("{:%FT%TZ}", std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()));
      fs::create_directories(base / "data");
      std::ofstream(base / "data/recently-used.xbel")
          << "<?xml version=\"1.0\" encoding=\"UTF-8\"?><xbel version=\"1.0\"><bookmark href=\"file://" << opened.string()
          << "\" added=\"2020-01-01T00:00:00Z\" modified=\"" << today << "\" visited=\"2020-01-01T00:00:00Z\"/></xbel>";
      TEST_CHECK((list(Tab::Recent, base / "Shots", {}).paths == Paths{opened, video, shot, download}));
      TEST_CHECK((list(Tab::Recent, base / "Shots", "SHOT").paths == Paths{shot}));
      TEST_CHECK((list(Tab::Downloads, {}, {}).paths == Paths{download, opened}));
      ::_exit(0);
    }
    int status = 0;
    TEST_CHECK(::waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    removeTree(base);
  }

  void storeTests() {
    char home[] = "/tmp/shelf-store-XXXXXX";
    TEST_CHECK(::mkdtemp(home));
    const fs::path base = home;
    ::setenv("XDG_DATA_HOME", (base / "data").c_str(), 1);
    ::setenv("ANDROMEDA_STATE_HOME", (base / "state").c_str(), 1);
    auto notice = Reason::None;
    {
      DirectoryWatcher dirs;
      Store store([&](Reason reason, const std::string&, const std::function<void()>&) { notice = reason; }, [] {});
      store.start(dirs);
      TEST_CHECK(runDeferredUntil([&] { return store.enabled(); }));
      const auto count = [&] { return store.files().entries().size(); };
      const auto landed = [&](std::size_t n) {
        TEST_CHECK(runDeferredUntil([&] { return count() == n; }));
      };
      const auto entry = [&](std::size_t i) -> const Detail& { return store.detail(store.files().entries()[i].path); };
      const auto refused = [&](const std::string& mime, const std::string& bytes, Reason why) {
        notice = Reason::None;
        store.paste(mime, bytes);
        TEST_CHECK(runDeferredUntil([&] { return notice != Reason::None; }));
        TEST_CHECK(notice == why);
      };

      TEST_CHECK(Store::acceptedTypes().front() == uri::kUriListMime && Store::acceptedTypes().back() == "text/html");

      store.paste(uri::kUriListMime, "# from a browser\r\nhttps://www.example.com/a?x=1\r\nhttp://news.example.org/b\r\n");
      landed(2);
      TEST_CHECK(entry(0).kind == Kind::Link && entry(0).url == "https://www.example.com/a?x=1");
      TEST_CHECK(entry(0).title == "www.example.com" && entry(1).title == "news.example.org");
      const auto linkFile = store.files().entries()[0].path;
      TEST_CHECK(linkFile.extension() == ".desktop" && linkFile.filename().native().starts_with("Shelf-"));
      TEST_CHECK(describe(linkFile, true).url == entry(0).url && describe(linkFile, false).kind == Kind::File);

      store.paste("text/x-moz-url", utf16le("https://example.com/p\nExample Page", true));
      landed(3);
      TEST_CHECK(entry(0).kind == Kind::Link && entry(0).url == "https://example.com/p" && entry(0).title == "Example Page");

      store.paste("text/plain", "  https://rust-lang.org/\n");
      landed(4);
      TEST_CHECK(entry(0).kind == Kind::Link && entry(0).title == "rust-lang.org");

      store.paste("text/html", "<meta charset='utf-8'><a href=\"https://example.com/x?a=1&amp;b=2\">  Read\n the <b>docs</b> a;b \\ c</a>");
      landed(5);
      TEST_CHECK(entry(0).kind == Kind::Link && entry(0).url == "https://example.com/x?a=1&b=2");
      TEST_CHECK(entry(0).title == "Read the docs a;b \\ c");

      store.paste("text/html", "<p>Fish &amp; chips &lt;3 &#39;hi&#39; &#x263A;</p><script>evil()</script><p>second&nbsp;line</p>");
      landed(6);
      TEST_CHECK(entry(0).kind == Kind::Text);
      TEST_CHECK(entry(0).text == "Fish & chips <3 'hi' \xE2\x98\xBA\n\nsecond line");

      store.paste("text/plain;charset=utf-8", "h\xC3\xA9llo w\xC3\xB6rld\nsecond\nthird\nfourth\nfifth\n\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E");
      landed(7);
      TEST_CHECK(entry(0).kind == Kind::Text && entry(0).characters == 41);
      TEST_CHECK(entry(0).text == "h\xC3\xA9llo w\xC3\xB6rld\nsecond\nthird\nfourth");
      const auto textFile = store.files().entries()[0].path;

      const fs::path mine = base / "mine.txt";
      std::ofstream(mine) << "my own notes";
      store.paste(uri::kUriListMime, uri::fileUri(mine.native()) + "\r\n" + uri::fileUri(base.native()) + "\r\n");
      landed(9);
      TEST_CHECK(store.files().entries()[0].path == mine);
      TEST_CHECK(runDeferredUntil([&] { return entry(0).bytes == 12 && entry(1).directory; }));
      TEST_CHECK(entry(0).kind == Kind::File && entry(1).kind == Kind::File);
      TEST_CHECK(store.detail("/not/held").kind == Kind::File);

      refused(uri::kUriListMime, "ftp://example.com/file\r\n", Reason::OnlyWeb);
      refused(uri::kUriListMime, "https://example.com/\r\n" + uri::fileUri(mine.native()) + "\r\n", Reason::OnlyWeb);
      refused("text/plain", std::string(4 * 1024 * 1024 + 1, 'a'), Reason::TextTooLarge);
      refused("text/html", "<script>x</script>", Reason::Refused);
      TEST_CHECK(count() == 9);

      const auto ids = store.files().ids();
      const auto at = [&](std::size_t i) { return std::vector<Id>{ids[i]}; };
      const auto files = store.payload({ids[0], ids[1]});
      TEST_CHECK(files.mimes == std::vector<std::string>{uri::kUriListMime});
      TEST_CHECK(files.data(uri::kUriListMime) == uri::fileUri(mine.native()) + "\r\n" + uri::fileUri(base.native()) + "\r\n");

      const auto text = store.payload(at(2));
      TEST_CHECK((text.mimes == std::vector<std::string>{"text/plain;charset=utf-8", "text/plain", "UTF8_STRING", uri::kUriListMime}));
      TEST_CHECK(text.data("UTF8_STRING") == "h\xC3\xA9llo w\xC3\xB6rld\nsecond\nthird\nfourth\nfifth\n\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E");
      TEST_CHECK(text.data(uri::kUriListMime) == uri::fileUri(textFile.native()) + "\r\n");
      TEST_CHECK(reply(text, "text/plain") == text.data("text/plain;charset=utf-8"));

      const auto link = store.payload(at(4));
      TEST_CHECK((link.mimes == std::vector<std::string>{uri::kUriListMime, "text/x-moz-url", "text/plain;charset=utf-8"}));
      TEST_CHECK(link.data(uri::kUriListMime) == "https://example.com/x?a=1&b=2\r\n");
      TEST_CHECK(link.data("text/plain;charset=utf-8") == "https://example.com/x?a=1&b=2");
      TEST_CHECK(link.data("text/x-moz-url") == utf16le("https://example.com/x?a=1&b=2\nRead the docs a;b \\ c", false));
      TEST_CHECK(reply(link, "text/x-moz-url") == link.data("text/x-moz-url"));

      const auto mix = store.payload({ids[0], ids[2], ids[4]});
      TEST_CHECK((mix.mimes == std::vector<std::string>{uri::kUriListMime, "text/plain;charset=utf-8", "text/plain"}));
      TEST_CHECK(mix.data(uri::kUriListMime) == uri::fileUri(mine.native()) + "\r\n" + uri::fileUri(textFile.native())
                                                    + "\r\nhttps://example.com/x?a=1&b=2\r\n");
      TEST_CHECK(mix.data("text/plain") == text.data("text/plain") + "\nhttps://example.com/x?a=1&b=2");
      TEST_CHECK(store.payload({}).mimes.empty());
    }
    bool drained = false;
    andromeda::runFileOpAsync([] { return true; }, [&](bool) { drained = true; });
    TEST_CHECK(runDeferredUntil([&] { return drained; }));
    removeTree(base);
  }

  // A manifest of a newer version is kept when the Shelf next saves, and no capture it may own is deleted, on this
  // start or a later one.
  void damagedTests() {
    char home[] = "/tmp/shelf-damaged-XXXXXX";
    TEST_CHECK(::mkdtemp(home));
    const fs::path base = home;
    ::setenv("XDG_DATA_HOME", (base / "data").c_str(), 1);
    ::setenv("ANDROMEDA_STATE_HOME", (base / "state").c_str(), 1);
    const auto storage = base / "data/andromeda/shelf";
    // An import its manifest recorded, the journal link not yet removed.
    auto capture = importData(storage, "text/plain", "owned by the newer one", 1);
    TEST_CHECK(capture);
    capture->pending.reset();
    const auto state = fs::path(FileUtils::stateDir()) / "shelf.json";
    fs::create_directories(state.parent_path());
    const std::string newer = R"({"version":2})";
    std::ofstream(state) << newer;
    const auto textOf = [](const fs::path& path) {
      std::ifstream in(path);
      return std::string(std::istreambuf_iterator<char>(in), {});
    };
    const auto quiet = [](Reason, const std::string&, const std::function<void()>&) {};
    {
      DirectoryWatcher dirs;
      Store store(quiet, [] {});
      store.start(dirs);
      TEST_CHECK(runDeferredUntil([&] { return store.enabled(); }));
      TEST_CHECK(store.files().entries().empty() && textOf(state) == newer);
      store.paste("text/plain", "new");
      TEST_CHECK(runDeferredUntil([&] { return store.files().entries().size() == 1; }));
      TEST_CHECK(waitWritesLanded());
      TEST_CHECK(textOf(state.string() + ".broken") == newer);
      TEST_CHECK(HeldFiles::read(andromeda::StateFile(state), storage).entries().size() == 1);
    }
    TEST_CHECK(waitWritesLanded());
    {
      DirectoryWatcher dirs;
      Store store(quiet, [] {});
      store.start(dirs);
      TEST_CHECK(runDeferredUntil([&] { return store.enabled(); }));
      TEST_CHECK(store.files().entries().size() == 1 && fs::exists(capture->path));

      // Clearing the Shelf leaves no manifest that names what was on it, nor a copy of one.
      std::ofstream(state.string() + ".bad") << newer;
      store.clear();
      TEST_CHECK(store.files().entries().empty());
    } // leaving writes at once
    TEST_CHECK(waitWritesLanded());
    TEST_CHECK(!fs::exists(state.string() + ".broken") && !fs::exists(state.string() + ".bad"));
    TEST_CHECK(HeldFiles::read(andromeda::StateFile(state), storage).entries().empty());

    // A damaged manifest loads as an empty Shelf: clearing that replaces it, and keeps no copy.
    std::ofstream(state, std::ios::trunc) << newer;
    {
      DirectoryWatcher dirs;
      Store store(quiet, [] {});
      store.start(dirs);
      TEST_CHECK(runDeferredUntil([&] { return store.enabled(); }));
      store.clear();
    }
    TEST_CHECK(waitWritesLanded());
    TEST_CHECK(textOf(state) != newer && !fs::exists(state.string() + ".broken"));
    const auto away = base / "away/shelf.json";
    fs::create_directories(away.parent_path());
    fs::rename(state, away);
    fs::create_symlink(away, state);
    {
      DirectoryWatcher dirs;
      Store store(quiet, [] {});
      store.start(dirs);
      TEST_CHECK(runDeferredUntil([&] { return store.enabled(); }));
      store.paste("text/plain", "behind a link");
      TEST_CHECK(runDeferredUntil([&] { return store.files().entries().size() == 1; }));
      TEST_CHECK(waitWritesLanded());
      TEST_CHECK(fs::is_symlink(state));
      TEST_CHECK(HeldFiles::read(andromeda::StateFile(away), storage).entries().size() == 1);
    }
    bool drained = false;
    andromeda::runFileOpAsync([] { return true; }, [&](bool) { drained = true; });
    TEST_CHECK(runDeferredUntil([&] { return drained; }));
    removeTree(base);
  }

  // The dock takes drops for the Shelf from login on, before any panel exists.
  void unbuiltPanelTests() {
    char home[] = "/tmp/shelf-unbuilt-XXXXXX";
    TEST_CHECK(::mkdtemp(home));
    const fs::path base = home;
    ::setenv("XDG_DATA_HOME", (base / "data").c_str(), 1);
    ::setenv("ANDROMEDA_STATE_HOME", (base / "state").c_str(), 1);
    ::setenv("ANDROMEDA_CONFIG_HOME", (base / "config").c_str(), 1);
    const fs::path file = base / "kept.txt";
    std::ofstream(file) << "kept";
    {
      DirectoryWatcher dirs;
      ConfigService config;
      ShellWaylandConnection wayland;
      RenderContext context;
      ToastOverlay toast;
      Store* docked = nullptr;
      int dockChanges = 0;
      Shelf shelf(wayland, config, context,
                  DockHooks{
                      .setShelf = [&](Store* store, const std::function<void()>&) { docked = store; },
                      .shelfChanged = [&] { ++dockChanges; },
                      .visibleOn = [](wl_output*) { return false; },
                  },
                  toast);
      shelf.start(dirs);
      TEST_CHECK(docked != nullptr && runDeferredUntil([&] { return docked->enabled(); }));
      const int before = dockChanges;
      const auto drop = docked->receiver([](float, float) { return true; }).begin();
      std::optional<bool> accepted;
      drop(uri::kUriListMime, uri::fileUri(file.native()) + "\r\n", [&](bool ok) { accepted = ok; }, {});
      TEST_CHECK(runDeferredUntil([&] { return accepted.has_value(); }));
      TEST_CHECK(*accepted && docked->files().has(file) && dockChanges > before);
    }
    bool drained = false;
    andromeda::runFileOpAsync([] { return true; }, [&](bool) { drained = true; });
    TEST_CHECK(runDeferredUntil([&] { return drained; }));
    removeTree(base);
  }
}

namespace {
  // What a newer version wrote in the manifest stays through a read, a change and a save.
  void newerKeyTests() {
    using namespace shelf;
    namespace fs = std::filesystem;
    char home[] = "/tmp/shelf-newer-XXXXXX";
    TEST_CHECK(::mkdtemp(home));
    const fs::path base = home;
    const auto state = base / "shelf.json";
    std::ofstream(state) << R"({"version":1,"output":"","right":true,"position":0.5,"sort":"name",)"
                            R"("held":[["file:///a",1,"",{"note":"one"}],["file:///b",1,"file:///mnt","blue"]],)"
                            R"("owned":[["Shelf-1.txt",2,3,0,"sha"]]})";
    auto files = HeldFiles::read(andromeda::StateFile(state), base);
    TEST_CHECK(files.entries().size() == 2 && files.captures().size() == 1);
    TEST_CHECK(files.park({"/c", "/a"}, 5).empty());
    const auto undo = files.remove({files.entries()[2].id}, 6);
    TEST_CHECK(files.restore(undo) == 1);
    const std::string saved = files.encode();
    TEST_CHECK(saved.contains(R"("sort":"name")") && saved.contains(R"(["file:///c",5])"));
    TEST_CHECK(saved.contains(R"(["file:///a",5,"",{"note":"one"}])"));
    TEST_CHECK(saved.contains(R"(["file:///b",1,"file:///mnt","blue"])"));
    TEST_CHECK(saved.contains(R"(["Shelf-1.txt",2,3,0,"sha"])"));
    fs::remove_all(base);
  }
} // namespace

TEST_MAIN(shelf) {
  using namespace shelf;
  namespace fs = std::filesystem;
  newerKeyTests();
  recentTests();
  HeldFiles files;
  TEST_CHECK(files.park({"/a", "/b", "/c"}, 1).empty());
  TEST_CHECK(files.uris(files.ids()) == "file:///a\r\nfile:///b\r\nfile:///c\r\n");
  for (auto [dropped, alt, performed, finished, action] : {
       std::tuple{true, true, true, true, DropCopy}, {false, false, true, true, DropMove},
       {true, false, false, true, DropCopy}, {true, false, true, false, DropCopy},
       {true, false, true, true, DropAsk}, {true, false, true, true, DropNone}}) {
    Transfer t{files.ids(), 9};
    t.release(9, dropped, alt);
    TEST_CHECK(t.finish(files, performed, finished, action, 2).empty());
    TEST_CHECK(files.entries().size() == 3);
  }
  Transfer stale{files.ids(), 33};
  stale.release(32, true, false);
  TEST_CHECK(stale.finish(files, true, true, DropCopy, 2).empty());
  Transfer out{{files.ids()[1]}, 4};
  out.release(4, true, false);
  TEST_CHECK(files.entries().size() == 3);
  const auto undo = out.finish(files, true, true, DropMove, 2);
  TEST_CHECK(files.entries().size() == 2 && !files.has("/b"));
  files.restore(undo);
  TEST_CHECK(files.entries().size() == 3 && files.entries()[1].path == "/b");
  Transfer concurrent{files.ids(), 10};
  concurrent.release(10, true, false);
  TEST_CHECK(files.park({"/b"}, 3).empty());
  TEST_CHECK(concurrent.finish(files, true, true, DropCopy, 4).size() == 2);
  TEST_CHECK(files.entries().size() == 1 && files.has("/b"));
  for (int i = 0; i < 199; ++i) TEST_CHECK(files.park({"/doc" + std::to_string(i)}, 5).empty());
  TEST_CHECK(files.park({"/last"}, 6) == Paths{"/b"});
  TEST_CHECK(files.entries().size() == 200);
  TEST_CHECK(files.park({"/doc0", "/new", "/doc0"}, 7) == Paths{"/doc1"});
  TEST_CHECK(files.entries()[0].path == "/doc0" && files.entries()[1].path == "/new");
  TEST_CHECK(files.entries().size() == 200);
  TEST_CHECK(!validPath("../foo") && !validPath("/a/../bad"));
  HeldFiles renamed;
  TEST_CHECK(renamed.park({"/docs/a", "/docs/b", "/docs/c"}, 3).empty());
  const auto earlier = renamed.ids();
  TEST_CHECK(!renamed.renamed("/docs/a", "/elsewhere/a"));
  TEST_CHECK(renamed.renamed("/docs/a", "/docs/b"));
  TEST_CHECK(renamed.entries().size() == 2 && renamed.entries()[0].path == "/docs/b");
  TEST_CHECK(renamed.remove({earlier.front()}, 6).empty());
  char tmp[] = "/tmp/shelf-test-XXXXXX";
  TEST_CHECK(::mkdtemp(tmp));
  const fs::path root = tmp;
  const auto capture = importData(root, "text/plain", "park me", 7);
  TEST_CHECK(capture && fs::file_size(capture->path) == 7);
  TEST_CHECK(!importData(root, "text/html", "body", 7));
  TEST_CHECK(!importData(root, "text/plain", std::string(4 * 1024 * 1024 + 1, 'a'), 7));
  files.keep(*capture, 7);
  TEST_CHECK(files.park({capture->path}, 7).size() == 1);
  TEST_CHECK(files.captures()[0].expires == 0);
  auto dropped = files.remove({files.entries()[0].id}, 8);
  TEST_CHECK(files.nextExpiry() == 8 + kRetention);
  TEST_CHECK(purge(root, files.captures(), 8 + kRetention - 1).empty());
  const auto staleExpiry = files.captures();
  TEST_CHECK(files.restore(dropped) == 1);
  TEST_CHECK(purge(root, staleExpiry, 9 + kRetention).empty() && fs::exists(capture->path));
  TEST_CHECK(!files.nextExpiry());
  TEST_CHECK(purge(root, files.captures(), 9 + kRetention).empty());
  std::ofstream(root / "state") << files.encode();
  auto again = HeldFiles::read(andromeda::StateFile(root / "state"), root);
  TEST_CHECK(again.encode() == files.encode());
  const auto olderUndo = again.remove({again.entries()[0].id}, 10);
  TEST_CHECK(olderUndo.size() == 1);
  auto gone = purge(root, again.captures(), 10 + kRetention);
  TEST_CHECK(gone.size() == 1 && !fs::exists(capture->path));
  TEST_CHECK(again.restore(olderUndo) == 0);
  TEST_CHECK(again.park({capture->path}, 11 + kRetention).empty() && !again.has(capture->path));
  again.forget(gone);
  TEST_CHECK(again.restore(olderUndo) == 0);
  TEST_CHECK(again.captures().empty() && !again.nextExpiry());
  const auto victim = root / "keep";
  std::ofstream(victim) << "user file";
  fs::create_symlink(victim, capture->path);
  (void)purge(root, {{capture->path, capture->device, capture->inode, 99}}, 100);
  TEST_CHECK(fs::is_symlink(capture->path) && fs::exists(victim));
  const auto storage = root / "recovery";
  const auto config = root / "recovery.json";
  const auto staging = storage / ".andromeda-pending";
  auto confirmed = importData(storage, "text/plain", "manifest accepted", 15);
  TEST_CHECK(confirmed);
  HeldFiles committed;
  committed.keep(*confirmed, 15);
  (void)committed.park({confirmed->path}, 15);
  std::ofstream(config) << committed.encode();
  const pid_t child = ::fork();
  TEST_CHECK(child >= 0);
  if (child == 0) {
    // Skip destructor/exit handlers: the bytes are present but no manifest write happened.
    ::_exit(importData(storage, "text/plain", "no manifest", 16) ? 0 : 1);
  }
  int childStatus = 0;
  TEST_CHECK(::waitpid(child, &childStatus, 0) == child && WIFEXITED(childStatus) && WEXITSTATUS(childStatus) == 0);
  TEST_CHECK(std::distance(fs::directory_iterator(staging), fs::directory_iterator{}) == 2);
  auto replaced = importData(storage, "text/plain", "old payload", 17);
  TEST_CHECK(replaced);
  fs::remove(replaced->path);
  std::ofstream(replaced->path) << "replacement";
  const auto external = storage / "Shelf-unrelated.txt";
  std::ofstream(external) << "unrelated";
  bool trusted = false;
  auto committedAgain = HeldFiles::read(andromeda::StateFile(config), storage, &trusted);
  TEST_CHECK(trusted);
  recoverImports(storage, committedAgain);
  // Still-locking imports cannot be swept by another Shell.
  TEST_CHECK(std::distance(fs::directory_iterator(staging), fs::directory_iterator{}) == 2);
  confirmed->pending.reset();
  replaced->pending.reset();
  recoverImports(storage, committedAgain);
  TEST_CHECK(fs::exists(confirmed->path) && fs::file_size(confirmed->path) == 17);
  TEST_CHECK(fs::file_size(replaced->path) == 11 && fs::file_size(external) == 9);
  TEST_CHECK(fs::is_empty(staging));
  TEST_CHECK(std::distance(fs::directory_iterator(storage), fs::directory_iterator{}) == 4);

  const auto settled = importData(storage, "text/plain", "keep after receipt", 18);
  TEST_CHECK(settled && settleImport(storage, *settled));
  TEST_CHECK(fs::exists(settled->path) && fs::is_empty(staging));
  std::ofstream(config) << "not a manifest";
  (void)HeldFiles::read(andromeda::StateFile(config), storage, &trusted);
  TEST_CHECK(!trusted);
  fs::remove(config);
  (void)HeldFiles::read(andromeda::StateFile(config), storage, &trusted);
  TEST_CHECK(trusted);
  removeTree(root);
  storeTests();
  damagedTests();
  unbuiltPanelTests();
  driveTests();
  return 0;
}
