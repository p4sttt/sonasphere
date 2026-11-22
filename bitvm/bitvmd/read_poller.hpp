#pragma once

#include <array>
#include <span>
#include "bitvm/proto/transport.hpp"

namespace bitvm
{
// registrations disappear on close. a null token identifies the listener.
class ReadPoller {
public:
    ReadPoller ();
    void             watch (int fd, void* token);
    void             pause (int fd);
    std::span<void*> ready ();

private:
    proto::Fd             poller_;
    std::array<void*, 64> tokens_{};
};
}  // namespace bitvm
