#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include "offset_tracker.hpp"

using namespace aether;

TEST(OffsetTracker, DefaultIsZero) {
    OffsetTracker tracker;
    EXPECT_EQ(tracker.get("topic1", "group1"), 0u);
}

TEST(OffsetTracker, CommitThenGet) {
    OffsetTracker tracker;
    EXPECT_EQ(tracker.commit("topic1", "group1", 5), CommitResult::kOk);
    EXPECT_EQ(tracker.get("topic1", "group1"), 5u);
}

TEST(OffsetTracker, RejectBackward) {
    OffsetTracker tracker;
    EXPECT_EQ(tracker.commit("topic1", "group1", 5), CommitResult::kOk);
    EXPECT_EQ(tracker.commit("topic1", "group1", 3), CommitResult::kRejectedBackward);
    EXPECT_EQ(tracker.get("topic1", "group1"), 5u);
}

TEST(OffsetTracker, SameOffsetIsOk) {
    OffsetTracker tracker;
    EXPECT_EQ(tracker.commit("topic1", "group1", 5), CommitResult::kOk);
    EXPECT_EQ(tracker.commit("topic1", "group1", 5), CommitResult::kOk);
    EXPECT_EQ(tracker.get("topic1", "group1"), 5u);
}

TEST(OffsetTracker, TwoGroupsIndependent) {
    OffsetTracker tracker;
    EXPECT_EQ(tracker.commit("topic1", "group1", 3), CommitResult::kOk);
    EXPECT_EQ(tracker.commit("topic1", "group2", 7), CommitResult::kOk);
    EXPECT_EQ(tracker.get("topic1", "group1"), 3u);
    EXPECT_EQ(tracker.get("topic1", "group2"), 7u);
}

TEST(OffsetTracker, TwoTopicsIndependent) {
    OffsetTracker tracker;
    EXPECT_EQ(tracker.commit("topic1", "group1", 3), CommitResult::kOk);
    EXPECT_EQ(tracker.commit("topic2", "group1", 7), CommitResult::kOk);
    EXPECT_EQ(tracker.get("topic1", "group1"), 3u);
    EXPECT_EQ(tracker.get("topic2", "group1"), 7u);
}

TEST(OffsetTracker, OffByOne) {
    OffsetTracker tracker;
    EXPECT_EQ(tracker.commit("t", "g", 3), CommitResult::kOk);
    EXPECT_EQ(tracker.get("t", "g"), 3u);
}

TEST(OffsetTracker, MaxGroupsLimit) {
    OffsetTracker tracker;
    for (std::size_t i = 0; i < config::kMaxGroups; ++i) {
        std::string group = "g" + std::to_string(i);
        EXPECT_EQ(tracker.commit("t", group, 1), CommitResult::kOk);
    }
    EXPECT_EQ(tracker.commit("t", "overflow", 1), CommitResult::kRejectedLimit);
}

TEST(OffsetTracker, ConcurrentCommitMax) {
    OffsetTracker tracker;
    constexpr int kThreads = 8;
    constexpr int kCommitsPerThread = 1000;

    std::vector<std::thread> threads;
    threads.reserve(static_cast<std::size_t>(kThreads));
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&tracker]() {
            for (int i = 1; i <= kCommitsPerThread; ++i) {
                tracker.commit("topic", "group", static_cast<uint64_t>(i));
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }

    EXPECT_EQ(tracker.get("topic", "group"), static_cast<uint64_t>(kCommitsPerThread));
}