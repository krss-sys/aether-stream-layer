#pragma once

#include <cstdint>

#include "broker.hpp"
#include "file_descriptor.hpp"

namespace aether {

class TcpServer {
public:
    explicit TcpServer(uint16_t port);

    void listen_start();
    void run();
    void setup_signals();

private:
    uint16_t port_;
    FileDescriptor listen_fd_;
    Broker broker_;
};

}  // namespace aether