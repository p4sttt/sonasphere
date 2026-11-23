#pragma once

#include "bitvm/proto/graphdef.hpp"
#include "sona/client.hpp"

namespace sona
{

// indices refer to entries in the desired scene, never to server handles.
struct BufferRef {
    std::size_t index;
};
struct BusRef {
    std::size_t   index;
    std::uint16_t channel = 0;
};
struct Parameter {
    std::uint16_t                          index;
    std::variant<float, BufferRef, BusRef> value;
};
struct Trigger {
    std::size_t                definition;
    std::optional<std::size_t> group;
    std::vector<Parameter>     parameters;
};
struct Adjust {
    std::size_t            effect;
    std::vector<Parameter> parameters;
    float                  ramp_seconds = 0;
};
using MusicalEvent = std::variant<Trigger, Adjust>;
struct Scene {
    std::vector<proto::GraphDef>                               definitions;
    std::vector<std::variant<proto::BufAlloc, proto::BufLoad>> buffers;
    std::vector<proto::BusAlloc>                               buses;
    std::vector<std::optional<std::size_t>>                    parents;
    std::vector<Trigger>                                       effects;
};

// resource numbers assigned to a live scene or to a fresh offline score.
struct SceneHandles {
    proto::NodeId              root_ = proto::kRootGroup;
    std::vector<std::uint32_t> definitions_, buffers_, buses_;
    std::vector<proto::NodeId> groups_, effects_;

    Result<proto::NodeNew> voice (const Scene& scene, const Trigger& note) const;
    Result<proto::NodeSet> adjust (const Scene& scene, const Adjust& change) const;

private:
    Result<std::vector<proto::Pair>> resolve (
        const Scene&                  scene,
        const std::vector<Parameter>& params,
        std::size_t                   definition
    ) const;
};

enum class AttachMode {
    preserve,
    reset_range
};

class Session : private SceneHandles {
public:
    Session (ConnectionOptions options, Scene scene, AttachMode mode = AttachMode::preserve) :
        options_ (std::move (options)), scene_ (std::move (scene)), mode_ (mode) {}
    // reset_range requires a dedicated number and explicitly replaces its resources.
    Result<void> prepare ();
    Result<void> run_group (std::int64_t time, bool running);
    Result<void> finish_at (std::int64_t time);
    Result<bool> finished ();
    Result<void> close ();
    void
    disconnect () {
        if (client_) {
            client_->fd_.reset();
        }
    }
    Client*
    client () const {
        return client_ && client_->connected() ? client_.get() : nullptr;
    }
    Result<std::vector<std::uint32_t>>
    play (std::int64_t time, std::span<const MusicalEvent> events);

private:
    Result<void>            attach (bool same_server);
    Result<void>            restore ();
    Result<void>            create_root ();
    proto::NodeId           marker_     = 0;
    std::uint32_t           marker_def_ = 0;
    Result<void>            barrier ();
    Result<void>            release_partial ();
    bool                    uncertain_ = false;
    std::uint8_t            assigned_  = 0;
    Result<proto::NodeNew>  voice (const Trigger& note);
    ConnectionOptions       options_;
    Scene                   scene_;
    AttachMode              mode_;
    std::unique_ptr<Client> client_;
};
}  // namespace sona
