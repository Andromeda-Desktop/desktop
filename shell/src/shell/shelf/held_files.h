#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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
    std::size_t restore(const Undo&);
    void keep(Capture, Time);
    std::optional<Time> nextExpiry() const;
    void forget(const std::vector<Capture>&);
    std::vector<Id> ids() const;
    std::string uris(const std::vector<Id>&) const;
    std::string encode() const;
    static HeldFiles read(const std::filesystem::path&, const std::filesystem::path&, bool* trusted = nullptr);
  private:
    bool setExpiry(const std::filesystem::path&, Time);
    std::vector<Held> m_items;
    std::vector<Capture> m_captures;
    Id m_next = 1;
  };

  struct Transfer {
    std::vector<Id> ids;
    std::optional<std::uint32_t> drag;
    bool released = false;
    void release(std::uint32_t id, bool dropped, bool alt);
    Undo finish(HeldFiles&, bool performed, bool finished, std::uint32_t action, Time);
  };

  bool needsPayload(std::string_view list);
  bool validPath(const std::filesystem::path&);
  std::size_t byteLimit(std::string_view);
  std::optional<Capture> importData(const std::filesystem::path&, std::string_view, const std::string&, Time);
  // Stage links are an ownership journal for raw captures already on disk.
  void recoverImports(const std::filesystem::path&, const HeldFiles&);
  bool settleImport(const std::filesystem::path&, const Capture&);
  std::vector<Capture> purge(const std::filesystem::path&, const std::vector<Capture>&, Time);
}
