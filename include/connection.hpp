#pragma once
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "broker.hpp"
#include "file_descriptor.hpp"
#include "frame.hpp"

namespace aether {

class Connection {
   public:
    Connection(FileDescriptor fd, uint64_t id);

    uint64_t id() const { return id_; }
    int fd() const { return fd_.get(); }

    void on_readable(Broker& broker);

    bool want_read() const;
    bool want_write() const;

    std::vector<uint8_t>& out_buffer() { return out_; }

   private:
    FileDescriptor fd_;
    FrameDecoder decoder_;
    std::vector<uint8_t> out_;
    std::size_t out_off = 0;
    uint64_t id_;
    std::chrono::steady_clock::time_point last_activity_;
    bool peer_closed_ = false;
};
}  // namespace aether