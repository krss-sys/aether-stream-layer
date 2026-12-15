#include "epoll.hpp"

#include <sys/epoll.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>

namespace aether {
Epoll::Epoll() : epfd_(epoll_create1(EPOLL_CLOEXEC)) {}

bool Epoll::add(int fd, uint32_t events, uint64_t id) {
    epoll_event ev{};
    ev.events = events;
    ev.data.u64 = id;
    return epoll_ctl(epfd_.get(), EPOLL_CTL_ADD, fd, &ev) == 0;
}

bool Epoll::mod(int fd, uint32_t events, uint64_t id) {
    epoll_event ev{};
    ev.events = events;
    ev.data.u64 = id;
    return epoll_ctl(epfd_.get(), EPOLL_CTL_MOD, fd, &ev) == 0;
}

bool Epoll::del(int fd) { return epoll_ctl(epfd_.get(), EPOLL_CTL_DEL, fd, nullptr) == 0; }

int Epoll::wait(std::vector<epoll_event>& out, int timeout_ms) {
    out.resize(64);
    int n = epoll_wait(epfd_.get(), out.data(), static_cast<int>(out.size()), timeout_ms);
    if (n < 0) {
        if (errno == EINTR) {
            return 0;
        }
        return -1;
    }
    out.resize(static_cast<size_t>(n));
    return n;
}
}  // namespace aether