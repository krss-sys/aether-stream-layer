#include "client.hpp"

#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <optional>

#include "config.hpp"
#include "file_descriptor.hpp"
#include "message.hpp"
#include "net_io.hpp"

namespace aether {

AetherClient::~AetherClient() { disconnect(); }

AetherClient::AetherClient(AetherClient&& other) noexcept : m_sockfd(std::move(other.m_sockfd)) {}

AetherClient& AetherClient::operator=(AetherClient&& other) noexcept {
    if (this != &other) {
        disconnect();
        m_sockfd = std::move(other.m_sockfd);
    }
    return *this;
}

bool AetherClient::connect(const std::string& host, uint16_t port) {
    if (m_sockfd.valid()) {
        disconnect();
    }

    m_sockfd = FileDescriptor(::socket(AF_INET, SOCK_STREAM, 0));
    if (!m_sockfd.valid()) return false;

    sockaddr_in server_addr{};
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(port);

    if (inet_pton(AF_INET, host.c_str(), &server_addr.sin_addr) <= 0) {
        disconnect();
        return false;
    }

    if (::connect(m_sockfd.get(), reinterpret_cast<sockaddr*>(&server_addr), sizeof(server_addr)) <
        0) {
        disconnect();
        return false;
    }

    int nodelay = 1;
    if (::setsockopt(m_sockfd.get(), IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay)) < 0) {
        disconnect();
        return false;
    }

    return true;
}

void AetherClient::disconnect() { m_sockfd.reset(); }

bool AetherClient::send_frame(std::span<const uint8_t> frame_data) {
    if (!m_sockfd.valid()) return false;

    uint32_t payload_len = static_cast<uint32_t>(frame_data.size());
    if (payload_len > aether::config::kMaxFrameSize) {
        return false;
    }

    uint32_t net_len = htonl(payload_len);
    if (!send_all(m_sockfd.get(), &net_len, sizeof(net_len))) {
        return false;
    }

    if (payload_len > 0) {
        if (!send_all(m_sockfd.get(), frame_data.data(), payload_len)) {
            return false;
        }
    }

    return true;
}

std::optional<std::vector<uint8_t>> AetherClient::recv_frame() {
    if (!m_sockfd.valid()) return std::nullopt;

    uint32_t net_len = 0;
    if (!recv_exact(m_sockfd.get(), &net_len, sizeof(net_len))) {
        return std::nullopt;
    }

    uint32_t len = ntohl(net_len);
    if (len > aether::config::kMaxFrameSize) {
        disconnect();
        return std::nullopt;
    }

    std::vector<uint8_t> payload(len);
    if (!recv_exact(m_sockfd.get(), payload.data(), len)) {
        return std::nullopt;
    }

    return payload;
}

std::optional<Response> AetherClient::call(const Request& req) {
    auto request_bytes = encode_request(req);
    if (!send_frame(request_bytes)) return std::nullopt;

    auto response_bytes = recv_frame();
    if (!response_bytes.has_value()) return std::nullopt;

    return decode_response(*response_bytes);
}

}  // namespace aether