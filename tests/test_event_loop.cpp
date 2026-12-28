#include <arpa/inet.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <thread>
#include <vector>

#include "broker.hpp"
#include "config.hpp"
#include "event_loop.hpp"
#include "stop_flag.hpp"

using namespace aether;

namespace {

int make_listen_socket(uint16_t& out_port) {
    int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    int opt = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = 0;
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        ::close(fd);
        return -1;
    }
    socklen_t len = sizeof(addr);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) < 0) {
        ::close(fd);
        return -1;
    }
    out_port = ntohs(addr.sin_port);
    if (::listen(fd, 128) < 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

int connect_to(uint16_t port) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

std::vector<uint8_t> ping_payload() { return {0x04, 0x00, 0x00}; }

}  // namespace

TEST(EventLoop, IdleConnectionClosed) {
    uint16_t port = 0;
    int listen_fd = make_listen_socket(port);
    ASSERT_GE(listen_fd, 0);

    Broker broker;
    broker.start();

    config::ServerOptions opts;
    opts.idle_timeout_ms = 200;

    EventLoop loop(FileDescriptor(listen_fd), broker, opts);
    std::thread t([&]() { loop.run(); });

    int client = connect_to(port);
    ASSERT_GE(client, 0);

    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    bool closed = false;
    while (std::chrono::steady_clock::now() < deadline) {
        char c;
        ssize_t r = ::recv(client, &c, 1, MSG_DONTWAIT);
        if (r == 0) {
            closed = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    EXPECT_TRUE(closed);

    g_stop.store(true);
    t.join();
    g_stop.store(false);
    ::close(client);
    broker.stop();
}

TEST(EventLoop, ActiveConnectionNotClosed) {
    signal(SIGPIPE, SIG_IGN);

    uint16_t port = 0;
    int listen_fd = make_listen_socket(port);
    ASSERT_GE(listen_fd, 0);

    Broker broker;
    broker.start();

    config::ServerOptions opts;
    opts.idle_timeout_ms = 1000;

    EventLoop loop(FileDescriptor(listen_fd), broker, opts);
    std::thread t([&]() { loop.run(); });

    int client = connect_to(port);
    ASSERT_GE(client, 0);

    for (int i = 0; i < 5; ++i) {
        auto frame = encode_frame(ping_payload());
        ASSERT_GT(::send(client, frame.data(), frame.size(), MSG_NOSIGNAL), 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    char c;
    ssize_t r = ::recv(client, &c, 1, MSG_DONTWAIT);
    EXPECT_NE(r, 0);

    g_stop.store(true);
    t.join();
    g_stop.store(false);
    ::close(client);
    broker.stop();
}

TEST(EventLoop, MaxConnectionsRejectsExtra) {
    uint16_t port = 0;
    int listen_fd = make_listen_socket(port);
    ASSERT_GE(listen_fd, 0);

    Broker broker;
    broker.start();

    config::ServerOptions opts;
    opts.max_connections = 2;

    EventLoop loop(FileDescriptor(listen_fd), broker, opts);
    std::thread t([&]() { loop.run(); });

    int c1 = connect_to(port);
    int c2 = connect_to(port);
    ASSERT_GE(c1, 0);
    ASSERT_GE(c2, 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    int c3 = connect_to(port);
    ASSERT_GE(c3, 0);

    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    bool rejected = false;
    while (std::chrono::steady_clock::now() < deadline) {
        char c;
        ssize_t r = ::recv(c3, &c, 1, MSG_DONTWAIT);
        if (r == 0) {
            rejected = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    EXPECT_TRUE(rejected);

    g_stop.store(true);
    t.join();
    g_stop.store(false);
    ::close(c1);
    ::close(c2);
    ::close(c3);
    broker.stop();
}