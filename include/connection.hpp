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
    std::chrono::steady_clock::time_point last_activity() const { return last_activity_; }

    void on_readable(Broker& broker);
    void flush(Broker& broker);

    bool want_read() const;
    bool want_write() const;
    bool closed() const { return peer_closed_ && out_off_ >= out_.size(); }

    std::vector<uint8_t>& out_buffer() { return out_; }
    std::size_t out_size() const { return out_.size() - out_off_; }

   private:
    std::size_t pending_out() const { return out_.size() - out_off_; }
    void process_frames(Broker& broker);
    FileDescriptor fd_;
    FrameDecoder decoder_;
    std::vector<uint8_t> out_;
    std::size_t out_off_ = 0;
    uint64_t id_;
    std::chrono::steady_clock::time_point last_activity_;
    bool peer_closed_ = false;
};
}  // namespace aether