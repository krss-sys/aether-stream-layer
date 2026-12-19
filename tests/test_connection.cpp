#include "connection.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

#include "broker.hpp"
#include "frame.hpp"
#include "net_io.hpp"

using namespace aether;

namespace {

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

}  // namespace

TEST(Connection, OneByteAtATime) {
    int sv[2];
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    set_nonblocking(sv[0]);

    Connection conn(FileDescriptor(sv[0]), 1);
    Broker broker;

    auto frame = make_ping_frame();
    for (uint8_t b : frame) {
        ASSERT_EQ(::send(sv[1], &b, 1, 0), 1);
        conn.on_readable(broker);
    }

    EXPECT_EQ(conn.out_buffer().size(), 5u);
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

    Connection conn(FileDescriptor(sv[0]), 1);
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

    Connection conn(FileDescriptor(sv[0]), 1);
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

    Connection conn(FileDescriptor(sv[0]), 1);
    Broker broker;

    auto frame = make_ping_frame();
    send_all_raw(sv[1], frame);
    ::close(sv[1]);

    conn.on_readable(broker);

    EXPECT_FALSE(conn.want_read());
    EXPECT_EQ(conn.out_buffer().size(), 5u);
}