#include "connection.hpp"

#include <sys/socket.h>
#include <sys/types.h>

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <system_error>
#include <utility>

#include "broker.hpp"
#include "config.hpp"
#include "file_descriptor.hpp"
#include "frame.hpp"
#include "logger.hpp"
#include "message.hpp"
#include "session.hpp"

namespace aether {

Connection::Connection(FileDescriptor fd, uint64_t id)
    : fd_(std::move(fd)), id_(id), last_activity_(std::chrono::steady_clock::now()) {}

bool Connection::want_read() const { return !peer_closed_; }

bool Connection::want_write() const { return out_off < out_.size(); }

void Connection::on_readable(Broker& broker) {
    std::size_t total_read = 0;
    uint8_t buf[config::kRecvBufferSize];

    while (total_read < config::kReadBudget) {
        ssize_t n = ::recv(fd_.get(), buf, sizeof(buf), 0);

        if (n > 0) {
            total_read += static_cast<std::size_t>(n);
            last_activity_ = std::chrono::steady_clock::now();

            decoder_.feed(buf, static_cast<std::size_t>(n));
            while (auto frame = decoder_.next()) {
                auto req = decode_request(*frame);
                std::vector<uint8_t> resp_payload;
                if (!req.has_value()) {
                    resp_payload = encode_response(StatusCode::kBadRequest, {});
                } else {
                    resp_payload = dispatch_request(broker, *req);
                }
                auto wire = encode_frame(resp_payload);
                out_.insert(out_.end(), wire.begin(), wire.end());
            }
            if (decoder_.has_error()) {
                peer_closed_ = true;
                return;
            }

        } else if (n == 0) {
            peer_closed_ = true;
            return;
        } else {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            if (errno == EINTR) {
                continue;
            }
            if (errno == ECONNRESET) {
                Logger::log(Logger::Level::Warn, "Connection reset by peer");
                peer_closed_ = true;
                return;
            }
            Logger::log(Logger::Level::Error,
                        std::string("recv error: ") +
                            std::error_code(errno, std::generic_category()).message());
            peer_closed_ = true;
            return;
        }
    }
}
}  // namespace aether