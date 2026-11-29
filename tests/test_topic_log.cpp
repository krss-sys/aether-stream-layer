#include "topic_log.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace aether;

TEST(TopicLog, AppendAssignsContiguousOffsets) {
    TopicLog log;
    for (int i = 0; i < 10; ++i) {
        std::vector<uint8_t> msg = {static_cast<uint8_t>(i)};
        uint64_t offset = log.append(std::move(msg));
        EXPECT_EQ(offset, static_cast<uint64_t>(i));
    }
    EXPECT_EQ(log.next_offset(), 10u);
    EXPECT_EQ(log.base_offset(), 0u);
}

TEST(TopicLog, ReadMultipleWindows) {
    TopicLog log;
    for (int i = 0; i < 10; ++i) {
        log.append({static_cast<uint8_t>(i)});
    }

    auto r1 = log.read(0, 3, 1024);
    EXPECT_EQ(r1.first_offset, 0u);
    ASSERT_EQ(r1.messages.size(), 3u);
    EXPECT_EQ(r1.messages[0][0], 0);
    EXPECT_EQ(r1.messages[1][0], 1);
    EXPECT_EQ(r1.messages[2][0], 2);

    auto r2 = log.read(3, 3, 1024);
    EXPECT_EQ(r2.first_offset, 3u);
    ASSERT_EQ(r2.messages.size(), 3u);
    EXPECT_EQ(r2.messages[0][0], 3);

    auto r3 = log.read(8, 3, 1024);
    EXPECT_EQ(r3.first_offset, 8u);
    ASSERT_EQ(r3.messages.size(), 2u);
}

TEST(TopicLog, ReadAtEndReturnsEmpty) {
    TopicLog log;
    for (int i = 0; i < 5; ++i) {
        log.append({static_cast<uint8_t>(i)});
    }

    auto r = log.read(5, 10, 1024);
    EXPECT_EQ(r.first_offset, 5u);
    EXPECT_TRUE(r.messages.empty());

    auto r2 = log.read(100, 10, 1024);
    EXPECT_TRUE(r2.messages.empty());
}

TEST(TopicLog, MaxBytesCutsAndStillReturnsOne) {
    TopicLog log;
    for (int i = 0; i < 5; ++i) {
        std::vector<uint8_t> msg(10, static_cast<uint8_t>(i));
        log.append(std::move(msg));
    }

    auto r = log.read(0, 10, 25);
    EXPECT_EQ(r.first_offset, 0u);
    EXPECT_EQ(r.messages.size(), 2u);

    auto r2 = log.read(0, 10, 5);
    EXPECT_EQ(r2.first_offset, 0u);
    EXPECT_EQ(r2.messages.size(), 1u);
    EXPECT_EQ(r2.messages[0].size(), 10u);
}

TEST(TopicLog, ConcurrentAppendAndRead) {
    TopicLog log;
    constexpr int kThreads = 4;
    constexpr int kMessagesPerThread = 5000;
    constexpr int kTotal = kThreads * kMessagesPerThread;

    std::atomic<bool> stop_reader{false};
    std::atomic<int> read_iterations{0};

    std::vector<std::thread> appenders;
    appenders.reserve(static_cast<std::size_t>(kThreads));
    for (int t = 0; t < kThreads; ++t) {
        appenders.emplace_back([&log, t]() {
            for (int seq = 0; seq < kMessagesPerThread; ++seq) {
                std::string s = "t" + std::to_string(t) + "_" + std::to_string(seq);
                std::vector<uint8_t> msg(s.begin(), s.end());
                log.append(std::move(msg));
            }
        });
    }

    std::thread reader([&log, &stop_reader, &read_iterations]() {
        uint64_t pos = 0;
        while (!stop_reader.load(std::memory_order_relaxed)) {
            auto r = log.read(pos, 100, 4096);
            if (!r.messages.empty()) {
                pos = r.first_offset + r.messages.size();
            }
            read_iterations.fetch_add(1, std::memory_order_relaxed);
        }
    });

    for (auto& th : appenders) {
        th.join();
    }
    stop_reader.store(true, std::memory_order_relaxed);
    reader.join();

    EXPECT_EQ(log.next_offset(), static_cast<uint64_t>(kTotal));

    std::vector<int> last_seq_per_thread(kThreads, -1);
    uint64_t pos = 0;
    int total_read = 0;

    while (pos < static_cast<uint64_t>(kTotal)) {
        auto r = log.read(pos, 1000, static_cast<std::size_t>(1024 * 1024));
        ASSERT_FALSE(r.messages.empty());
        EXPECT_EQ(r.first_offset, pos);

        for (const auto& msg : r.messages) {
            std::string s(msg.begin(), msg.end());
            ASSERT_GE(s.size(), 4u);
            ASSERT_EQ(s[0], 't');
            int tid = s[1] - '0';
            int seq = std::stoi(s.substr(3));
            ASSERT_GE(tid, 0);
            ASSERT_LT(tid, kThreads);
            EXPECT_GT(seq, last_seq_per_thread[tid]);
            last_seq_per_thread[tid] = seq;
            ++total_read;
        }
        pos = r.first_offset + r.messages.size();
    }

    EXPECT_EQ(total_read, kTotal);
    for (int t = 0; t < kThreads; ++t) {
        EXPECT_EQ(last_seq_per_thread[t], kMessagesPerThread - 1);
    }

    EXPECT_GT(read_iterations.load(), 0);
}