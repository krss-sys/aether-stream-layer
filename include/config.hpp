#pragma once
#include <cstddef>
#include <cstdint>

namespace aether::config {

constexpr uint16_t kDefaultPort = 8080;
constexpr std::size_t kWorkerCount = 8;
constexpr std::size_t kRecvBufferSize = 4096;
constexpr std::size_t kReadBudget = static_cast<std::size_t>(64) * 1024;
constexpr int kRecvTimeoutSec = 1;
constexpr int kPollTimeoutMs = 500;

constexpr std::size_t kMaxFrameSize = 1 << 20;

constexpr std::size_t kMaxMessageSize = kMaxFrameSize - 128;

constexpr std::size_t kMaxTopics = 64;
constexpr std::size_t kMaxGroups = 1024;
constexpr std::size_t kMaxFetchMessages = 1000;
constexpr std::size_t kIngestCapacity = 65536;
constexpr std::size_t kOutHighWater = 1ULL * 1024ULL * 1024ULL;
constexpr std::size_t kOutLowWater = 256ULL * 1024ULL;
constexpr std::size_t kOutHardCap = 4ULL * 1024ULL * 1024ULL;

static_assert(kMaxMessageSize + 17 <= kMaxFrameSize,
              "FETCH response header does not fit in a frame");
static_assert(kMaxMessageSize + 3 + 64 <= kMaxFrameSize,
              "PRODUCE request header does not fit in a frame");

struct ServerOptions {
    uint16_t port = kDefaultPort;
    std::size_t max_connections = 10000;
    int idle_timeout_ms = 60000;
};

}  // namespace aether::config