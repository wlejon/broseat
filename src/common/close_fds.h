// Closing every inherited descriptor above stderr in a forked child, before
// exec, so seat, DRM and D-Bus descriptors never reach the program it runs.
// One place for every fork in broseat (autostart and the systemctl helpers).
#pragma once

#include <sys/syscall.h>
#include <unistd.h>

namespace broseat::detail {

// The loop bound used where close_range is missing. Call before fork():
// sysconf is not on the async-signal-safe list a child may call.
inline int inherited_fd_limit() {
    const long max_fd = sysconf(_SC_OPEN_MAX);
    return (max_fd > 3 && max_fd <= 65536) ? static_cast<int>(max_fd) : 65536;
}

// In the child, after fork() and the stdio dup2s: async-signal-safe.
inline void close_inherited_fds(int fd_limit) {
#ifdef SYS_close_range
    if (syscall(SYS_close_range, 3u, ~0u, 0u) == 0) return;
#endif
    for (int fd = 3; fd < fd_limit; ++fd) close(fd);
}

}  // namespace broseat::detail
