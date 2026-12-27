#include "render/fx_renderer/program_warmup.h"

#include "render/egl.h"

#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wlr/util/log.h>

#define MAX_THREADS 4

struct link_thread {
  struct program_warmup* warmup;
  pthread_t id;
  bool joinable;
  // Guarded by the warm-up's lock; false once the thread takes no more jobs.
  bool running;
};

struct program_warmup {
  struct wlr_egl* egl;
  // Guards jobs, count, next and each thread's running.
  pthread_mutex_t lock;
  struct program_job* jobs;
  size_t count;
  size_t next;
  size_t wanted;
  struct link_thread thread[MAX_THREADS];
};

static bool take_job(struct link_thread* thread, struct program_job* job) {
  struct program_warmup* warmup = thread->warmup;
  pthread_mutex_lock(&warmup->lock);
  const bool taken = warmup->next < warmup->count;
  if (taken) {
    *job = warmup->jobs[warmup->next++];
  } else {
    thread->running = false;
  }
  pthread_mutex_unlock(&warmup->lock);
  return taken;
}

static void* link_jobs(void* data) {
  struct link_thread* thread = data;
  struct program_warmup* warmup = thread->warmup;
  const EGLDisplay display = warmup->egl->display;
  const EGLContext context = wlr_egl_create_shared_context(warmup->egl);
  if (context != EGL_NO_CONTEXT && eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context)) {
    struct program_job job;
    while (take_job(thread, &job)) {
      job.ensure(job.shader);
    }
    eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  } else {
    pthread_mutex_lock(&warmup->lock);
    thread->running = false;
    pthread_mutex_unlock(&warmup->lock);
  }
  if (context != EGL_NO_CONTEXT) {
    eglDestroyContext(display, context);
  }
  eglReleaseThread();
  return NULL;
}

// Called with the lock held. A thread that is no longer running does not take it again, so joining it here is safe.
static void start_threads(struct program_warmup* warmup) {
  pthread_attr_t attr;
  if (pthread_attr_init(&attr) != 0) {
    return;
  }
  // The main thread may be real-time; a compile must not hold a core from it or from the clients.
  const struct sched_param normal = {0};
  pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
  pthread_attr_setschedpolicy(&attr, SCHED_OTHER);
  pthread_attr_setschedparam(&attr, &normal);
  size_t pending = warmup->count - warmup->next;
  for (size_t i = 0; i < warmup->wanted && pending > 0; ++i, --pending) {
    struct link_thread* thread = &warmup->thread[i];
    if (thread->running) {
      continue;
    }
    if (thread->joinable) {
      pthread_join(thread->id, NULL);
      thread->joinable = false;
    }
    thread->running = true;
    if (pthread_create(&thread->id, &attr, link_jobs, thread) != 0) {
      thread->running = false;
      break;
    }
    thread->joinable = true;
  }
  pthread_attr_destroy(&attr);
}

static bool append_jobs(struct program_warmup* warmup, const struct program_job* jobs, size_t count) {
  struct program_job* grown = realloc(warmup->jobs, (warmup->count + count) * sizeof(*jobs));
  if (grown == NULL) {
    return false;
  }
  memcpy(grown + warmup->count, jobs, count * sizeof(*jobs));
  warmup->jobs = grown;
  warmup->count += count;
  return true;
}

struct program_warmup* program_warmup_start(struct wlr_egl* egl, const struct program_job* jobs, size_t count) {
  struct program_warmup* warmup = calloc(1, sizeof(*warmup));
  if (warmup == NULL) {
    return NULL;
  }
  if (pthread_mutex_init(&warmup->lock, NULL) != 0) {
    free(warmup);
    return NULL;
  }
  warmup->egl = egl;
  const long spare = sysconf(_SC_NPROCESSORS_ONLN) - 1;
  warmup->wanted = spare < 1 ? 1 : spare > MAX_THREADS ? MAX_THREADS : (size_t)spare;
  for (size_t i = 0; i < MAX_THREADS; ++i) {
    warmup->thread[i].warmup = warmup;
  }
  if (!append_jobs(warmup, jobs, count)) {
    program_warmup_destroy(warmup);
    return NULL;
  }
  pthread_mutex_lock(&warmup->lock);
  start_threads(warmup);
  pthread_mutex_unlock(&warmup->lock);
  if (!warmup->thread[0].joinable) {
    wlr_log(WLR_ERROR, "Could not start a thread to link the programs");
    program_warmup_destroy(warmup);
    return NULL;
  }
  return warmup;
}

void program_warmup_add(struct program_warmup* warmup, const struct program_job* jobs, size_t count) {
  pthread_mutex_lock(&warmup->lock);
  const size_t pending = warmup->count - warmup->next;
  if (append_jobs(warmup, jobs, count)) {
    // These are for glass about to be drawn, so they go before the jobs still waiting.
    struct program_job* first = warmup->jobs + warmup->next;
    memmove(first + count, first, pending * sizeof(*jobs));
    memcpy(first, jobs, count * sizeof(*jobs));
    start_threads(warmup);
  } else {
    wlr_log(WLR_ERROR, "Could not queue programs to link; they link on first draw");
  }
  pthread_mutex_unlock(&warmup->lock);
}

void program_warmup_destroy(struct program_warmup* warmup) {
  if (warmup == NULL) {
    return;
  }
  pthread_mutex_lock(&warmup->lock);
  warmup->next = warmup->count;
  pthread_mutex_unlock(&warmup->lock);
  for (size_t i = 0; i < MAX_THREADS; ++i) {
    if (warmup->thread[i].joinable) {
      pthread_join(warmup->thread[i].id, NULL);
    }
  }
  pthread_mutex_destroy(&warmup->lock);
  free(warmup->jobs);
  free(warmup);
}
