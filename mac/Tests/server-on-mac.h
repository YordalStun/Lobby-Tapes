#pragma once
// Only for building the crew's server on a Mac, to test the app against. The server itself is for Windows and Linux.
#include <fcntl.h>
#include <unistd.h>
static inline int pipe2(int* p, int flags) {
  if (pipe(p) != 0) return -1;
  if (flags & O_CLOEXEC) { fcntl(p[0], F_SETFD, FD_CLOEXEC); fcntl(p[1], F_SETFD, FD_CLOEXEC); }
  return 0;
}
