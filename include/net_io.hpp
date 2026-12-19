#pragma once

#include <sys/types.h>

#include <cstddef>

namespace aether {
bool send_all(int fd, const void* data, size_t len);

// Blocking sockets only. On a non-blocking socket, EAGAIN means "no data yet"
// and this function will busy-loop. Use ::recv directly instead.
ssize_t recv_some(int fd, void* buf, size_t cap);
bool recv_exact(int fd, void* buf, size_t n);

bool set_nonblocking(int fd);
}  // namespace aether