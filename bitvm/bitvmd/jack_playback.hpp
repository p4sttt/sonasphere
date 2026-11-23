#pragma once

#include "server.hpp"

namespace bitvm
{
void serve_jack (
    const proto::Fd&                  listener,
    EngineConfig                      config,
    const std::string&                name,
    bool                              free_on_disconnect,
    bool                              trace,
    const volatile std::sig_atomic_t& stopping
);
}
