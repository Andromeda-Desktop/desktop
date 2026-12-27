#pragma once

#ifdef __linux__
#include <fcntl.h>
#include <linux/capability.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

// Which process the kernel ends when memory runs out: the largest, moved up by its oom_score_adj. The compositor, the
// shell and the lock screen run at 100 (OOMScoreAdjust= in their units), the lowest a user's manager may give, and apps
// at systemd's 200 for a user's units: else a large compositor goes before a small app, and every window with it.
// What the compositor starts itself takes the apps' score here.
namespace andromeda::oom_score {

  // Below what browsers give their own pages (300), so a page still goes before the browser.
  inline constexpr int kApp = 200;
  inline constexpr const char* kAppText = "200";

  // In a forked child, before exec: this process and what it starts are apps. Async-signal-safe. A score that is higher
  // already stays; the kernel refuses to lower one without privileges.
  inline void becomeApp() {
#ifdef __linux__
    // The packaged compositor holds cap_sys_nice from its file, so root owns its /proc files, and those of its forks.
    // The program to come gets no capability by exec, so none is lost here, and without one the files may be the user's
    // again for the moment of the write.
    const int dumpable = prctl(PR_GET_DUMPABLE);
    if (dumpable != 1) {
      __user_cap_header_struct header{.version = _LINUX_CAPABILITY_VERSION_3, .pid = 0};
      const __user_cap_data_struct none[_LINUX_CAPABILITY_U32S_3] = {};
      if (syscall(SYS_capset, &header, none) != 0 || prctl(PR_SET_DUMPABLE, 1) != 0) {
        return;
      }
    }
    const int fd = open("/proc/self/oom_score_adj", O_RDWR | O_CLOEXEC);
    if (dumpable != 1) {
      prctl(PR_SET_DUMPABLE, 0);
    }
    if (fd < 0) {
      return;
    }
    char text[8] = {};
    const ssize_t size = read(fd, text, sizeof(text) - 1);
    int now = 0;
    for (ssize_t i = 0; i < size && text[i] >= '0' && text[i] <= '9'; ++i) {
      now = now * 10 + (text[i] - '0');
    }
    if (now < kApp) {
      const ssize_t written = pwrite(fd, kAppText, 3, 0);
      (void)written; // the app starts either way
    }
    close(fd);
#endif
  }

} // namespace andromeda::oom_score
