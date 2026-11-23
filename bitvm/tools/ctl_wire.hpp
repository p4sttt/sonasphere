#pragma once

#include "bitvm/proto/catalog.hpp"
#include "bitvm/proto/codec.hpp"
#include "bitvm/proto/transport.hpp"

#include <stdexcept>

namespace bitvm::ctl
{
inline proto::Hello
hello (std::uint8_t requested, std::uint32_t events) {
    proto::Hello result;
    result.name             = "bitvmctl";
    result.catalog_hash     = proto::catalog_hash();
    result.requested_client = requested;
    result.events           = events;
    return result;
}

inline const proto::Welcome&
welcome (const proto::Message& message, std::uint32_t seq) {
    const auto* w = std::get_if<proto::Welcome> (&message.body);
    if (message.seq != seq || !w || w->major != proto::kVersionMajor ||
        w->minor != proto::kVersionMinor || w->catalog_hash != proto::catalog_hash() ||
        !w->client_id || w->id_base != (std::uint32_t{ w->client_id } << proto::kClientIdShift) ||
        w->id_count != proto::kClientIdSize) {
        throw std::runtime_error ("server refused or returned an incompatible handshake");
    }
    return *w;
}

inline void
send (int fd, const proto::Message& message) {
    auto bytes = proto::encode (message);
    if (!bytes) {
        throw std::runtime_error (std::string (bytes.error().detail));
    }
    if (auto ok = proto::send_message (fd, *bytes); !ok) {
        throw std::runtime_error (ok.error().detail);
    }
}
}  // namespace bitvm::ctl
