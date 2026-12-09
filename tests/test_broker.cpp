#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <thread>
#include <vector>

#include "broker.hpp"
#include "message.hpp"
#include "session.hpp"

using namespace aether;

TEST(Broker, ProduceWithoutStartFillsQueueThenBusy) {
    Broker broker;
    std::vector<uint8_t> payload = {1, 2, 3};
    int accepted = 0;
    for (int i = 0; i < 70000; ++i) {
        StatusCode s = broker.produce("t", payload);
        if (s == StatusCode::kOk) {
            ++accepted;
        } else if (s == StatusCode::kBusy) {
            break;
        }
    }
    EXPECT_GT(accepted, 0);
    EXPECT_LE(accepted, 65536);
}

TEST(Broker, ProduceThenFetchAfterWorkerRuns) {
    Broker broker;
    broker.start();

    std::vector<uint8_t> payload = {'h', 'e', 'l', 'l', 'o'};
    EXPECT_EQ(broker.produce("t", payload), StatusCode::kOk);

    bool found = false;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
        auto r = broker.fetch("t", "g", 10);
        if (!r.messages.empty()) {
            found = true;
            EXPECT_EQ(r.messages[0], payload);
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_TRUE(found);

    broker.stop();
}

TEST(Broker, ProduceManyInOrder) {
    Broker broker;
    broker.start();

    for (int i = 0; i < 1000; ++i) {
        std::vector<uint8_t> payload = {static_cast<uint8_t>(i % 256)};
        ASSERT_EQ(broker.produce("t", payload), StatusCode::kOk);
    }

    bool ok = false;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
        auto r = broker.fetch("t", "g", 1000);
        if (r.messages.size() == 1000) {
            ok = true;
            for (int i = 0; i < 1000; ++i) {
                EXPECT_EQ(r.messages[i][0], static_cast<uint8_t>(i % 256));
            }
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_TRUE(ok);

    broker.stop();
}

TEST(Broker, FetchCommitFetch) {
    Broker broker;
    broker.start();

    for (int i = 0; i < 5; ++i) {
        std::vector<uint8_t> payload = {static_cast<uint8_t>(i)};
        ASSERT_EQ(broker.produce("t", payload), StatusCode::kOk);
    }

    bool ready = false;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
        auto r = broker.fetch("t", "g", 100);
        if (r.messages.size() == 5) {
            ready = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_TRUE(ready);

    auto r1 = broker.fetch("t", "g", 3);
    EXPECT_EQ(r1.first_offset, 0u);
    ASSERT_EQ(r1.messages.size(), 3u);

    EXPECT_EQ(broker.commit("t", "g", 3), StatusCode::kOk);

    auto r2 = broker.fetch("t", "g", 10);
    EXPECT_EQ(r2.first_offset, 3u);
    ASSERT_EQ(r2.messages.size(), 2u);

    broker.stop();
}

TEST(Broker, FetchUnknownTopicReturnsEmpty) {
    Broker broker;
    auto r = broker.fetch("nope", "g", 10);
    EXPECT_TRUE(r.messages.empty());
}

TEST(Broker, CommitUnknownTopicRejected) {
    Broker broker;
    EXPECT_EQ(broker.commit("nope", "g", 0), StatusCode::kBadRequest);
}

TEST(Broker, CommitBeyondNextOffsetRejected) {
    Broker broker;
    broker.start();

    std::vector<uint8_t> payload = {1};
    ASSERT_EQ(broker.produce("t", payload), StatusCode::kOk);

    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
        auto r = broker.fetch("t", "g", 10);
        if (!r.messages.empty()) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    EXPECT_EQ(broker.commit("t", "g", 100), StatusCode::kBadRequest);

    broker.stop();
}

TEST(Broker, StopDrainsAcceptedMessages) {
    Broker broker;
    broker.start();

    for (int i = 0; i < 100; ++i) {
        std::vector<uint8_t> payload = {static_cast<uint8_t>(i)};
        ASSERT_EQ(broker.produce("t", payload), StatusCode::kOk);
    }

    broker.stop();

    auto r = broker.fetch("t", "g", 1000);
    EXPECT_EQ(r.messages.size(), 100u);
}

TEST(Broker, FetchZeroMaxRejected) {
    Broker broker;
    broker.start();

    std::vector<uint8_t> payload = {1};
    ASSERT_EQ(broker.produce("t", payload), StatusCode::kOk);

    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
        auto r = broker.fetch("t", "g", 10);
        if (!r.messages.empty()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    Request req;
    req.cmd = Command::kFetch;
    req.topic = "t";
    std::vector<uint8_t> body;
    append_u16_be(body, 1);
    append_bytes(body, std::span<const uint8_t>(
        reinterpret_cast<const uint8_t*>("g"), 1));
    append_u32_be(body, 0);
    req.body = body;

    auto resp = dispatch_request(broker, req);
    ASSERT_GE(resp.size(), 1u);
    EXPECT_EQ(resp[0], static_cast<uint8_t>(StatusCode::kBadRequest));

    broker.stop();
}

TEST(Broker, FetchMaxClampedToOneThousand) {
    Broker broker;
    broker.start();

    for (int i = 0; i < 1001; ++i) {
        std::vector<uint8_t> payload = {static_cast<uint8_t>(i % 256)};
        ASSERT_EQ(broker.produce("t", payload), StatusCode::kOk);
    }

    bool ready = false;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
        auto r = broker.fetch("t", "g", 2000);
        if (r.messages.size() >= 1000) {
            ready = true;
            EXPECT_EQ(r.messages.size(), 1000u);
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_TRUE(ready);

    broker.stop();
}