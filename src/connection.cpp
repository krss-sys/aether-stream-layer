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
#include <vector>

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

bool Connection::want_read() const {
    return !peer_closed_ && pending_out() < config::kOutHighWater;
}

bool Connection::want_write() const { return out_off_ < out_.size(); }

void Connection::process_frames(Broker& broker) {
    while (pending_out() < config::kOutHighWater) {
        auto frame = decoder_.next();
        if (!frame.has_value()) {
            break;
        }
        auto req = decode_request(*frame);
        std::vector<uint8_t> resp_payload;
        if (!req.has_value()) {
            resp_payload = encode_response(StatusCode::kBadRequest, {});
        } else {
            resp_payload = dispatch_request(broker, *req);
        }
        auto wire = encode_frame(resp_payload);
        out_.insert(out_.end(), wire.begin(), wire.end());

        if (pending_out() > config::kOutHardCap) {
            peer_closed_ = true;
            return;
        }
    }
}

void Connection::flush(Broker& broker) {
    while (out_off_ < out_.size()) {
        ssize_t n = ::send(fd_.get(), out_.data() + out_off_, out_.size() - out_off_, MSG_NOSIGNAL);
        if (n > 0) {
            out_off_ += static_cast<std::size_t>(n);
            last_activity_ = std::chrono::steady_clock::now();
        } else if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            if (errno == EINTR) {
                continue;
            }
            Logger::log(Logger::Level::Error,
                        std::string("send error: ") +
                            std::error_code(errno, std::generic_category()).message());
            peer_closed_ = true;
            return;
        } else {
            break;
        }
    }

    if (out_off_ >= out_.size()) {
        out_.clear();
        out_off_ = 0;
    }

    if (!peer_closed_ && pending_out() < config::kOutLowWater) {
        process_frames(broker);
    }
}

void Connection::on_readable(Broker& broker) {
    std::size_t total_read = 0;
    uint8_t buf[config::kRecvBufferSize];

    while (total_read < config::kReadBudget) {
        if (pending_out() >= config::kOutHighWater) {
            break;
        }

        ssize_t n = ::recv(fd_.get(), buf, sizeof(buf), 0);

        if (n > 0) {
            total_read += static_cast<std::size_t>(n);
            last_activity_ = std::chrono::steady_clock::now();

            decoder_.feed(buf, static_cast<std::size_t>(n));
            process_frames(broker);

            if (peer_closed_) {
                return;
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