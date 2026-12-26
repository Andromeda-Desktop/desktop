// LD_PRELOAD into the Player: PipeWire's pw_thread_loop_stop() never returns, as it does once in some hundred times when
// the connection failed and the loop's thread is still starting (PipeWire 1.6.2).
#include <stdio.h>
#include <unistd.h>

void pw_thread_loop_stop(void *loop) {
  (void)loop;
  fprintf(stderr, "pipewire-shim: a stop that never returns\n");
  for (;;) {
    pause();
  }
}
