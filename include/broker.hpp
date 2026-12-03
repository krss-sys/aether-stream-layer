#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "config.hpp"
#include "message.hpp"
#include "offset_tracker.hpp"
#include "thread_safe_queue.hpp"
#include "topic_log.hpp"

namespace aether {
struct FetchResult {
    uint64_t first_offset = 0;
    std::vector<std::vector<uint8_t>> messages;
};

class Broker {
   public:
    Broker() = default;
    ~Broker();

    Broker(const Broker&) = delete;
    Broker& operator=(const Broker&) = delete;

    void start();
    void stop();

    StatusCode produce(const std::string& topic, const std::vector<uint8_t>& payload);
    FetchResult fetch(const std::string& topic, const std::string& group, size_t max_msgs);
    StatusCode commit(const std::string& topic, const std::string& group, uint64_t offset);

   private:
    struct IngestItem {
        std::string topic;
        std::vector<uint8_t> payload;
    };

    TopicLog* log_for(const std::string& topic);
    void worker_loop();

    mutable std::mutex topics_mtx_;
    std::unordered_map<std::string, std::unique_ptr<TopicLog>> topics_;

    ThreadSafeQueue<IngestItem> ingest_{config::kIngestCapacity};
    OffsetTracker offsets_;

    std::jthread worker_;
    std::atomic<bool> running_{false};
};
}  // namespace aether