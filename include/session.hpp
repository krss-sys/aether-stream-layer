#pragma once
#include <cstdint>

#include "broker.hpp"
#include "message.hpp"

namespace aether {
std::vector<uint8_t> dispatch_request(Broker& broker, const Request& req);

}  // namespace aether