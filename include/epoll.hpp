#pragma once

#include <sys/epoll.h>

#include <cstdint>
#include <vector>

#include "file_descriptor.hpp"

namespace aether {
class Epoll {
   public:
    Epoll();

    bool add(int fd, uint32_t events, uint64_t id);
    bool mod(int fd, uint32_t events, uint64_t id);
    bool del(int fd);
    int wait(std::vector<epoll_event>& out, int timeout_ms);

   private:
    FileDescriptor epfd_;
};
}  // namespace aether