#include <cmath>
#include "sona/session.hpp"

namespace sona
{
Result<std::vector<proto::Pair>>
SceneHandles::resolve (
    const Scene&                  scene,
    const std::vector<Parameter>& params,
    std::size_t                   def
) const {
    std::vector<proto::Pair> result;
    for (const auto& p : params) {
        if (p.index >= scene.definitions[def].params.size()) {
            return std::unexpected ("unknown graph parameter");
        }
        float value;
        if (auto ref = std::get_if<BufferRef> (&p.value)) {
            if (ref->index >= buffers_.size()) {
                return std::unexpected ("unknown buffer");
            }
            value = static_cast<float> (buffers_[ref->index]);
        } else if (auto bus = std::get_if<BusRef> (&p.value)) {
            if (bus->index >= buses_.size() || bus->channel >= scene.buses[bus->index].count) {
                return std::unexpected ("unknown bus channel");
            }
            value = static_cast<float> (buses_[bus->index] + bus->channel);
        } else {
            value = std::get<float> (p.value);
        }
        if (!std::isfinite (value)) {
            return std::unexpected ("non-finite parameter");
        }
        result.push_back ({ p.index, value });
    }
    return result;
}
Result<proto::NodeNew>
SceneHandles::voice (const Scene& scene, const Trigger& note) const {
    if (note.definition >= definitions_.size() || (note.group && *note.group >= groups_.size())) {
        return std::unexpected ("unknown instrument or group");
    }
    auto p = resolve (scene, note.parameters, note.definition);
    if (!p) {
        return std::unexpected (p.error());
    }
    return proto::NodeNew{ 0,
                           definitions_[note.definition],
                           proto::AddAction::head,
                           note.group ? groups_[*note.group] : root_,
                           false,
                           std::move (*p) };
}
Result<proto::NodeNew>
Session::voice (const Trigger& note) {
    auto node = SceneHandles::voice (scene_, note);
    if (!node)
        return node;
    auto id = client_->reserve_node();
    if (!id) {
        return std::unexpected (id.error());
    }
    node->id = *id;
    return node;
}
Result<proto::NodeSet>
SceneHandles::adjust (const Scene& scene, const Adjust& adj) const {
    if (adj.effect >= effects_.size())
        return std::unexpected ("unknown effect");
    auto p = resolve (scene, adj.parameters, scene.effects[adj.effect].definition);
    if (!p)
        return std::unexpected (p.error());
    return proto::NodeSet{ effects_[adj.effect],
                           adj.ramp_seconds,
                           proto::Curve::lin,
                           std::move (*p) };
}
Result<std::vector<std::uint32_t>>
Session::play (std::int64_t time, std::span<const MusicalEvent> events) {
    if (!client_ || !client_->connected()) {
        return std::unexpected ("session is disconnected");
    }
    proto::Bundle              bundle{ time, {} };
    std::vector<proto::NodeId> reservations;
    struct Cleanup {
        Client&                     client;
        std::vector<proto::NodeId>& ids;
        ~Cleanup () {
            for (auto id : ids) {
                client.cancel_reservation (id);
            }
        }
    } cleanup{ *client_, reservations };
    for (const auto& event : events) {
        if (auto note = std::get_if<Trigger> (&event)) {
            auto n = voice (*note);
            if (!n) {
                return std::unexpected (n.error());
            }
            reservations.push_back (n->id);
            bundle.commands.push_back (std::move (*n));
        } else {
            auto command = adjust (scene_, std::get<Adjust> (event));
            if (!command)
                return std::unexpected (command.error());
            bundle.commands.push_back (std::move (*command));
        }
    }
    return client_->send (bundle);
}
}  // namespace sona
