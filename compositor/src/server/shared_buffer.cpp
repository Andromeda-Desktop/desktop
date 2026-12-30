#include "server/shared_buffer.h"

#include "wlr.h"

#include <cstddef>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <utility>

extern "C" {
#include <wlr/interfaces/wlr_buffer.h>
}

namespace andromeda {

  namespace {
    struct SharedBuffer {
      wlr_buffer base{};
      int fd = -1;
      // Mapped until sealed.
      void* pixels = nullptr;
      std::size_t size = 0;
      uint32_t format = 0;
    };

    void sharedBufferDestroy(wlr_buffer* buffer) {
      SharedBuffer* self = wl_container_of(buffer, self, base);
      wlr_buffer_finish(buffer);
      if (self->pixels != nullptr) {
        munmap(self->pixels, self->size);
      }
      close(self->fd);
      delete self;
    }

    bool sharedBufferGetShm(wlr_buffer* buffer, wlr_shm_attributes* attributes) {
      SharedBuffer* self = wl_container_of(buffer, self, base);
      *attributes = {
          .fd = self->fd,
          .format = self->format,
          .width = buffer->width,
          .height = buffer->height,
          .stride = buffer->width * 4,
          .offset = 0,
      };
      return true;
    }

    bool
    sharedBufferBeginAccess(wlr_buffer* buffer, uint32_t /*flags*/, void** data, uint32_t* format, size_t* stride) {
      SharedBuffer* self = wl_container_of(buffer, self, base);
      *data = self->pixels;
      *format = self->format;
      *stride = static_cast<size_t>(buffer->width) * 4;
      return self->pixels != nullptr;
    }

    void sharedBufferEndAccess(wlr_buffer* /*buffer*/) {}

    const wlr_buffer_impl kSharedBufferImpl = {
        .destroy = sharedBufferDestroy,
        .get_dmabuf = nullptr,
        .get_shm = sharedBufferGetShm,
        .begin_data_ptr_access = sharedBufferBeginAccess,
        .end_data_ptr_access = sharedBufferEndAccess,
    };
  } // namespace

  void WlrBufferUnlock::operator()(wlr_buffer* buffer) const { wlr_buffer_unlock(buffer); }

  LockedBuffer allocateShared(int fd, int width, int height, uint32_t format) {
    if (fd < 0) {
      return nullptr;
    }
    const std::size_t size = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4;
    if (ftruncate(fd, static_cast<off_t>(size)) != 0) {
      close(fd);
      return nullptr;
    }
    void* pixels = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (pixels == MAP_FAILED) {
      close(fd);
      return nullptr;
    }
    auto* shared = new SharedBuffer{.base = {}, .fd = fd, .pixels = pixels, .size = size, .format = format};
    wlr_buffer_init(&shared->base, &kSharedBufferImpl, width, height);
    LockedBuffer locked(wlr_buffer_lock(&shared->base));
    wlr_buffer_drop(&shared->base);
    return locked;
  }

  bool sealShared(wlr_buffer* buffer) {
    SharedBuffer* self = wl_container_of(buffer, self, base);
    // A write seal is refused while a writable mapping exists.
    munmap(std::exchange(self->pixels, nullptr), self->size);
    return fcntl(self->fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL) == 0;
  }

} // namespace andromeda
