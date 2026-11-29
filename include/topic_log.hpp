#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <vector>

namespace aether {

struct ReadResult {
    uint64_t first_offset = 0;
    std::vector<std::vector<uint8_t>> messages;
};

class TopicLog {
   public:
    TopicLog() = default;

    uint64_t append(std::vector<uint8_t> message);

    ReadResult read(uint64_t from, size_t max_msgs, size_t max_bytes) const;

    uint64_t next_offset() const;
    uint64_t base_offset() const;

   private:
    mutable std::mutex mtx_;
    std::deque<std::vector<uint8_t>> messages_;
    uint64_t base_offset_ = 0;
};
}  // namespace aether