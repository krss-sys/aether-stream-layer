#pragma once
#include <cstdint>
#include <memory>

#include "broker.hpp"
#include "file_descriptor.hpp"
#include "message.hpp"

namespace aether {
std::vector<uint8_t> dispatch_request(Broker& broker, const Request& req);
void handle_session(const std::shared_ptr<FileDescriptor>& client_fd, Broker& broker);
}  // namespace aether