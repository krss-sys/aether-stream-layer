#include "event_loop.hpp"

#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "config.hpp"
#include "connection.hpp"
#include "epoll.hpp"
#include "event_loop.hpp"
#include "logger.hpp"
#include "stop_flag.hpp"

namespace aether {

namespace {
constexpr uint64_t kListenId = 0;
}

EventLoop::EventLoop(FileDescriptor listen_fd, Broker& broker, config::ServerOptions opts)
    : listen_fd_(std::move(listen_fd)),
      broker_(broker),
      reserve_fd_(FileDescriptor(::open("/dev/null", O_RDONLY))),
      opts_(opts),
      last_sweep_(std::chrono::steady_clock::now()) {
    epoll_.add(listen_fd_.get(), EPOLLIN, kListenId);
}

void EventLoop::run() {
    std::vector<epoll_event> events;

    while (!g_stop.load()) {
        int n = epoll_.wait(events, 100);
        if (n < 0) {
            break;
        }
        for (int i = 0; i < n; ++i) {
            dispatch_event(events[static_cast<std::size_t>(i)]);
        }
        auto now = std::chrono::steady_clock::now();
        if (now - last_sweep_ >= std::chrono::seconds(1)) {
            sweep_idle();
            last_sweep_ = now;
        }
    }
}

void EventLoop::accept_ready() {
    while (true) {
        sockaddr_in client_addr{};
        socklen_t client_len = sizeof(client_addr);

        int client_fd = ::accept4(listen_fd_.get(), reinterpret_cast<sockaddr*>(&client_addr),
                                  &client_len, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (client_fd < 0) {
            int err = errno;
            if (err == EAGAIN || err == EWOULDBLOCK) {
                return;
            }
            if (err == EINTR || err == ECONNABORTED) {
                continue;
            }
            if (err == EMFILE) {
                reserve_fd_.reset();
                int rejected =
                    ::accept4(listen_fd_.get(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
                if (rejected >= 0) {
                    ::close(rejected);
                }
                int r = ::open("/dev/null", O_RDONLY);
                if (r >= 0) {
                    reserve_fd_ = FileDescriptor(r);
                } else {
                    Logger::log(Logger::Level::Error, "accept: failed to restore reserve_fd");
                }
                Logger::log(Logger::Level::Warn, "accept: EMFILE, dropped a pending connection");
                return;
            }
            Logger::log(Logger::Level::Error,
                        std::string("accept failed: ") +
                            std::error_code(err, std::generic_category()).message());
            return;
        }

        int nodelay = 1;
        ::setsockopt(client_fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

        if (conns_.size() >= opts_.max_connections) {
            ::close(client_fd);
            Logger::log(Logger::Level::Warn, "accept: connection limit reached, dropped");
            continue;
        }
        uint64_t id = next_id_++;
        if (!epoll_.add(client_fd, EPOLLIN, id)) {
            ::close(client_fd);
            continue;
        }
        conns_.emplace(id, std::make_unique<Connection>(FileDescriptor(client_fd), id));
    }
}

void EventLoop::dispatch_event(const epoll_event& ev) {
    uint64_t id = ev.data.u64;

    if (id == kListenId) {
        accept_ready();
        return;
    }

    auto it = conns_.find(id);
    if (it == conns_.end()) {
        return;
    }

    if (ev.events & (EPOLLERR | EPOLLHUP)) {
        int fd = it->second->fd();
        epoll_.del(fd);
        conns_.erase(it);
        return;
    }

    if (ev.events & EPOLLIN) {
        it->second->on_readable(broker_);
        it = conns_.find(id);
        if (it == conns_.end()) {
            return;
        }
    }

    if (ev.events & EPOLLOUT) {
        it->second->flush(broker_);
        it = conns_.find(id);
        if (it == conns_.end()) {
            return;
        }
    }

    Connection& conn = *it->second;
    if (conn.closed()) {
        epoll_.del(conn.fd());
        conns_.erase(it);
        return;
    }

    update_mask(conn);
}

void EventLoop::update_mask(Connection& conn) {
    uint32_t mask = 0;
    if (conn.want_read()) {
        mask |= EPOLLIN;
    }
    if (conn.want_write()) {
        mask |= EPOLLOUT;
    }
    if (mask == 0) {
        epoll_.del(conn.fd());
        return;
    }
    epoll_.mod(conn.fd(), mask, conn.id());
}

void EventLoop::sweep_idle() {
    auto now = std::chrono::steady_clock::now();
    auto timeout = std::chrono::milliseconds(opts_.idle_timeout_ms);

    for (auto it = conns_.begin(); it != conns_.end();) {
        Connection& conn = *it->second;
        if (now - conn.last_activity() > timeout) {
            epoll_.del(conn.fd());
            it = conns_.erase(it);
        } else {
            ++it;
        }
    }
}

}  // namespace aether