#include "net_io.hpp"

#include <fcntl.h>
#include <sys/socket.h>

#include <cerrno>

#include "stop_flag.hpp"

namespace aether {
bool send_all(int fd, const void* data, size_t len) {
    const char* ptr = static_cast<const char*>(data);
    size_t total_sent = 0;

    while (total_sent < len) {
        ssize_t n = ::send(fd, ptr + total_sent, len - total_sent, MSG_NOSIGNAL);
        if (n > 0) {
            total_sent += static_cast<size_t>(n);
        } else if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        } else {
            return false;
        }
    }
    return true;
}

ssize_t recv_some(int fd, void* buf, size_t cap) {
    while (!aether::g_stop.load()) {
        ssize_t n = ::recv(fd, buf, cap, 0);

        if (n > 0) {
            return n;
        } else if (n == 0) {
            return 0;
        } else {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                if (aether::g_stop.load()) return -1;
                continue;
            }
            if (errno == EINTR) {
                if (aether::g_stop.load()) return -1;
                continue;
            }
            return -1;
        }
    }
    return -1;
}

bool recv_exact(int fd, void* buf, size_t n) {
    char* ptr = static_cast<char*>(buf);
    size_t n_left = n;

    while (n_left > 0 && !aether::g_stop.load()) {
        ssize_t received = ::recv(fd, ptr, n_left, 0);

        if (received > 0) {
            ptr += received;
            n_left -= received;
        } else if (received == 0) {
            return false;
        } else {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                if (aether::g_stop.load()) return false;
                continue;
            }
            if (errno == EINTR) {
                if (aether::g_stop.load()) return false;
                continue;
            }
            return false;
        }
    }
    if (aether::g_stop.load()) return false;
    return n_left == 0;
}

bool set_nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) {
        return false;
    }
    if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        return false;
    }
    return true;
}
}  // namespace aether