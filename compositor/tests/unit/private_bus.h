#pragma once

#include <cstdio>
#include <cstdlib>
#include <signal.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>

// A dbus-daemon of the test's own, which it can stop and start again. A test without dbus-daemon is skipped (77).
struct PrivateBus {
  std::string address;
  pid_t pid = -1;

  void start() {
    int fds[2];
    if (pipe(fds) != 0) {
      std::perror("pipe");
      std::exit(2);
    }
    pid = fork();
    if (pid == 0) {
      close(fds[0]);
      const std::string printFd = "--print-address=" + std::to_string(fds[1]);
      const std::string addr = "--address=" + address;
      execlp(
          "dbus-daemon", "dbus-daemon", "--session", "--nofork", "--nopidfile", addr.c_str(), printFd.c_str(),
          static_cast<char*>(nullptr)
      );
      _exit(127);
    }
    close(fds[1]);
    char buffer[512];
    const ssize_t n = read(fds[0], buffer, sizeof buffer);
    close(fds[0]);
    if (n <= 0) {
      std::fprintf(stderr, "dbus-daemon did not start\n");
      std::exit(77);
    }
  }

  void stop() {
    if (pid > 0) {
      kill(pid, SIGTERM);
      waitpid(pid, nullptr, 0);
      pid = -1;
    }
  }
};
