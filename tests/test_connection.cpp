#include <gtest/gtest.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "broker.hpp"
#include "connection.hpp"
#include "frame.hpp"
#include "net_io.hpp"

using namespace aether;

namespace {

constexpr size_t kMsgSize = 2048;
constexpr int kMsgCount = 100;
constexpr size_t kFetchPayload = kMsgSize * kMsgCount;

void send_all_raw(int fd, const std::vector<uint8_t>& data) {
    size_t sent = 0;
    while (sent < data.size()) {
        ssize_t n = ::send(fd, data.data() + sent, data.size() - sent, 0);
        if (n <= 0) break;
        sent += static_cast<size_t>(n);
    }
}

std::vector<uint8_t> make_ping_frame() {
    std::vector<uint8_t> payload = {0x04, 0x00, 0x00};
    return encode_frame(payload);
}

std::vector<uint8_t> make_fetch_frame(const std::string& group) {
    std::vector<uint8_t> body;
    append_u16_be(body, static_cast<uint16_t>(group.size()));
    append_bytes(body, std::span<const uint8_t>(
                           reinterpret_cast<const uint8_t*>(group.data()), group.size()));
    append_u32_be(body, kMsgCount);
    Request req{Command::kFetch, "t", body};
    return encode_frame(encode_request(req));
}

void seed_messages(Broker& broker) {
    std::vector<uint8_t> msg(kMsgSize, 'm');
    for (int i = 0; i < kMsgCount; ++i) {
        ASSERT_EQ(broker.produce("t", msg), StatusCode::kOk);
    }

    size_t seen = 0;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (seen < kMsgCount && std::chrono::steady_clock::now() < deadline) {
        seen += broker.fetch("t", "probe", kMsgCount).messages.size();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_GE(seen, static_cast<size_t>(kMsgCount));
}

size_t drain_all(Connection& conn, Broker& broker, int peer_fd) {
    std::vector<uint8_t> buf(size_t{64} * 1024);
    size_t total = 0;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        ssize_t r = ::recv(peer_fd, buf.data(), buf.size(), MSG_DONTWAIT);
        if (r > 0) {
            total += static_cast<size_t>(r);
            continue;
        }
        if (!conn.want_write()) break;
        conn.flush(broker);
    }
    return total;
}

}

TEST(Connection, OneByteAtATime) {
    int sv[2];
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    set_nonblocking(sv[0]);

    Connection conn(FileDescriptor{sv[0]}, 1);
    Broker broker;

    auto frame = make_ping_frame();
    for (uint8_t b : frame) {
        ASSERT_EQ(::send(sv[1], &b, 1, 0), 1);
        conn.on_readable(broker);
    }

    ASSERT_EQ(conn.out_buffer().size(), 5u);
    EXPECT_EQ(conn.out_buffer()[0], 0x00);
    EXPECT_EQ(conn.out_buffer()[1], 0x00);
    EXPECT_EQ(conn.out_buffer()[2], 0x00);
    EXPECT_EQ(conn.out_buffer()[3], 0x01);
    EXPECT_EQ(conn.out_buffer()[4], 0x00);

    ::close(sv[1]);
}

TEST(Connection, ThreeFramesCoalesced) {
    int sv[2];
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    set_nonblocking(sv[0]);

    Connection conn(FileDescriptor{sv[0]}, 1);
    Broker broker;

    auto frame = make_ping_frame();
    std::vector<uint8_t> three;
    for (int i = 0; i < 3; ++i) {
        three.insert(three.end(), frame.begin(), frame.end());
    }
    send_all_raw(sv[1], three);

    conn.on_readable(broker);

    EXPECT_EQ(conn.out_buffer().size(), 15u);

    ::close(sv[1]);
}

TEST(Connection, OversizedHeaderCloses) {
    int sv[2];
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    set_nonblocking(sv[0]);

    Connection conn(FileDescriptor{sv[0]}, 1);
    Broker broker;

    std::vector<uint8_t> bad = {0xFF, 0xFF, 0xFF, 0xFF, 'a', 'b'};
    send_all_raw(sv[1], bad);

    conn.on_readable(broker);

    EXPECT_FALSE(conn.want_read());

    ::close(sv[1]);
}

TEST(Connection, PeerClosedMidway) {
    int sv[2];
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    set_nonblocking(sv[0]);

    Connection conn(FileDescriptor{sv[0]}, 1);
    Broker broker;

    auto frame = make_ping_frame();
    send_all_raw(sv[1], frame);
    ::close(sv[1]);

    conn.on_readable(broker);

    EXPECT_FALSE(conn.want_read());
    EXPECT_EQ(conn.out_buffer().size(), 5u);
}

TEST(Connection, FlushPartialThenDrain) {
    int sv[2];
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    set_nonblocking(sv[0]);

    int sndbuf = 4096;
    ::setsockopt(sv[0], SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf));

    Connection conn(FileDescriptor{sv[0]}, 1);
    Broker broker;
    broker.start();
    ASSERT_NO_FATAL_FAILURE(seed_messages(broker));

    for (int i = 0; i < 3; ++i) {
        send_all_raw(sv[1], make_fetch_frame("g" + std::to_string(i)));
    }
    conn.on_readable(broker);
    EXPECT_TRUE(conn.want_write());

    conn.flush(broker);
    EXPECT_TRUE(conn.want_write());

    EXPECT_GT(drain_all(conn, broker, sv[1]), kFetchPayload);
    EXPECT_FALSE(conn.want_write());

    broker.stop();
    ::close(sv[1]);
}

TEST(Connection, BackpressureHighWaterTogglesWantRead) {
    int sv[2];
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    set_nonblocking(sv[0]);

    int sndbuf = 4096;
    ::setsockopt(sv[0], SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf));

    Connection conn(FileDescriptor{sv[0]}, 1);
    Broker broker;
    broker.start();
    ASSERT_NO_FATAL_FAILURE(seed_messages(broker));

    for (int i = 0; i < 40; ++i) {
        send_all_raw(sv[1], make_fetch_frame("g" + std::to_string(i)));
    }
    conn.on_readable(broker);
    EXPECT_FALSE(conn.want_read());

    drain_all(conn, broker, sv[1]);
    EXPECT_TRUE(conn.want_read());

    broker.stop();
    ::close(sv[1]);
}

TEST(Connection, HalfCloseStillReceivesResponse) {
    int sv[2];
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    set_nonblocking(sv[0]);

    Connection conn(FileDescriptor{sv[0]}, 1);
    Broker broker;

    auto frame = make_ping_frame();
    send_all_raw(sv[1], frame);
    ::shutdown(sv[1], SHUT_WR);

    conn.on_readable(broker);
    EXPECT_EQ(conn.out_buffer().size(), 5u);

    conn.flush(broker);

    std::vector<uint8_t> resp(5);
    size_t got = 0;
    while (got < 5) {
        ssize_t r = ::recv(sv[1], resp.data() + got, 5 - got, MSG_DONTWAIT);
        if (r <= 0) break;
        got += static_cast<size_t>(r);
    }
    ASSERT_EQ(got, 5u);
    EXPECT_EQ(resp[0], 0x00);
    EXPECT_EQ(resp[3], 0x01);

    ::close(sv[1]);
}

TEST(Connection, ManyFetchesWithSlowReader) {
    int sv[2];
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    set_nonblocking(sv[0]);

    int sndbuf = 4096;
    ::setsockopt(sv[0], SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf));

    Connection conn(FileDescriptor{sv[0]}, 1);
    Broker broker;
    broker.start();
    ASSERT_NO_FATAL_FAILURE(seed_messages(broker));

    size_t total = 0;
    std::vector<uint8_t> buf(size_t{64} * 1024);
    for (int i = 0; i < 200; ++i) {
        send_all_raw(sv[1], make_fetch_frame("g" + std::to_string(i)));
        if (i % 5 == 0) {
            conn.on_readable(broker);
            conn.flush(broker);
            ssize_t r = ::recv(sv[1], buf.data(), buf.size(), MSG_DONTWAIT);
            if (r > 0) total += static_cast<size_t>(r);
        }
    }
    conn.on_readable(broker);
    total += drain_all(conn, broker, sv[1]);

    EXPECT_GT(total, kFetchPayload);
    EXPECT_FALSE(conn.want_write());

    broker.stop();
    ::close(sv[1]);
}