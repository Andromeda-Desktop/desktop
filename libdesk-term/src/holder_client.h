#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

// Client side of the andromeda-ptyd wire format (apps/terminal/ptyd/src/proto.rs).
namespace term::holder {

struct WinSize {
  std::uint16_t cols = 0;
  std::uint16_t rows = 0;
  std::uint16_t xpixel = 0;
  std::uint16_t ypixel = 0;
};

struct Spawned {
  std::uint32_t req;
  std::uint64_t id;
};
struct SpawnFailed {
  std::uint32_t req;
  std::string message;
};
struct Attached {
  std::uint64_t id;
  std::uint64_t offset;
  std::vector<std::uint8_t> snapshot;
  std::vector<std::uint8_t> tail;
};
struct AttachFailed {
  std::uint64_t id;
};
struct Output {
  std::uint64_t id;
  std::uint64_t offset;
  std::vector<std::uint8_t> bytes;
};
struct WantSnapshot {
  std::uint64_t id;
};
// systemd-oomd killed the session's programs: how many, and the one in the foreground then.
struct OutOfMemory {
  std::uint32_t processes;
  std::string program;
};
struct Exited {
  std::uint64_t id;
  int status; // raw wait status
  std::optional<OutOfMemory> outOfMemory; // version 4
};
struct Orphans {
  std::vector<std::uint64_t> ids;
};
// The holder speaks min..version; a holder before 3 sends no min, read as version.
struct Version {
  std::uint32_t version;
  std::uint32_t min;
};

// Protocol version this client speaks; sent in Hello, so a holder sends it only messages it knows.
inline constexpr std::uint32_t kClientVersion = 4;

// Who sets the pty size. Under You or Viewer this client must not set it on its fd.
enum class SizeOwner : std::uint8_t { Window, You, Viewer };
struct SizeChanged {
  std::uint64_t id;
  WinSize size;
  SizeOwner owner;
};

struct WorkspacePut {
  std::uint32_t req;
  std::uint64_t id;
};
struct WorkspaceInfo {
  std::uint64_t id = 0;
  std::string name;
  std::string root;
  std::string symbol;
  bool operator==(const WorkspaceInfo&) const = default;
};
// The last command of a session, from the shell's OSC 133 marks.
enum class CommandState : std::uint8_t { None, Running, Done };
struct SessionInfo {
  std::uint64_t id = 0;
  std::uint64_t workspace = 0; // 0: none
  bool attached = false;
  std::string program; // foreground process name
  std::string cwd;
  CommandState command = CommandState::None;
  int exitCode = 0; // when command is Done
};
// The whole table; `seq` grows by one per message.
struct Workspaces {
  std::uint64_t seq = 0;
  std::vector<WorkspaceInfo> workspaces;
  std::vector<SessionInfo> sessions;
};

using Message = std::variant<Spawned, SpawnFailed, Attached, AttachFailed, Output, WantSnapshot, Exited, Orphans,
                             WorkspacePut, Workspaces, Version, SizeChanged>;

std::vector<std::uint8_t> encodeSpawn(std::uint32_t req, WinSize size, const std::string& cwd,
                                      const std::vector<std::string>& argv, const std::vector<std::string>& env);
std::vector<std::uint8_t> encodeAttach(std::uint64_t id);
// The holder answers Version; one older than Hello hangs up.
std::vector<std::uint8_t> encodeHello();
std::vector<std::uint8_t> encodeSnapshot(std::uint64_t id, std::uint64_t offset, std::span<const std::uint8_t> blob);
// Protocol 3: the window set `size` on its fd; the holder records it at its output offset and tells viewers.
std::vector<std::uint8_t> encodeTakeSize(std::uint64_t id, WinSize size);
std::vector<std::uint8_t> encodeClose(std::uint64_t id);
std::vector<std::uint8_t> encodeList();
std::vector<std::uint8_t> encodeWatch();
// The session keeps running with no client; only an explicit attach brings it back.
std::vector<std::uint8_t> encodeDetach(std::uint64_t id);
// `id` 0 creates a workspace; the holder answers WorkspacePut.
std::vector<std::uint8_t> encodePutWorkspace(std::uint32_t req, std::uint64_t id, const std::string& name,
                                             const std::string& root, const std::string& symbol);
std::vector<std::uint8_t> encodeCloseWorkspace(std::uint64_t id);
std::vector<std::uint8_t> encodeSetWorkspace(std::uint64_t session, std::uint64_t workspace);

// Splits one frame off the front of `buf`. Returns the bytes used, 0 when the frame is incomplete,
// or nullopt when the frame is malformed.
std::optional<std::size_t> decode(std::span<const std::uint8_t> buf, std::optional<Message>& out);

// $ANDROMEDA_PTYD_SOCKET, else $XDG_RUNTIME_DIR/andromeda/ptyd-1.sock.
std::string socketPath();

// Blocking connection with a receive timeout for the handshake; -1 when the holder is unreachable.
int connectSocket();

bool sendAll(int fd, std::span<const std::uint8_t> bytes);

// Reads into `buf` and appends a received SCM_RIGHTS fd to `fds`. Returns bytes read, 0 at EOF, -1 on error
// (errno set; EAGAIN when `nonblocking` and nothing is ready).
// Bytes one receive() call asks for; fewer back means the socket had no more at that time.
inline constexpr std::size_t kReceiveChunk = 64 * 1024;
long receive(int fd, std::vector<std::uint8_t>& buf, std::vector<int>& fds, bool nonblocking);

// Blocks until one message arrives (up to the socket's receive timeout). Takes the pty fd of Spawned and
// Attached into `fd`.
std::optional<Message> receiveOne(int sock, std::vector<std::uint8_t>& buf, int& fd);

// Orphaned session ids, or an empty list when the holder is unreachable.
std::vector<std::uint64_t> listOrphans();

// 2 and up takes Detach and the workspace messages; 1 is a holder older than Hello; 0 is no holder.
std::uint32_t holderVersion();

} // namespace term::holder
