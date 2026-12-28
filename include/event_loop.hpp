#pragma once

#include <sys/epoll.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <unordered_map>

#include "broker.hpp"
#include "config.hpp"
#include "connection.hpp"
#include "epoll.hpp"
#include "file_descriptor.hpp"

namespace aether {

class EventLoop {
   public:
    EventLoop(FileDescriptor listen_fd, Broker& broker, config::ServerOptions opts);
    void run();

   private:
    void accept_ready();
    void dispatch_event(const epoll_event& ev);
    void update_mask(Connection& conn);
    void sweep_idle();

    FileDescriptor listen_fd_;
    Broker& broker_;
    Epoll epoll_;
    std::unordered_map<uint64_t, std::unique_ptr<Connection>> conns_;
    uint64_t next_id_ = 1;
    FileDescriptor reserve_fd_;
    config::ServerOptions opts_;
    std::chrono::steady_clock::time_point last_sweep_;
};
}  // namespace aether