#pragma once

#include "broker.hpp"
#include "config.hpp"
#include "file_descriptor.hpp"

namespace aether {

class TcpServer {
   public:
    explicit TcpServer(config::ServerOptions opts);

    void listen_start();
    void run();
    void setup_signals();

   private:
    config::ServerOptions opts_;
    FileDescriptor listen_fd_;
    Broker broker_;
};

}  // namespace aether