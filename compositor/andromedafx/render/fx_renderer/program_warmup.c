#include "render/fx_renderer/program_warmup.h"

#include "render/egl.h"

#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wlr/util/log.h>

#define MAX_THREADS 4

struct program_warmup {
  struct wlr_egl* egl;
  struct program_job* jobs;
  size_t count;
  atomic_size_t next;
  size_t threads;
  pthread_t thread[MAX_THREADS];
};

static void* link_jobs(void* data) {
  struct program_warmup* warmup = data;
  const EGLContext context = wlr_egl_create_shared_context(warmup->egl);
  if (context == EGL_NO_CONTEXT) {
    return NULL;
  }
  const EGLDisplay display = warmup->egl->display;
  if (eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context)) {
    for (size_t i; (i = atomic_fetch_add(&warmup->next, 1)) < warmup->count;) {
      warmup->jobs[i].ensure(warmup->jobs[i].shader);
    }
    eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  }
  eglDestroyContext(display, context);
  eglReleaseThread();
  return NULL;
}

struct program_warmup* program_warmup_start(struct wlr_egl* egl, const struct program_job* jobs, size_t count) {
  struct program_warmup* warmup = calloc(1, sizeof(*warmup));
  if (warmup == NULL) {
    return NULL;
  }
  warmup->egl = egl;
  warmup->count = count;
  warmup->jobs = malloc(count * sizeof(*jobs));
  pthread_attr_t attr;
  if (warmup->jobs == NULL || pthread_attr_init(&attr) != 0) {
    free(warmup->jobs);
    free(warmup);
    return NULL;
  }
  memcpy(warmup->jobs, jobs, count * sizeof(*jobs));

  // The main thread may be real-time; a compile must not hold a core from it or from the clients.
  const struct sched_param normal = {0};
  pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
  pthread_attr_setschedpolicy(&attr, SCHED_OTHER);
  pthread_attr_setschedparam(&attr, &normal);
  const long spare = sysconf(_SC_NPROCESSORS_ONLN) - 1;
  const size_t wanted = spare < 1 ? 1 : spare > MAX_THREADS ? MAX_THREADS : (size_t)spare;
  while (warmup->threads < wanted
      && pthread_create(&warmup->thread[warmup->threads], &attr, link_jobs, warmup) == 0) {
    ++warmup->threads;
  }
  pthread_attr_destroy(&attr);
  if (warmup->threads == 0) {
    wlr_log(WLR_ERROR, "Could not start a thread to link the programs");
    program_warmup_destroy(warmup);
    return NULL;
  }
  return warmup;
}

void program_warmup_destroy(struct program_warmup* warmup) {
  if (warmup == NULL) {
    return;
  }
  atomic_store(&warmup->next, warmup->count);
  for (size_t i = 0; i < warmup->threads; ++i) {
    pthread_join(warmup->thread[i], NULL);
  }
  free(warmup->jobs);
  free(warmup);
}
