#pragma once

#include "protocols/async_file_writer.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct FileInfo;

namespace shelf {
  using Id = std::uint64_t;
  using Time = std::int64_t;
  using Paths = std::vector<std::filesystem::path>;
  constexpr std::size_t kLimit = 200;
  constexpr Time kRetention = 7 * 24 * 3600;
  struct Held {
    std::filesystem::path path;
    Time parked;
    Id id;
    std::filesystem::path drive = {}; // the mount point that held it when last seen; empty on the root file system
    std::string more = {};            // a newer version's elements of the entry, as a JSON list
  };
  struct Capture {
    std::filesystem::path path;
    Id device;
    Id inode;
    Time expires = 0;
    // Even generations can be retained; the odd successor belongs to one expiry worker.
    std::shared_ptr<std::atomic<Id>> lease = std::make_shared<std::atomic<Id>>(0);
    Id generation = 0;
    std::shared_ptr<void> pending; // live import lock; not part of the manifest
    std::string more = {};         // as Held::more
    [[nodiscard]] bool deleting() const { return (lease->load() & 1U) != 0; }
    bool operator==(const Capture&) const = default;
  };
  struct Removed {
    std::size_t index;
    Held entry;
    std::optional<Capture> capture;
  };
  using Undo = std::vector<Removed>;

  class HeldFiles {
  public:
    std::string output;
    bool right = true;
    double position = 0.5;
    const auto& entries() const { return m_items; }
    const auto& captures() const { return m_captures; }
    bool has(const std::filesystem::path&) const;
    Paths park(const Paths&, Time);
    bool renamed(const std::filesystem::path&, const std::filesystem::path&);
    Undo remove(const std::vector<Id>&, Time);
    bool onDrives(const std::vector<std::pair<Id, std::filesystem::path>>&); // Presence::drives; true when one is new
    std::size_t restore(const Undo&);
    void keep(Capture, Time);
    std::optional<Time> nextExpiry() const;
    void forget(const std::vector<Capture>&);
    std::vector<Id> ids() const;
    std::string uris(const std::vector<Id>&) const;
    std::string encode() const;
    // The good entries of the manifest; one with anything else is marked damaged. trusted: nothing of it was lost.
    static HeldFiles read(const andromeda::StateFile&, const std::filesystem::path&, bool* trusted = nullptr);
  private:
    bool decode(const std::string&, const std::filesystem::path&);
    bool setExpiry(const std::filesystem::path&, Time);
    std::vector<Held> m_items;
    std::vector<Capture> m_captures;
    Id m_next = 1;
    std::string m_more; // a newer version's keys of the manifest, as a JSON object
  };

  // Which held files are there, looked up on a worker thread.
  struct Presence {
    std::vector<Id> gone;                                     // deleted or moved
    std::set<std::filesystem::path> away;                     // on a drive that is not mounted now
    std::vector<std::pair<Id, std::filesystem::path>> drives; // there, on another drive than recorded
  };
  Presence look(const std::vector<Held>&);
  // The mount point that holds a path, empty on the root file system; nullopt when the path cannot be read. A share of
  // gvfs counts as a drive.
  std::optional<std::filesystem::path> driveOf(const std::filesystem::path&);
  bool mounted(const std::filesystem::path& drive);

  struct Transfer {
    std::vector<Id> ids;
    std::optional<std::uint32_t> drag;
    bool released = false;
    void release(std::uint32_t id, bool dropped, bool alt);
    Undo finish(HeldFiles&, bool performed, bool finished, std::uint32_t action, Time);
  };

  enum class Kind { File, Link, Text };
  // What a held path is and the facts a card shows; computed off the UI thread and cached by the Store.
  struct Detail {
    Kind kind = Kind::File;
    std::string url, title, text;
    std::size_t characters = 0;
    std::uintmax_t bytes = 0;
    bool directory = false;
    std::shared_ptr<const FileInfo> info; // null once the file is gone
  };
  // Worker thread. Only a Shelf capture (`capture`) can be a Link (.desktop, Type=Link, http(s) URL) or Text (.txt).
  Detail describe(const std::filesystem::path&, bool capture);

  constexpr std::size_t kMaxUrl = 2048;
  constexpr std::size_t kMaxTitle = 512;
  constexpr std::size_t kPreviewBytes = 256;
  inline constexpr char kLinkMime[] = "application/x-desktop";
  inline constexpr char kMozUrlMime[] = "text/x-moz-url";
  inline constexpr char kHtmlMime[] = "text/html";
  inline constexpr char kPlainMime[] = "text/plain";
  inline constexpr char kPlainUtf8Mime[] = "text/plain;charset=utf-8";
  inline constexpr char kUtf8StringMime[] = "UTF8_STRING";

  bool isWebUrl(std::string_view);
  // One capture to import: `mime` selects the file suffix, `bytes` is the file content.
  struct Piece {
    std::string mime;
    std::string bytes;
  };
  // What the Shelf tells the user. Worker threads give only the reason; the panel words it on the main thread.
  enum class Reason : std::uint8_t {
    None,
    Refused,
    OnlyWeb,
    Full,
    ImageTooLarge,
    TextTooLarge,
    SomeRefused,
    Unpinned,
    Removed,
    NotRestored,
    NotSaved,
  };
  // Web and text drops (every drop except local files and images) as the captures they become; empty with `refusal`
  // set when nothing can be held. Bounded by byteLimit(mime).
  std::vector<Piece> intake(std::string_view mime, std::string_view bytes, Reason& refusal);

  struct Source {
    Kind kind = Kind::File;
    std::filesystem::path path;
    std::string url, title;
  };
  struct Payload {
    std::vector<std::string> mimes;
    // Bytes of one offered type, built when asked; reads a text capture from disk.
    std::function<std::string(const std::string& mime)> data;
    // The same bytes without blocking the caller: a text capture is read on the BlockingPool.
    std::function<void(const std::string& mime, std::function<void(const std::string&)> reply)> later;
  };
  Payload payloadOf(std::vector<Source>);

  bool validPath(const std::filesystem::path&);
  std::size_t byteLimit(std::string_view);
  // `full` is set when the quota or the capture count is why nothing was imported.
  std::optional<Capture> importData(const std::filesystem::path&, std::string_view, const std::string&, Time,
                                    bool* full = nullptr);
  // Stage links journal which raw captures on disk are our own. `whole`: `files` names all that was recorded.
  void recoverImports(const std::filesystem::path&, const HeldFiles&, bool whole = true);
  bool settleImport(const std::filesystem::path&, const Capture&);
  std::vector<Capture> purge(const std::filesystem::path&, const std::vector<Capture>&, Time);
}
