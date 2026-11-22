#pragma once
#include <csignal>
#include "bitvm/proto/transport.hpp"
#include "playback.hpp"

namespace bitvm
{
void serve (
    const proto::Fd&                  listener,
    Engine&                           engine,
    Playback&                         playback,
    bool                              free_on_disconnect,
    bool                              trace,
    const volatile std::sig_atomic_t& stopping
);
}
