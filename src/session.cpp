#include "session.hpp"

#include "config.hpp"
#include "message.hpp"

namespace aether {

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