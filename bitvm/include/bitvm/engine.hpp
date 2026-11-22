#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>

#include "bitvm/proto/graphdef.hpp"
#include "bitvm/proto/messages.hpp"

namespace bitvm
{

struct EngineConfig {
    std::uint32_t sample_rate       = 48000;
    std::uint16_t block_size        = 64;
    std::uint16_t out_channels      = 2;
    std::uint32_t audio_buses       = 128;
    std::uint32_t control_buses     = 128;
    std::uint32_t max_nodes         = 1024;
    std::uint32_t queue_capacity    = 256;
    std::uint32_t max_buffers       = 64;
    std::uint64_t buffer_bytes      = 64 * 1024 * 1024;
    std::int64_t  late_tolerance_ns = 50000000;
};

struct EngineError {
    proto::ErrorCode code = proto::ErrorCode::internal;
    std::string      message;
    std::uint16_t    index = proto::kNoCommand;
};

/// fixed-size notification crossing from audio to control; converted to protocol events there.
struct Notification {
    enum class Kind : std::uint8_t {
        n_end,
        error,
        late
    };
    Kind             kind    = Kind::n_end;
    std::uint8_t     client  = 0;
    proto::NodeId    id      = 0;
    std::uint32_t    seq     = 0;
    std::uint16_t    index   = proto::kNoCommand;
    proto::Opcode    opcode  = proto::Opcode::node_new;
    proto::ErrorCode code    = proto::ErrorCode::ok;
    std::int64_t     late_ns = 0;
    bool             played  = false;
};

/// marks the immediate bundles accepted for one client when sync was requested.
struct SyncFence {
    std::uint8_t  client;
    std::uint64_t count;
};

/// prepares on one control thread and renders on one audio thread; no shared caller locks.
/// control methods may run concurrently with process(), except tree() and call() other
/// than status. frame() and status() read the last completed callback's audio counters.
class Engine {
public:
    explicit Engine (EngineConfig config = {});
    ~Engine ();
    Engine (const Engine&)            = delete;
    Engine& operator= (const Engine&) = delete;

    const EngineConfig& config () const noexcept;
    std::expected<proto::CallResult, EngineError>
    call (std::uint8_t client, const proto::CallCommand& command);
    std::expected<void, EngineError>
    submit (std::uint8_t client, std::uint32_t seq, const proto::Bundle& bundle);
    /// captures and polls the audio part of sync without blocking either thread.
    /// the server separately tracks earlier asynchronous resource calls.
    SyncFence sync_fence (std::uint8_t client) const noexcept;
    bool      sync_ready (SyncFence fence);
    /// interleaved output; size must be frames * out_channels; arbitrary callback sizes work.
    void process (std::span<float> output, std::uint32_t frames) noexcept;
    /// drains deferred deletion; only the control thread destroys prepared bundles and nodes.
    void              collect ();
    bool              pop_notification (Notification& notification) noexcept;
    std::uint64_t     frame () const noexcept;
    proto::StatusInfo status () const;
    std::expected<proto::TreeInfo, EngineError>
                           tree (proto::NodeId root = 0, std::uint16_t depth = 0) const;
    const proto::GraphDef* graph_definition (std::uint32_t def) const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace bitvm
