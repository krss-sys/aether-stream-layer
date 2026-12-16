#include "tcp_server.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <system_error>

#include "config.hpp"
#include "file_descriptor.hpp"
#include "session.hpp"
#include "stop_flag.hpp"
#include "thread_pool.hpp"

namespace aether {
TcpServer::TcpServer(uint16_t port) : port_(port) {}

namespace {
void handle_signal(int) { aether::g_stop.store(true); }
}  // namespace

void TcpServer::setup_signals() {
    struct sigaction sa;
    sa.sa_handler = handle_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;

    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);
}

void TcpServer::listen_start() {
    int raw_fd = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (raw_fd < 0) {
        throw std::system_error(errno, std::generic_category(), "Failed to create socket");
    }

    listen_fd_ = FileDescriptor(raw_fd);

    int opt = 1;
    if (::setsockopt(listen_fd_.get(), SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
        throw std::system_error(errno, std::generic_category(), "Failed to set SO_REUSEADDR");
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port_);
    if (::bind(listen_fd_.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        throw std::system_error(errno, std::generic_category(), "Failed to bind socket");
    }

    if (::listen(listen_fd_.get(), SOMAXCONN) < 0) {
        throw std::system_error(errno, std::generic_category(), "Failed to listen on socket");
    }

    int reserve = ::open("/dev/null", O_RDONLY);
    if (reserve < 0) {
        throw std::system_error(errno, std::generic_category(), "Failed to open reserve fd");
    }
    reserve_fd_ = FileDescriptor(reserve);
}

FileDescriptor TcpServer::accept_one(std::string& peer_ip, uint16_t& peer_port) {
    sockaddr_in client_addr{};
    socklen_t client_len = sizeof(client_addr);

    int client_fd = ::accept4(listen_fd_.get(), reinterpret_cast<sockaddr*>(&client_addr),
                              &client_len, SOCK_CLOEXEC);
    if (client_fd < 0) {
        throw std::system_error(errno, std::generic_category(), "accept failed");
    }

    FileDescriptor fd(client_fd);

    int nodelay = 1;
    ::setsockopt(fd.get(), IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

    struct timeval tv;
    tv.tv_sec = aether::config::kRecvTimeoutSec;
    tv.tv_usec = 0;
    ::setsockopt(fd.get(), SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    char ip_str[INET_ADDRSTRLEN];
    if (::inet_ntop(AF_INET, &(client_addr.sin_addr), ip_str, sizeof(ip_str)) != nullptr) {
        peer_ip = ip_str;
    } else {
        peer_ip = "unknown";
    }

    peer_port = ntohs(client_addr.sin_port);

    return fd;
}

void TcpServer::run() {
    listen_start();
    broker_.start();
    while (!aether::g_stop.load()) {
        struct pollfd pfd;
        pfd.fd = listen_fd_.get();
        pfd.events = POLLIN;
        pfd.revents = 0;

        int ready = poll(&pfd, 1, aether::config::kPollTimeoutMs);

        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            Logger::log(Logger::Level::Error,
                        std::string("poll failed: ") + std::system_category().message(errno));
            throw std::runtime_error("poll failed");
        }
        if (ready == 0) {
            continue;
        }
        if (pfd.revents & POLLIN) {
            accept_ready();
        }
    }
    broker_.stop();
}

void TcpServer::accept_ready() {
    while (true) {
        std::string client_ip;
        uint16_t client_port = 0;
        FileDescriptor client_fd;

        try {
            client_fd = accept_one(client_ip, client_port);
        } catch (const std::system_error& e) {
            int err = e.code().value();
            if (err == EAGAIN || err == EWOULDBLOCK) {
                return;
            }
            if (err == EINTR || err == ECONNABORTED) {
                continue;
            }
            if (err == EMFILE) {
                reserve_fd_.reset();
                try {
                    FileDescriptor rejected = accept_one(client_ip, client_port);
                } catch (const std::system_error& err2) {
                    (void)err2;
                }
                reserve_fd_ = FileDescriptor(::open("/dev/null", O_RDONLY));
                Logger::log(Logger::Level::Warn, "accept: EMFILE, dropped a pending connection");
                return;
            }
            Logger::log(Logger::Level::Error, std::string("accept failed: ") + e.what());
            return;
        }

        Logger::log(Logger::Level::Info,
                    "Accepted connection from " + client_ip + ":" + std::to_string(client_port));

        auto conn_ptr = std::make_shared<FileDescriptor>(std::move(client_fd));
        pool_.submit([conn_ptr, this]() { handle_session(conn_ptr, broker_); });
    }
}
}  // namespace aether