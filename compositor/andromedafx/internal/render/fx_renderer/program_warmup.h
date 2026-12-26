#ifndef _FX_PROGRAM_WARMUP_H
#define _FX_PROGRAM_WARMUP_H

#include <stdbool.h>
#include <stddef.h>

struct wlr_egl;

// Links programs on a few threads, each with its own context in the renderer's share group, so the first start after an
// update draws while they compile. The jobs run in order; one that a draw needs first is taken by the draw
// (program_claim).
struct program_warmup;

struct program_job {
  // An ensure_*_program function.
  bool (*ensure)(void* shader);
  void* shader;
};

// Copies `jobs`. NULL when no thread could start: the programs then link on their first draw.
struct program_warmup* program_warmup_start(struct wlr_egl* egl, const struct program_job* jobs, size_t count);

// Copies `jobs` ahead of the jobs not started and starts threads again for them. One thread calls this and destroy.
void program_warmup_add(struct program_warmup* warmup, const struct program_job* jobs, size_t count);

// Drops the jobs not started and waits for the running ones. Accepts NULL.
void program_warmup_destroy(struct program_warmup* warmup);

#endif
