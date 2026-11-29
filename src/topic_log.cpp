#include "topic_log.hpp"

#include <cstddef>
#include <cstdint>
#include <mutex>

namespace aether {

uint64_t TopicLog::append(std::vector<uint8_t> message) {
    std::lock_guard<std::mutex> lock(mtx_);

    uint64_t offset = base_offset_ + messages_.size();
    messages_.push_back(std::move(message));
    return offset;
}

ReadResult TopicLog::read(uint64_t from, std::size_t max_msgs, std::size_t max_bytes) const {
    std::lock_guard<std::mutex> lock(mtx_);

    ReadResult result;

    uint64_t start = (from < base_offset_) ? base_offset_ : from;

    uint64_t next = base_offset_ + messages_.size();
    if (start >= next) {
        result.first_offset = next;
        return result;
    }

    result.first_offset = start;

    std::size_t idx = static_cast<std::size_t>(start - base_offset_);
    std::size_t bytes = 0;

    while (idx < messages_.size() && result.messages.size() < max_msgs) {
        const auto& msg = messages_[idx];
        std::size_t msg_size = msg.size();

        if (!result.messages.empty() && bytes + msg_size > max_bytes) {
            break;
        }

        result.messages.push_back(msg);
        bytes += msg_size;
        ++idx;
    }

    return result;
}

uint64_t TopicLog::next_offset() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return base_offset_ + messages_.size();
}

uint64_t TopicLog::base_offset() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return base_offset_;
}
}  // namespace aether