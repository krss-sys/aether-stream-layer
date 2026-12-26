#pragma once

#include <sys/epoll.h>

#include <cstdint>
#include <memory>
#include <unordered_map>

#include "broker.hpp"
#include "connection.hpp"
#include "epoll.hpp"
#include "file_descriptor.hpp"

namespace aether {

class EventLoop {
   public:
    EventLoop(FileDescriptor listen_fd, Broker& broker);
    void run();

   private:
    void accept_ready();
    void dispatch_event(const epoll_event& ev);
    void update_mask(Connection& conn);

    FileDescriptor listen_fd_;
    Broker& broker_;
    Epoll epoll_;
    std::unordered_map<uint64_t, std::unique_ptr<Connection>> conns_;
    uint64_t next_id_ = 1;
    FileDescriptor reserve_fd_;
};
}  // namespace aether