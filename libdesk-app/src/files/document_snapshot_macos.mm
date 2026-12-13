#import "document_snapshot_macos.h"

#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {
  NSData* readFile(int fd, NSUInteger limit) {
    struct stat before {};
    if (fstat(fd, &before) != 0 || !S_ISREG(before.st_mode) || before.st_size <= 0 ||
        static_cast<NSUInteger>(before.st_size) > limit) {
      return nil;
    }
    NSMutableData* bytes = [NSMutableData dataWithLength:static_cast<NSUInteger>(before.st_size)];
    auto* out = static_cast<unsigned char*>(bytes.mutableBytes);
    NSUInteger offset = 0;
    while (offset < bytes.length) {
      const ssize_t count = read(fd, out + offset, bytes.length - offset);
      if (count < 0 && errno == EINTR) {
        continue;
      }
      if (count <= 0) {
        return nil;
      }
      offset += static_cast<NSUInteger>(count);
    }
    struct stat after {};
    if (fstat(fd, &after) != 0 || before.st_size != after.st_size ||
        before.st_mtimespec.tv_sec != after.st_mtimespec.tv_sec || before.st_mtimespec.tv_nsec != after.st_mtimespec.tv_nsec ||
        before.st_ctimespec.tv_sec != after.st_ctimespec.tv_sec || before.st_ctimespec.tv_nsec != after.st_ctimespec.tv_nsec) {
      return nil;
    }
    return [bytes copy];
  }
} // namespace

NSData* DeskReadDocumentSnapshot(NSURL* url, NSUInteger limit) {
  if ([NSThread isMainThread] || !url.isFileURL || limit == 0 || limit > 32U * 1024U * 1024U) {
    return nil;
  }
  const BOOL scoped = [url startAccessingSecurityScopedResource];
  const char* path = url.fileSystemRepresentation;
  const int fd = path ? open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK) : -1;
  NSData* result = nil;
  if (fd >= 0) {
    result = readFile(fd, limit);
    close(fd);
  }
  if (scoped) {
    [url stopAccessingSecurityScopedResource];
  }
  return result;
}
