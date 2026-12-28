#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include "frame.hpp"

namespace {

struct Conn {
    int fd = -1;
    bool connecting = false;
    bool alive = false;
};

int set_nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

bool send_all(int fd, const uint8_t* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = ::send(fd, data + sent, len - sent, MSG_NOSIGNAL);
        if (n > 0) {
            sent += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd pfd{};
            pfd.fd = fd;
            pfd.events = POLLOUT;
            int r = ::poll(&pfd, 1, 1000);
            if (r <= 0) return false;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        return false;
    }
    return true;
}

void drain(int fd) {
    uint8_t buf[4096];
    for (;;) {
        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n > 0) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
        return;
    }
}

struct AddrResult {
    sockaddr_storage ss{};
    socklen_t len = 0;
    bool ok = false;
};

AddrResult resolve(const std::string& host, const std::string& port) {
    AddrResult res;
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* out = nullptr;
    int rc = ::getaddrinfo(host.c_str(), port.c_str(), &hints, &out);
    if (rc != 0 || out == nullptr) {
        std::cerr << "[FAIL] getaddrinfo: " << ::gai_strerror(rc) << "\n";
        return res;
    }
    std::memcpy(&res.ss, out->ai_addr, out->ai_addrlen);
    res.len = static_cast<socklen_t>(out->ai_addrlen);
    res.ok = true;
    ::freeaddrinfo(out);
    return res;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 5) {
        std::cerr << "usage: " << argv[0] << " <host> <port> <N> <hold_sec>\n";
        return EXIT_FAILURE;
    }

    std::string host = argv[1];
    std::string port = argv[2];
    long n_long = std::strtol(argv[3], nullptr, 10);
    long hold_long = std::strtol(argv[4], nullptr, 10);

    if (n_long <= 0 || n_long > 100000) {
        std::cerr << "[FAIL] invalid N: " << argv[3] << "\n";
        return EXIT_FAILURE;
    }
    if (hold_long <= 0 || hold_long > 50) {
        std::cerr << "[FAIL] hold_sec must be 1..50, got: " << argv[4] << "\n";
        return EXIT_FAILURE;
    }

    const size_t N = static_cast<size_t>(n_long);
    const int hold_sec = static_cast<int>(hold_long);

    AddrResult addr = resolve(host, port);
    if (!addr.ok) return EXIT_FAILURE;

    std::vector<Conn> conns(N);
    size_t created = 0;

    for (size_t i = 0; i < N; ++i) {
        int fd = ::socket(addr.ss.ss_family, SOCK_STREAM, 0);
        if (fd < 0) {
            int err = errno;
            std::cerr << "[FAIL] socket: "
                      << std::error_code(err, std::generic_category()).message() << "\n";
            break;
        }
        if (set_nonblocking(fd) < 0) {
            int err = errno;
            std::cerr << "[FAIL] fcntl: " << std::error_code(err, std::generic_category()).message()
                      << "\n";
            ::close(fd);
            break;
        }
        int rc = ::connect(fd, reinterpret_cast<sockaddr*>(&addr.ss), addr.len);
        if (rc == 0) {
            conns[i].fd = fd;
            conns[i].alive = true;
            created++;
            continue;
        }
        int err = errno;
        if (err == EINPROGRESS) {
            conns[i].fd = fd;
            conns[i].connecting = true;
            created++;
            continue;
        }
        std::cerr << "[FAIL] connect: " << std::error_code(err, std::generic_category()).message()
                  << "\n";
        ::close(fd);
        break;
    }

    if (created < N) {
        std::cerr << "[FAIL] only created " << created << "/" << N << " sockets (ulimit -n?)\n";
        for (auto& c : conns) {
            if (c.fd >= 0) ::close(c.fd);
        }
        return EXIT_FAILURE;
    }

    std::vector<pollfd> pfds;
    pfds.reserve(N);
    std::vector<size_t> pfd_to_idx;
    pfd_to_idx.reserve(N);

    for (size_t i = 0; i < N; ++i) {
        if (!conns[i].connecting) continue;
        pollfd p{};
        p.fd = conns[i].fd;
        p.events = POLLOUT;
        pfds.push_back(p);
        pfd_to_idx.push_back(i);
    }

    auto connect_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!pfds.empty()) {
        auto now = std::chrono::steady_clock::now();
        if (now >= connect_deadline) break;
        int timeout_ms = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(connect_deadline - now).count());
        int r = ::poll(pfds.data(), pfds.size(), timeout_ms);
        if (r < 0) {
            int err = errno;
            if (err == EINTR) continue;
            std::cerr << "[FAIL] poll: " << std::error_code(err, std::generic_category()).message()
                      << "\n";
            break;
        }
        if (r == 0) break;
        std::vector<pollfd> remaining;
        remaining.reserve(pfds.size());
        for (size_t j = 0; j < pfds.size(); ++j) {
            if (pfds[j].revents == 0) {
                remaining.push_back(pfds[j]);
                continue;
            }
            size_t idx = pfd_to_idx[j];
            int err = 0;
            socklen_t elen = sizeof(err);
            if (::getsockopt(conns[idx].fd, SOL_SOCKET, SO_ERROR, &err, &elen) < 0) {
                err = errno;
            }
            if (err == 0) {
                conns[idx].connecting = false;
                conns[idx].alive = true;
            } else {
                ::close(conns[idx].fd);
                conns[idx].fd = -1;
                conns[idx].connecting = false;
                conns[idx].alive = false;
            }
        }
        pfds.swap(remaining);
        pfd_to_idx.clear();
        for (auto& p : pfds) {
            for (size_t i = 0; i < N; ++i) {
                if (conns[i].fd == p.fd && conns[i].connecting) {
                    pfd_to_idx.push_back(i);
                    break;
                }
            }
        }
    }

    size_t connected = 0;
    for (auto& c : conns) {
        if (c.alive) connected++;
    }

    if (connected == 0) {
        std::cerr << "[FAIL] 0/" << N << " connections established\n";
        for (auto& c : conns) {
            if (c.fd >= 0) ::close(c.fd);
        }
        return EXIT_FAILURE;
    }

    if (connected < N) {
        std::cerr << "[WARN] " << connected << "/" << N << " connections established, continuing\n";
    }

    const std::array<uint8_t, 3> ping_payload{0x04, 0x00, 0x00};
    std::vector<uint8_t> ping_frame = aether::encode_frame(ping_payload);

    auto start = std::chrono::steady_clock::now();
    auto next_ping = start + std::chrono::seconds(20);
    auto end = start + std::chrono::seconds(hold_sec);

    size_t total_pings = 0;
    size_t failed_sends = 0;

    auto do_ping = [&]() {
        for (auto& c : conns) {
            if (!c.alive) continue;
            if (!send_all(c.fd, ping_frame.data(), ping_frame.size())) {
                failed_sends++;
                c.alive = false;
                continue;
            }
            total_pings++;
        }
    };

    std::vector<pollfd> alive_pfds;
    alive_pfds.reserve(N);
    for (auto& c : conns) {
        if (!c.alive) continue;
        pollfd p{};
        p.fd = c.fd;
        p.events = POLLIN;
        alive_pfds.push_back(p);
    }

    for (;;) {
        auto now = std::chrono::steady_clock::now();
        if (now >= end) break;

        if (now >= next_ping) {
            do_ping();
            next_ping += std::chrono::seconds(20);
        }

        auto next_wake = std::min(end, next_ping);
        int timeout_ms = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(next_wake - now).count());
        if (timeout_ms < 0) timeout_ms = 0;

        int r = ::poll(alive_pfds.data(), alive_pfds.size(), timeout_ms);
        if (r < 0) {
            int err = errno;
            if (err == EINTR) continue;
            std::cerr << "[FAIL] poll: " << std::error_code(err, std::generic_category()).message()
                      << "\n";
            break;
        }
        if (r > 0) {
            for (auto& p : alive_pfds) {
                if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) {
                    for (auto& c : conns) {
                        if (c.fd == p.fd && c.alive) {
                            c.alive = false;
                            break;
                        }
                    }
                } else if (p.revents & POLLIN) {
                    drain(p.fd);
                }
            }
        }
    }

    size_t alive_end = 0;
    for (auto& c : conns) {
        if (c.alive) alive_end++;
        if (c.fd >= 0) ::close(c.fd);
    }

    std::cout << "[PASS] connected=" << connected << "/" << N << " alive_end=" << alive_end
              << " pings=" << total_pings << " failed_sends=" << failed_sends
              << " hold_sec=" << hold_sec << "\n";

    if (alive_end == 0) return EXIT_FAILURE;
    return EXIT_SUCCESS;
}