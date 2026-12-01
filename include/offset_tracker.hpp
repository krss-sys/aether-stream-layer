#pragma once
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>

#include "config.hpp"

namespace aether {

enum class CommitResult : uint8_t {
    kOk,
    kRejectedBackward,
    kRejectedLimit,
};

class OffsetTracker {
   public:
    uint64_t get(const std::string& topic, const std::string& group) const;
    CommitResult commit(const std::string& topic, const std::string& group, uint64_t offset);

   private:
    static std::string make_key(const std::string& topic, const std::string& group) {
        return topic + "/" + group;
    }

    mutable std::mutex mtx_;
    std::unordered_map<std::string, uint64_t> offsets_;
};

inline uint64_t OffsetTracker::get(const std::string& topic, const std::string& group) const {
    std::lock_guard<std::mutex> lock(mtx_);
    std::string key = make_key(topic, group);
    auto it = offsets_.find(key);
    if (it == offsets_.end()) return 0;
    return it->second;
}

inline CommitResult OffsetTracker::commit(const std::string& topic, const std::string& group,
                                          uint64_t offset) {
    std::lock_guard<std::mutex> lock(mtx_);

    std::string key = make_key(topic, group);
    auto it = offsets_.find(key);

    if (it == offsets_.end()) {
        if (offsets_.size() >= config::kMaxGroups) return CommitResult::kRejectedLimit;
        offsets_.emplace(std::move(key), offset);
        return CommitResult::kOk;
    }

    if (offset < it->second) return CommitResult::kRejectedBackward;

    it->second = offset;
    return CommitResult::kOk;
}
}  // namespace aether