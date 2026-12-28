#ifndef _FX_PROGRAM_WARMUP_H
#define _FX_PROGRAM_WARMUP_H

#include <stdbool.h>
#include <stddef.h>

struct wlr_egl;
struct wl_event_loop;

// Links programs on a few threads, each with its own context in the renderer's share group, so the first start after an
// update draws while they compile. The jobs run in order; one that a draw needs first is taken by the draw
// (program_claim).
struct program_warmup;

typedef void (*program_warmup_wake_fn)(void* data);

struct program_job {
  // An ensure_*_program function.
  bool (*ensure)(void* shader);
  void* shader;
};

// Copies `jobs`. NULL when no thread could start: the programs then link on their first draw.
struct program_warmup* program_warmup_start(
    struct wlr_egl* egl, struct wl_event_loop* loop, program_warmup_wake_fn on_wake, void* wake_data,
    const struct program_job* jobs, size_t count
);

// Moves the wakeup source to `loop` (or detaches it when NULL).
void program_warmup_set_loop(struct program_warmup* warmup, struct wl_event_loop* loop);

// Copies `jobs` ahead of the jobs not started and starts threads again for them. One thread calls this and destroy.
void program_warmup_add(struct program_warmup* warmup, const struct program_job* jobs, size_t count);

// Queues `job` if no pending job targets the same shader; false when no link thread can run it.
bool program_warmup_add_unique(struct program_warmup* warmup, const struct program_job* job);

// Controls whether completing jobs notify `on_wake`.
void program_warmup_set_watch(struct program_warmup* warmup, bool watch);

// Wakes `on_wake` on the event loop when a waited program settled before watching began.
void program_warmup_wake(struct program_warmup* warmup);

// Drops the jobs not started and waits for the running ones. Accepts NULL.
void program_warmup_destroy(struct program_warmup* warmup);

#endif
