#include "epoll.hpp"
#include "net_io.hpp"

#include <gtest/gtest.h>

#include <sys/socket.h>
#include <unistd.h>
#include <vector>

using namespace aether;

TEST(Epoll, WaitTimeoutReturnsZero) {
    Epoll ep;
    int pipefd[2];
    ASSERT_EQ(pipe(pipefd), 0);
    set_nonblocking(pipefd[0]);

    ASSERT_TRUE(ep.add(pipefd[0], EPOLLIN, 1));

    std::vector<epoll_event> out;
    int n = ep.wait(out, 100);
    EXPECT_EQ(n, 0);
    EXPECT_TRUE(out.empty());

    close(pipefd[0]);
    close(pipefd[1]);
}

TEST(Epoll, DataAvailableReturnsEpollin) {
    Epoll ep;
    int pipefd[2];
    ASSERT_EQ(pipe(pipefd), 0);
    set_nonblocking(pipefd[0]);

    ASSERT_TRUE(ep.add(pipefd[0], EPOLLIN, 42));

    const char byte = 'x';
    ASSERT_EQ(write(pipefd[1], &byte, 1), 1);

    std::vector<epoll_event> out;
    int n = ep.wait(out, 100);
    ASSERT_EQ(n, 1);
    EXPECT_EQ(out[0].data.u64, 42u);
    EXPECT_TRUE(out[0].events & EPOLLIN);

    close(pipefd[0]);
    close(pipefd[1]);
}

TEST(Epoll, DelStopsEvents) {
    Epoll ep;
    int pipefd[2];
    ASSERT_EQ(pipe(pipefd), 0);
    set_nonblocking(pipefd[0]);

    ASSERT_TRUE(ep.add(pipefd[0], EPOLLIN, 7));
    ASSERT_TRUE(ep.del(pipefd[0]));

    const char byte = 'y';
    ASSERT_EQ(write(pipefd[1], &byte, 1), 1);

    std::vector<epoll_event> out;
    int n = ep.wait(out, 100);
    EXPECT_EQ(n, 0);

    close(pipefd[0]);
    close(pipefd[1]);
}

TEST(Epoll, PeerClosedReportsHupOrIn) {
    Epoll ep;
    int sv[2];
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    set_nonblocking(sv[0]);

    ASSERT_TRUE(ep.add(sv[0], EPOLLIN, 9));

    close(sv[1]);

    std::vector<epoll_event> out;
    int n = ep.wait(out, 100);
    ASSERT_EQ(n, 1);
    EXPECT_EQ(out[0].data.u64, 9u);
    EXPECT_TRUE(out[0].events & (EPOLLIN | EPOLLHUP));

    char buf[1];
    ssize_t r = recv(sv[0], buf, sizeof(buf), 0);
    EXPECT_EQ(r, 0);

    close(sv[0]);
}