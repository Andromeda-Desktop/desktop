#pragma once

#include "protocols/heap.h"

// The entry of an app library (libandromeda-<app>.so): its one-line executable and andromeda-appd's forked child call it.
extern "C" [[gnu::visibility("default")]] int desk_app_main(int argc, char* argv[]);

// The executable's main(). andromeda-appd makes the same heap call before it preloads, for its children.
inline int runAppExecutable(int argc, char* argv[]) {
  heap::unmapLargeBlocks();
  return desk_app_main(argc, argv);
}
