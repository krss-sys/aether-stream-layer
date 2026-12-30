#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <iostream>
#include <thread>
#include <vector>

#include "config.hpp"
#include "frame.hpp"

namespace {
const std::vector<uint8_t> kPingPayload = {0x04, 0x00, 0x00};
const std::vector<uint8_t> kPingResponse = {0x00, 0x00, 0x00, 0x01, 0x00};
}  // namespace

int connect_to_server() {
    int sock = ::socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) {
        std::cerr << "[ERROR] Cannot create socket\n";
        return -1;
    }

    sockaddr_in serv_addr{};
    serv_addr.sin_family = AF_INET;
    serv_addr.sin_port = htons(aether::config::kDefaultPort);
    inet_pton(AF_INET, "127.0.0.1", &serv_addr.sin_addr);

    if (::connect(sock, reinterpret_cast<struct sockaddr*>(&serv_addr), sizeof(serv_addr)) < 0) {
        std::cerr << "[ERROR] Connection failed to server\n";
        close(sock);
        return -1;
    }
    return sock;
}

bool read_exact(int sock, std::vector<uint8_t>& out, size_t n) {
    out.resize(n);
    size_t got = 0;
    while (got < n) {
        ssize_t r = ::recv(sock, out.data() + got, n - got, 0);
        if (r <= 0) {
            return false;
        }
        got += static_cast<size_t>(r);
    }
    return true;
}

bool ping_once() {
    int sock = connect_to_server();
    if (sock < 0) return false;
    auto ping_frame = aether::encode_frame(kPingPayload);
    if (::send(sock, ping_frame.data(), ping_frame.size(), 0) !=
        static_cast<ssize_t>(ping_frame.size())) {
        close(sock);
        return false;
    }
    std::vector<uint8_t> resp;
    bool ok = read_exact(sock, resp, kPingResponse.size()) && resp == kPingResponse;
    close(sock);
    return ok;
}

bool run_coalescing_test() {
    std::cout << "[TEST 1] Running Packet Coalescing Test...\n";
    int sock = connect_to_server();
    if (sock < 0) {
        return false;
    }

    auto ping_frame = aether::encode_frame(kPingPayload);
    std::vector<uint8_t> big_buffer;
    for (int i = 0; i < 3; ++i) {
        big_buffer.insert(big_buffer.end(), ping_frame.begin(), ping_frame.end());
    }

    ssize_t sent = ::send(sock, big_buffer.data(), big_buffer.size(), 0);
    if (sent != static_cast<ssize_t>(big_buffer.size())) {
        std::cerr << "[ERROR] Send failed\n";
        close(sock);
        return false;
    }

    bool ok = true;
    for (int i = 0; i < 3; ++i) {
        std::vector<uint8_t> resp;
        if (!read_exact(sock, resp, kPingResponse.size())) {
            std::cerr << "[ERROR] Recv failed for response " << i << "\n";
            ok = false;
            break;
        }
        if (resp != kPingResponse) {
            std::cerr << "[FAIL] Response " << i << " mismatch\n";
            ok = false;
            break;
        }
    }

    if (ok) {
        std::cout << "[PASS] Coalesced 3 PING frames, got 3 kOk responses\n";
    }

    close(sock);
    return ok;
}

bool run_fragmentation_test() {
    std::cout << "\n[TEST 2] Running Packet Fragmentation Test...\n";
    int sock = connect_to_server();
    if (sock < 0) {
        return false;
    }

    int flag = 1;
    if (setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &flag, sizeof(flag)) < 0) {
        std::cerr << "[WARN] Failed to set TCP_NODELAY\n";
    }

    auto ping_frame = aether::encode_frame(kPingPayload);
    std::cout << "[INFO] Sending " << ping_frame.size()
              << " bytes, 1 byte at a time (50ms delay)...\n";

    bool ok = true;
    for (size_t i = 0; i < ping_frame.size(); ++i) {
        ssize_t sent = ::send(sock, &ping_frame[i], 1, 0);
        if (sent <= 0) {
            std::cerr << "[ERROR] Send failed at byte " << i << "\n";
            ok = false;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    if (!ok) {
        close(sock);
        return false;
    }

    std::vector<uint8_t> resp;
    if (!read_exact(sock, resp, kPingResponse.size())) {
        std::cerr << "[ERROR] Recv failed\n";
        close(sock);
        return false;
    }

    if (resp == kPingResponse) {
        std::cout << "[PASS] Fragmented PING frame reassembled, got kOk\n";
    } else {
        std::cerr << "[FAIL] Response mismatch\n";
        ok = false;
    }

    close(sock);
    return ok;
}

bool run_malicious_test() {
    std::cout << "\n[TEST 3] Running Packet Malicious Test...\n";
    int sock = connect_to_server();
    if (sock < 0) {
        return false;
    }

    std::vector<uint8_t> bad_frame = {0xFF, 0xFF, 0xFF, 0xFF, 'a', 'b'};
    ssize_t sent = ::send(sock, bad_frame.data(), bad_frame.size(), 0);
    if (sent < 0) {
        std::cerr << "[ERROR] Send malicious frame failed\n";
        ::close(sock);
        return false;
    }
    std::cout << "Sent bad frame (len = 0xFFFFFFFF)\n";

    char buf[16];
    ssize_t n = recv(sock, buf, sizeof(buf), 0);
    std::this_thread::sleep_for(std::chrono::seconds(2));
    ::close(sock);

    if (n == 0) {
        std::cout << "[PASS] Server closed the connection (defense succeeded)\n";
        return true;
    }
    if (n < 0) {
        std::cout << "[PASS] Server closed the connection (recv error)\n";
        return true;
    }
    std::cerr << "[FAIL] Server is still open (n = " << n << ")\n";
    return false;
}

bool run_rst_test() {
    std::cout << "\n[TEST 4] Running Client RST Test...\n";
    int sock = connect_to_server();
    if (sock < 0) {
        return false;
    }

    auto ping_frame = aether::encode_frame(kPingPayload);
    if (::send(sock, ping_frame.data(), ping_frame.size(), 0) !=
        static_cast<ssize_t>(ping_frame.size())) {
        std::cerr << "[ERROR] Send PING failed\n";
        close(sock);
        return false;
    }

    std::vector<uint8_t> resp;
    if (!read_exact(sock, resp, kPingResponse.size()) || resp != kPingResponse) {
        std::cerr << "[ERROR] PING response failed\n";
        close(sock);
        return false;
    }

    struct linger lg{};
    lg.l_onoff = 1;
    lg.l_linger = 0;
    if (setsockopt(sock, SOL_SOCKET, SO_LINGER, &lg, sizeof(lg)) < 0) {
        std::cerr << "[ERROR] setsockopt SO_LINGER failed\n";
        close(sock);
        return false;
    }
    close(sock);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    if (!ping_once()) {
        std::cerr << "[FAIL] Server did not respond after RST\n";
        return false;
    }
    std::cout << "[PASS] Server survived client RST\n";
    return true;
}

bool run_half_close_test() {
    std::cout << "\n[TEST 5] Running Half-Close After Request Test...\n";
    int sock = connect_to_server();
    if (sock < 0) {
        return false;
    }

    auto ping_frame = aether::encode_frame(kPingPayload);
    if (::send(sock, ping_frame.data(), ping_frame.size(), 0) !=
        static_cast<ssize_t>(ping_frame.size())) {
        std::cerr << "[ERROR] Send PING failed\n";
        close(sock);
        return false;
    }

    if (::shutdown(sock, SHUT_WR) < 0) {
        std::cerr << "[ERROR] shutdown(SHUT_WR) failed\n";
        close(sock);
        return false;
    }

    std::vector<uint8_t> resp;
    if (!read_exact(sock, resp, kPingResponse.size()) || resp != kPingResponse) {
        std::cerr << "[FAIL] No response after half-close\n";
        close(sock);
        return false;
    }

    close(sock);
    std::cout << "[PASS] Server replied after client half-close\n";
    return true;
}

bool run_slow_reader_test() {
    std::cout << "\n[TEST 6] Running Slow Reader Test...\n";
    int sock = connect_to_server();
    if (sock < 0) {
        return false;
    }

    auto ping_frame = aether::encode_frame(kPingPayload);
    const int kCount = 1000;
    std::vector<uint8_t> batch;
    batch.reserve(ping_frame.size() * static_cast<size_t>(kCount));
    for (int i = 0; i < kCount; ++i) {
        batch.insert(batch.end(), ping_frame.begin(), ping_frame.end());
    }

    size_t sent_total = 0;
    while (sent_total < batch.size()) {
        ssize_t n = ::send(sock, batch.data() + sent_total, batch.size() - sent_total, 0);
        if (n <= 0) {
            std::cerr << "[ERROR] Send failed after " << sent_total << " bytes\n";
            close(sock);
            return false;
        }
        sent_total += static_cast<size_t>(n);
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    close(sock);

    if (!ping_once()) {
        std::cerr << "[FAIL] Server did not respond after slow reader\n";
        return false;
    }
    std::cout << "[PASS] Server survived slow reader (" << kCount << " requests, no reads)\n";
    return true;
}

int main() {
    std::cout << "=== AETHER FRAME TORTURE TEST ===\n";

    bool all_pass = true;
    if (!run_coalescing_test()) all_pass = false;
    if (!run_fragmentation_test()) all_pass = false;
    if (!run_malicious_test()) all_pass = false;
    if (!run_rst_test()) all_pass = false;
    if (!run_half_close_test()) all_pass = false;
    if (!run_slow_reader_test()) all_pass = false;

    if (all_pass) {
        std::cout << "\n[ALL PASS] All tests passed!\n";
        return EXIT_SUCCESS;
    }
    std::cout << "[SOME FAIL] Some tests failed!\n";
    return EXIT_FAILURE;
}