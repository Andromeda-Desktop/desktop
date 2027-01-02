#pragma once

#include "core/sys/sys.h"
#include "core/poll_source.h"
#include "core/timer_manager.h"
#include "core/idle_worker_slots.h"
#include "render/core/image_file_loader.h"
#include "render/core/texture_handle.h"
#include "render/core/wallpaper_types.h"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class GlSharedContext;
class RenderBackend;
class TextureManager;

enum class SharedTextureKind : std::uint8_t {
  Color,
  // Single-channel texture built from the image's first channel (desktop widget wallpaper masks).
  AlphaMask,
};

// Physical pixels a texture still has to cover where it is drawn. The cache halves the decoded image with a 2x2 box
// filter while the result stays at least this large on both axes: exactly the mip levels the GPU would generate and
// never sample for that coverage, so nothing on screen changes. An empty coverage keeps the full resolution, as do
// disabled mipmaps (the renderer then samples the base level directly, so dropping it would change pixels).
// With centerCrop the image is drawn 1:1 around the output center: the cache keeps only the centered width x height
// region at full resolution (an unblurred request only; the shader then sees that region as the whole image).
struct TextureCoverage {
  int width = 0;
  int height = 0;
  bool centerCrop = false;

  [[nodiscard]] bool empty() const noexcept { return width <= 0 || height <= 0; }
  bool operator==(const TextureCoverage&) const = default;
};

// A screen that shows a picture blurred, lengths in logical px.
struct SharedTextureScreen {
  int width = 0;
  int height = 0;
  // How the picture lies on the screen, as its WallpaperNode draws it.
  WallpaperFillMode fillMode = WallpaperFillMode::Crop;
  Color fillColor = rgba(0.0F, 0.0F, 0.0F, 1.0F);
  WallpaperSpanParams span{};
  // The Gaussian sigma of the blur and the saturation of the colour.
  float sigma = 0.0F;
  float saturation = 1.0F;

  [[nodiscard]] bool empty() const noexcept { return width <= 0 || height <= 0; }
  bool operator==(const SharedTextureScreen&) const = default;
};

struct SharedTextureRequest {
  std::string path;
  SharedTextureKind kind = SharedTextureKind::Color;
  TextureCoverage coverage;
  // Blur radius as a fraction of the texture's longer side (0 = sharp), so it looks the same at every reduction.
  float blur = 0.0F;
  // Not empty (and blur 0): the texture is what this screen shows, blurred, as small as the blur allows. It is drawn
  // as a WallpaperSourceKind::Frame.
  SharedTextureScreen screen;

  bool operator==(const SharedTextureRequest&) const = default;
};

// `picture` (the grid of an imageWidth x imageHeight texture) as `screen` lays that texture out: a grid over the
// screen, with the fill colour where the picture does not reach. An empty picture stays empty.
[[nodiscard]] LumaGrid
lumaGridOnScreen(const LumaGrid& picture, int imageWidth, int imageHeight, const SharedTextureScreen& screen);

// Keeps the last lumaGridOnScreen(): a drag asks for it at every step, and only another picture or screen changes it.
class ScreenLuma {
public:
  const LumaGrid& of(const LumaGrid& picture, int imageWidth, int imageHeight, const SharedTextureScreen& screen);

private:
  LumaGrid m_picture;
  int m_imageWidth = 0;
  int m_imageHeight = 0;
  SharedTextureScreen m_screen;
  LumaGrid m_grid;
};

// Path-keyed, refcounted cache for large image textures (wallpapers and their masks). Images are decoded on a
// background thread and uploaded from dispatch() on the main thread, so a huge file never blocks the event loop.
//
// With a shared EGL context every consumer (wallpaper, backdrop, lockscreen, editors) shares one upload. Without
// one, each entry is uploaded into the RenderBackend its consumer draws with; the decode is still shared.
class SharedTextureCache : public PollSource {
public:
  // A consumer's hold on one texture. Releases its reference when destroyed or reset. texture() stays invalid while
  // the image decodes, after a decode failure, between a GPU reset and the re-upload that follows it, and while the
  // texture is parked.
  class Lease {
  public:
    Lease() = default;
    ~Lease();

    Lease(const Lease&) = delete;
    Lease& operator=(const Lease&) = delete;

    Lease(Lease&& other) noexcept;
    Lease& operator=(Lease&& other) noexcept;

    [[nodiscard]] bool empty() const noexcept { return m_cache == nullptr; }
    [[nodiscard]] TextureHandle texture() const;
    // The brightness of what texture() holds, per place; stays while the texture is parked, empty before the first one.
    [[nodiscard]] const LumaGrid& luma() const;
    struct Size {
      int width = 0;
      int height = 0;
    };
    // The size of what texture() holds; stays as luma() does.
    [[nodiscard]] Size size() const;
    // Whether the image is wider than high, before any reduction; stays while the texture is parked.
    [[nodiscard]] bool landscape() const;
    [[nodiscard]] bool failed() const;
    // Re-targets the lease at another coverage. The current texture stays valid until the new one is uploaded, then
    // onChange fires, from the main loop and never inside this call.
    void setCoverage(TextureCoverage coverage);
    // For a lease acquired with Parking::Allowed: nothing draws the texture until unpark(). Once every lease on it is
    // parked it leaves GPU memory, as soon as its pixels are saved; if they cannot be saved it stays.
    void park();
    // Asks for the texture again: texture() is valid at once, or onChange fires when it is or failed(). The saved
    // pixels bring back what was shown, whatever became of the file. After a failure, park() and unpark() try again.
    void unpark();
    void reset();

  private:
    friend class SharedTextureCache;

    Lease(SharedTextureCache* cache, std::weak_ptr<void> lifetimeToken, std::uint64_t id);
    [[nodiscard]] SharedTextureCache* liveCache() const;

    SharedTextureCache* m_cache = nullptr;
    std::weak_ptr<void> m_lifetimeToken;
    std::uint64_t m_id = 0;
  };

  SharedTextureCache();
  ~SharedTextureCache() override;

  SharedTextureCache(const SharedTextureCache&) = delete;
  SharedTextureCache& operator=(const SharedTextureCache&) = delete;

  enum class Parking : std::uint8_t {
    Never,
    Allowed,
    Parked,
  };

  void initialize(GlSharedContext* sharedGl);

  // Takes a reference on `request`. `backend` receives the upload when there is no shared context and is ignored
  // otherwise; it must outlive the lease. `onChange` runs on the main thread from the main loop whenever the lease's
  // texture() or failed() changes. It never runs from inside acquire(), so callers can apply a texture that is
  // already resident right away. Returns an empty lease for an empty path or a missing non-shared backend.
  // Parking::Allowed saves the pixels of the texture to disk for Lease::park().
  [[nodiscard]] Lease acquire(
      SharedTextureRequest request, RenderBackend* backend, std::function<void()> onChange,
      Parking parking = Parking::Never
  );

  void abandonGpuResources() noexcept;
  // Queues a fresh decode for every entry that lost its texture in a GPU reset.
  void reloadResidentTextures();
  // Reads every file that failed again: files changed on disk. onChange tells the leases the outcome.
  void retryFailed();

  [[nodiscard]] int pollTimeoutMs() const override { return -1; }
  void dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) override;

protected:
  void doAddPollFds(std::vector<pollfd>& fds) override;

private:
  enum class EntryState : std::uint8_t {
    Loading,
    Ready,
    // Every lease is parked: only the saved pixels are left.
    Parked,
    Failed,
  };

  struct SavedPixels;

  // Which file a path named: every write or replacement changes it.
  struct FileIdentity {
    std::int64_t device = 0;
    std::int64_t inode = 0;
    std::int64_t size = 0;
    std::int64_t changed = 0;

    bool operator==(const FileIdentity&) const = default;
    static std::optional<FileIdentity> of(const std::string& path);
  };

  struct EntryKey {
    SharedTextureRequest request;
    // Upload target without a shared context; null when the shared context owns the texture.
    RenderBackend* backend = nullptr;

    bool operator==(const EntryKey&) const = default;
  };

  struct RequestHash {
    [[nodiscard]] std::size_t operator()(const SharedTextureRequest& request) const noexcept;
  };

  struct EntryKeyHash {
    [[nodiscard]] std::size_t operator()(const EntryKey& key) const noexcept;
  };

  struct Entry {
    TextureHandle handle;
    LumaGrid luma;
    Lease::Size size;
    bool landscape = false;
    int refCount = 0;
    EntryState state = EntryState::Loading;
    // Which decode the texture came from, so pixels saved from another one are not taken for it.
    std::uint64_t decode = 0;
    // The pixels the texture was uploaded from. Once set, the texture comes back from them, or from the file while it is
    // still the one they were decoded from.
    std::shared_ptr<const SavedPixels> saved;
    bool reading = false;  // a read of `saved` is under way
    bool fromFile = false; // that read failed or is late: the next decode of the same file will do
    Timer readDeadline;
  };

  struct LeaseRecord {
    EntryKey key;
    // Coverage the lease is moving to; key keeps serving until this entry is uploaded.
    std::optional<EntryKey> pending;
    std::function<void()> onChange;
    Parking parking = Parking::Never;
  };

  struct DecodedImage {
    SharedTextureRequest request;
    std::vector<std::uint8_t> pixels;
    int width = 0;
    int height = 0;
    int sourceWidth = 0;
    int sourceHeight = 0;
    bool opaque = false;
    LumaGrid luma;
    std::optional<FileIdentity> file; // none when the file changed during the decode
    bool failed = false;
  };

  void retainEntry(const EntryKey& key);
  void releaseEntry(const EntryKey& key);
  void releaseLease(std::uint64_t id);
  [[nodiscard]] const Entry* findLeaseEntry(std::uint64_t id) const;
  void setLeaseCoverage(std::uint64_t id, TextureCoverage coverage);
  void parkLease(std::uint64_t id);
  void unparkLease(std::uint64_t id);
  [[nodiscard]] bool hasActiveLease(const EntryKey& key) const;
  [[nodiscard]] bool mayPark(const EntryKey& key) const;
  // Drops the texture of an entry whose pixels are saved once every lease on it is parked.
  void parkUnused(const EntryKey& key, Entry& entry);
  void savePixels(DecodedImage image, std::uint64_t decode);
  // Loads the texture of a Loading entry: from its saved pixels, or from the file when it has none.
  void load(const EntryKey& key, Entry& entry);
  void loadFromFile(const EntryKey& key, Entry& entry);
  void notifyLeases(const std::vector<EntryKey>& changed);
  // Promotes a lease's pending entry once it is uploaded, or drops it if it failed. True if texture() changed.
  bool resolvePending(LeaseRecord& record);
  [[nodiscard]] static TextureCoverage effectiveCoverage(TextureCoverage coverage);

  void requestDecode(const SharedTextureRequest& request);
  void cancelDecodeIfUnused(const SharedTextureRequest& request);
  [[nodiscard]] bool hasLoadingEntry(const SharedTextureRequest& request) const;
  void upload(const EntryKey& key, Entry& entry, const DecodedImage& image);
  void unloadEntry(const EntryKey& key, Entry& entry);
  [[nodiscard]] TextureManager* textureManagerFor(const EntryKey& key) const;
  // Binds a context that can reach `key`'s textures. False while the context is lost; the next
  // reloadResidentTextures() requeues whatever could not be uploaded.
  [[nodiscard]] bool makeCurrentFor(const EntryKey& key);

  void workerLoop(std::size_t slot);
  void pushResult(DecodedImage image);
  void signalMain();

  GlSharedContext* m_sharedGl = nullptr;
  std::unique_ptr<TextureManager> m_textureManager;
  sys::WakeFd m_wake;
  IdleWorkerSlots m_workers{1, "dsk-decode"}; // guarded by m_queueMutex
  std::atomic<bool> m_shutdown{false};

  mutable std::mutex m_queueMutex;
  std::condition_variable m_queueCv;
  std::deque<SharedTextureRequest> m_jobQueue;

  std::mutex m_resultMutex;
  std::deque<DecodedImage> m_results;

  // Main thread only state.
  // Requests queued or decoding; a result clears its request even when no entry wants it anymore.
  std::unordered_set<SharedTextureRequest, RequestHash> m_pendingDecodes;
  // Decodes under way at retryFailed(): one that fails may have read the old file, so it is read once more.
  std::unordered_set<SharedTextureRequest, RequestHash> m_readAgain;
  std::unordered_map<EntryKey, Entry, EntryKeyHash> m_entries;
  std::unordered_map<std::uint64_t, LeaseRecord> m_leases;
  // Leases whose pending coverage was already resident when set; dispatch() switches them.
  std::vector<std::uint64_t> m_deferredSwitches;
  std::uint64_t m_nextLeaseId = 0;
  std::uint64_t m_lastDecode = 0;
  std::shared_ptr<int> m_lifetimeToken = std::make_shared<int>(0);
};
