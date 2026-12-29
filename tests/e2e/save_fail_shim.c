// LD_PRELOAD into the shell: while $HOLD_SAVE exists, the next picture's save waits, and fails 30 ms after a surface
// was told to fade out: in the middle of the screenshot preview's fade. Fades count once $HOLD_SAVE.fade exists, so the
// flash of the capture does not. It logs "save-shim: held" and "save-shim: failed".
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client-core.h>

#define OPACITY 2 // dsk_surface_v1.property

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t fading = PTHREAD_COND_INITIALIZER;
static unsigned fades;

int rename(const char* from, const char* to) {
  static int (*real)(const char*, const char*);
  if (real == NULL) {
    real = (int (*)(const char*, const char*))dlsym(RTLD_NEXT, "rename");
  }
  const char* hold = getenv("HOLD_SAVE");
  const size_t length = strlen(to);
  if (hold == NULL || length < 4 || strcmp(to + length - 4, ".png") != 0 || unlink(hold) != 0) {
    return real(from, to);
  }
  struct timespec end;
  clock_gettime(CLOCK_REALTIME, &end);
  end.tv_sec += 20;
  pthread_mutex_lock(&mutex);
  const unsigned before = fades;
  fprintf(stderr, "save-shim: held\n");
  int late = 0;
  while (fades == before && late == 0) {
    late = pthread_cond_timedwait(&fading, &mutex, &end);
  }
  pthread_mutex_unlock(&mutex);
  usleep(30000);
  fprintf(stderr, late == 0 ? "save-shim: failed\n" : "save-shim: no fade came\n");
  errno = EIO;
  return -1;
}

static int counts(void) {
  char path[4096];
  const char* hold = getenv("HOLD_SAVE");
  return hold != NULL && snprintf(path, sizeof(path), "%s.fade", hold) < (int)sizeof(path) && access(path, F_OK) == 0;
}

// Every request of the shell comes through here; its arguments go on unchanged.
struct wl_proxy* wl_proxy_marshal_flags(
    struct wl_proxy* proxy, uint32_t opcode, const struct wl_interface* interface, uint32_t version, uint32_t flags, ...
) {
  // A proxy begins with its own interface.
  const struct wl_message* message = &(*(const struct wl_interface**)proxy)->methods[opcode];
  union wl_argument args[20] = {0};
  int count = 0;
  va_list list;
  va_start(list, flags);
  for (const char* type = message->signature; *type != '\0'; ++type) {
    switch (*type) {
    case 'i': args[count++].i = va_arg(list, int32_t); break;
    case 'u': args[count++].u = va_arg(list, uint32_t); break;
    case 'f': args[count++].f = va_arg(list, wl_fixed_t); break;
    case 's': args[count++].s = va_arg(list, const char*); break;
    case 'o':
    case 'n': args[count++].o = va_arg(list, struct wl_object*); break;
    case 'a': args[count++].a = va_arg(list, struct wl_array*); break;
    case 'h': args[count++].h = va_arg(list, int32_t); break;
    default: break; // a version number or a question mark
    }
  }
  va_end(list);
  if (strcmp(wl_proxy_get_class(proxy), "dsk_surface_v1") == 0 && strcmp(message->name, "animate") == 0
      && args[1].u == OPACITY && args[3].f == 0 && counts()) {
    pthread_mutex_lock(&mutex);
    ++fades;
    pthread_cond_broadcast(&fading);
    pthread_mutex_unlock(&mutex);
  }
  return wl_proxy_marshal_array_flags(proxy, opcode, interface, version, flags, args);
}
