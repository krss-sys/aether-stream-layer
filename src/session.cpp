#include "session.hpp"

#include <cerrno>
#include <cstring>
#include <system_error>

#include "config.hpp"
#include "connection_guard.hpp"
#include "frame.hpp"
#include "logger.hpp"
#include "message.hpp"
#include "net_io.hpp"
#include "stop_flag.hpp"

namespace aether {
void handle_session(const std::shared_ptr<FileDescriptor>& client_fd, Broker& broker) {
    ConnectionGuard guard;
    FrameDecoder decoder;
    uint8_t buffer[config::kRecvBufferSize];

    while (true) {
        ssize_t bytes_received = recv_some(client_fd->get(), buffer, sizeof(buffer));

        if (bytes_received > 0) {
            decoder.feed(buffer, static_cast<size_t>(bytes_received));

            while (auto frame = decoder.next()) {
                auto req = decode_request(*frame);
                std::vector<uint8_t> response_body;

                if (!req.has_value()) {
                    response_body = encode_response(StatusCode::kBadRequest, {});
                } else {
                    response_body = dispatch_request(broker, *req);
                }

                auto wire_bytes = encode_frame(response_body);
                if (!send_all(client_fd->get(), wire_bytes.data(), wire_bytes.size())) {
                    Logger::log(Logger::Level::Error, "Send error, closing connection");
                    return;
                }
            }

            if (decoder.has_error()) {
                Logger::log(Logger::Level::Warn, "Frame exceeds size limit. Closing connection");
                return;
            }
        } else if (bytes_received == 0) {
            break;
        } else {
            if (!g_stop.load()) {
                Logger::log(Logger::Level::Error,
                            "Recv error: " + std::system_category().message(errno));
            }
            break;
        }
    }
}

std::vector<uint8_t> dispatch_request(Broker& broker, const Request& req) {
    switch (req.cmd) {
        case Command::kPing: {
            return encode_response(StatusCode::kOk, {});
        }
        case Command::kProduce: {
            StatusCode s = broker.produce(req.topic, req.body);
            return encode_response(s, {});
        }
        case Command::kFetch: {
            BodyReader reader(req.body);
            uint16_t group_len = 0;
            if (!reader.read_u16(group_len)) {
                return encode_response(StatusCode::kBadRequest, {});
            }
            std::span<const uint8_t> group_bytes;
            if (!reader.read_bytes(group_len, group_bytes)) {
                return encode_response(StatusCode::kBadRequest, {});
            }
            std::string group(reinterpret_cast<const char*>(group_bytes.data()),
                              group_bytes.size());
            uint32_t max_msgs = 0;
            if (!reader.read_u32(max_msgs)) {
                return encode_response(StatusCode::kBadRequest, {});
            }
            if (max_msgs == 0) {
                return encode_response(StatusCode::kBadRequest, {});
            }
            if (max_msgs > config::kMaxFetchMessages) {
                max_msgs = config::kMaxFetchMessages;
            }

            FetchResult r = broker.fetch(req.topic, group, max_msgs);

            std::vector<uint8_t> body;
            append_u64_be(body, r.first_offset);
            append_u32_be(body, static_cast<uint32_t>(r.messages.size()));
            for (const auto& msg : r.messages) {
                append_u32_be(body, static_cast<uint32_t>(msg.size()));
                append_bytes(body, msg);
            }
            return encode_response(StatusCode::kOk, body);
        }
        case Command::kCommit: {
            BodyReader reader(req.body);
            uint16_t group_len = 0;
            if (!reader.read_u16(group_len)) {
                return encode_response(StatusCode::kBadRequest, {});
            }
            std::span<const uint8_t> group_bytes;
            if (!reader.read_bytes(group_len, group_bytes)) {
                return encode_response(StatusCode::kBadRequest, {});
            }
            std::string group(reinterpret_cast<const char*>(group_bytes.data()),
                              group_bytes.size());
            uint64_t offset = 0;
            if (!reader.read_u64(offset)) {
                return encode_response(StatusCode::kBadRequest, {});
            }
            StatusCode s = broker.commit(req.topic, group, offset);
            return encode_response(s, {});
        }
        default:
            return encode_response(StatusCode::kBadRequest, {});
    }
}
}  // namespace aether