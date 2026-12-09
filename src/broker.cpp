#include "broker.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "config.hpp"
#include "message.hpp"
#include "offset_tracker.hpp"
#include "topic_log.hpp"

namespace aether {
StatusCode Broker::produce(const std::string& topic, const std::vector<uint8_t>& payload) {
    if (payload.size() > config::kMaxMessageSize) {
        return StatusCode::kBadRequest;
    }

    {
        std::lock_guard<std::mutex> lock(topics_mtx_);

        auto it = topics_.find(topic);
        if (it == topics_.end()) {
            if (topics_.size() >= config::kMaxTopics) {
                return StatusCode::kBadRequest;
            }
            topics_.emplace(topic, std::make_unique<TopicLog>());
        }
    }

    IngestItem item{topic, payload};
    if (!ingest_.try_push(item)) {
        return StatusCode::kBusy;
    }
    return StatusCode::kOk;
}

FetchResult Broker::fetch(const std::string& topic, const std::string& group, size_t max_msgs) {
    TopicLog* log = log_for(topic);
    if (log == nullptr) {
        return FetchResult{};
    }

    if (max_msgs > config::kMaxFetchMessages) {
        max_msgs = config::kMaxFetchMessages;
    }

    uint64_t from = offsets_.get(topic, group);
    std::size_t overhead = 13 + 4 * max_msgs;
    std::size_t max_bytes = (overhead < config::kMaxFrameSize) ? config::kMaxFrameSize - overhead
                                                               : config::kMaxFrameSize / 2;
    ReadResult r = log->read(from, max_msgs, max_bytes);

    FetchResult result;
    result.first_offset = r.first_offset;
    result.messages = std::move(r.messages);
    return result;
}

StatusCode Broker::commit(const std::string& topic, const std::string& group, uint64_t offset) {
    TopicLog* log = log_for(topic);
    if (log == nullptr) {
        return StatusCode::kBadRequest;
    }

    if (offset > log->next_offset()) {
        return StatusCode::kBadRequest;
    }

    CommitResult r = offsets_.commit(topic, group, offset);
    if (r == CommitResult::kOk) {
        return StatusCode::kOk;
    }
    return StatusCode::kBadRequest;
}

TopicLog* Broker::log_for(const std::string& topic) {
    std::lock_guard<std::mutex> lock(topics_mtx_);
    auto it = topics_.find(topic);
    if (it == topics_.end()) {
        return nullptr;
    }
    return it->second.get();
}

void Broker::worker_loop() {
    while (auto item = ingest_.pop()) {
        TopicLog* log = log_for(item->topic);
        if (log != nullptr) {
            log->append(std::move(item->payload));
        }
    }
}

void Broker::start() {
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true)) {
        return;
    }
    worker_ = std::jthread([this]() { worker_loop(); });
}

void Broker::stop() {
    bool expected = true;
    if (!running_.compare_exchange_strong(expected, false)) {
        return;
    }
    ingest_.close();
    if (worker_.joinable()) {
        worker_.join();
    }
}

Broker::~Broker() { stop(); }
}  // namespace aether