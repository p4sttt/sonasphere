#include "sona/session.hpp"
#include <algorithm>
#include <cmath>

namespace sona
{
Result<void>
Session::prepare () {
    if (mode_ == AttachMode::reset_range && !options_.requested_client) {
        return std::unexpected ("range reset requires an explicit client number");
    }
    if (client_ && client_->poll_events()) {
        auto live = [&] (auto id) {
            return client_->active (id);
        };
        if ((!root_ || (live (root_) && live (marker_))) && std::ranges::all_of (groups_, live) &&
            std::ranges::all_of (effects_, live)) {
            return {};
        }
    }
    disconnect();
    auto options = options_;
    if (assigned_) {
        options.requested_client = assigned_;
    }
    auto c = Client::connect (options);
    if (!c) {
        return std::unexpected (c.error());
    }
    bool same_server = client_ && client_->server_pid_ == (*c)->server_pid_ &&
                       client_->socket_device_ == (*c)->socket_device_ &&
                       client_->socket_inode_ == (*c)->socket_inode_;
    if ((mode_ == AttachMode::reset_range || same_server) &&
        (*c)->welcome().client_id != options.requested_client) {
        return std::unexpected ("scene client number is in use");
    }
    if (same_server && uncertain_ && mode_ == AttachMode::preserve) {
        return std::unexpected ("unconfirmed resource operation on this daemon");
    }
    if (same_server) {
        (*c)->offset_ = client_->offset_;
    }
    assigned_ = (*c)->welcome().client_id;
    client_   = std::move (*c);
    if (!same_server) {
        root_      = proto::kRootGroup;
        uncertain_ = false;
    }
    auto ok = attach (same_server);
    if (!ok) {
        disconnect();
    }
    return ok;
}

Result<void>
Session::attach (bool same_server) {
    if (mode_ == AttachMode::reset_range) {
        if (auto reset = client_->call (proto::ClientReset{}); !reset) {
            return std::unexpected (reset.error());
        }
        client_->take_events();
    } else {
        auto result = client_->call (proto::Tree{});
        if (!result) {
            return std::unexpected (result.error());
        }
        const auto& tree = std::get<proto::TreeInfo> (*result);
        if (tree.truncated) {
            return std::unexpected ("cannot identify live nodes in a truncated tree");
        }
        for (const auto& e : tree.entries) {
            if ((e.id >> proto::kClientIdShift) == assigned_) {
                client_->retain_id (e.id);
                client_->active_.insert (e.id);
            }
        }
        auto marker = std::ranges::find (tree.entries, marker_, &proto::TreeEntry::id);
        if (same_server && root_ && marker != tree.entries.end() && marker->parent == root_ &&
            marker->kind == proto::NodeKind::synth && marker->def == marker_def_) {
            for (auto id : groups_) {
                if (!client_->active (id)) {
                    return std::unexpected ("scene group is missing");
                }
            }
            for (std::size_t i = 0; i < effects_.size(); ++i) {
                auto e = std::ranges::find (tree.entries, effects_[i], &proto::TreeEntry::id);
                if (e == tree.entries.end() || e->kind != proto::NodeKind::synth ||
                    e->def != definitions_[scene_.effects[i].definition]) {
                    return std::unexpected ("scene effect is missing");
                }
            }
            return {};
        }
        root_ = proto::kRootGroup;
    }
    auto ok = restore();
    if (!ok) {
        if (mode_ == AttachMode::reset_range) {
            if (client_->connected()) {
                (void)client_->call (proto::ClientReset{});
            }
        } else {
            bool cleaned = client_->connected() && release_partial();
            uncertain_   = uncertain_ || !cleaned;
        }
    }
    return ok;
}

Result<void>
Session::run_group (std::int64_t time, bool running) {
    if (!root_ || !client())
        return std::unexpected ("session has no private root");
    auto sent = client_->send ({ time, { proto::NodeRun{ root_, running } } });
    if (!sent)
        return std::unexpected (sent.error());
    return {};
}
Result<void>
Session::finish_at (std::int64_t time) {
    if (!client() || !root_)
        return std::unexpected ("session has no private group");
    auto sent = client_->send ({ time, { proto::NodeFree{ { root_ } } } });
    if (!sent)
        return std::unexpected (sent.error());
    return {};
}
Result<bool>
Session::finished () {
    if (!client())
        return std::unexpected ("session is disconnected");
    if (auto ok = client_->poll_events(); !ok)
        return std::unexpected (ok.error());
    if (!client_->active (root_)) {
        root_ = proto::kRootGroup;
        return true;
    }
    for (auto& event : client_->take_events()) {
        if (event.missed)
            return std::unexpected ("lost scene retirement notification");
        if (auto late = std::get_if<proto::Late> (&event.data); late && late->dropped)
            return std::unexpected ("late scene retirement");
        if (auto e = std::get_if<proto::ErrorEvent> (&event.data))
            return std::unexpected (e->message);
    }
    return false;
}
Result<void>
Session::close () {
    if (!client())
        return std::unexpected ("session is disconnected");
    auto ok = release_partial();
    disconnect();
    return ok;
}
Result<void>
Session::release_partial () {
    if (root_) {
        if (auto r = client_->send ({ 0, { proto::NodeFree{ { root_ } } } }); !r) {
            return std::unexpected (r.error());
        }
        if (auto r = barrier(); !r) {
            return r;
        }
        root_ = proto::kRootGroup;
    }
    for (auto def : definitions_) {
        if (auto r = client_->call (proto::DefFree{ def }); !r) {
            return std::unexpected (r.error());
        }
    }
    for (auto buf : buffers_) {
        if (auto r = client_->call (proto::BufFree{ buf }); !r) {
            return std::unexpected (r.error());
        }
    }
    for (std::size_t i = 0; i < buses_.size(); ++i) {
        if (auto r = client_->call (proto::BusFree{ scene_.buses[i].kind, buses_[i] }); !r) {
            return std::unexpected (r.error());
        }
    }
    return {};
}

// a freed definition stays alive in its paused marker, and its number is never reissued.
// this distinguishes a surviving scene from a reused group id on the same daemon.
Result<void>
Session::create_root () {
    proto::GraphDef graph;
    graph.name = "sona_session";
    auto bytes = proto::encode_graph (graph);
    if (!bytes) {
        return std::unexpected (bytes.error().message);
    }
    auto loaded = client_->call (proto::DefLoad{ std::move (*bytes) });
    if (!loaded) {
        return std::unexpected (loaded.error());
    }
    marker_def_ = std::get<proto::DefLoaded> (*loaded).def;
    // include the definition in rollback until the marker holds the final reference.
    definitions_.push_back (marker_def_);
    auto group  = client_->reserve_node();
    auto marker = client_->reserve_node();
    if (!group || !marker) {
        return std::unexpected ("no ids for scene root");
    }
    auto r = client_->send (
        { 0,
          { proto::GroupNew{ *group, proto::AddAction::tail, proto::kRootGroup },
            proto::NodeNew{ *marker, marker_def_, proto::AddAction::tail, *group, true, {} } } }
    );
    if (!r) {
        return std::unexpected (r.error());
    }
    if (auto ok = barrier(); !ok) {
        return ok;
    }
    client_->retain_id (*group);
    client_->retain_id (*marker);
    root_   = *group;
    marker_ = *marker;
    if (auto freed = client_->call (proto::DefFree{ marker_def_ }); !freed) {
        return std::unexpected (freed.error());
    }
    definitions_.clear();
    return {};
}

Result<void>
Session::restore () {
    definitions_.clear();
    buffers_.clear();
    buses_.clear();
    groups_.clear();
    effects_.clear();
    if (mode_ == AttachMode::preserve) {
        if (auto ok = create_root(); !ok) {
            return ok;
        }
    }
    for (const auto& def : scene_.definitions) {
        if (auto ok = proto::validate (def); !ok) {
            return std::unexpected (ok.error().message);
        }
        auto bytes = proto::encode_graph (def);
        if (!bytes) {
            return std::unexpected (bytes.error().message);
        }
        auto r = client_->call (proto::DefLoad{ std::move (*bytes) });
        if (!r) {
            return std::unexpected (r.error());
        }
        definitions_.push_back (std::get<proto::DefLoaded> (*r).def);
    }
    for (const auto& buffer : scene_.buffers) {
        auto r = std::visit (
            [&] (const auto& command) {
                return client_->call (command);
            },
            buffer
        );
        if (!r) {
            return std::unexpected (r.error());
        }
        if (auto b = std::get_if<proto::BufLoaded> (&*r)) {
            buffers_.push_back (b->buf);
        } else {
            buffers_.push_back (std::get<proto::BufAllocated> (*r).buf);
        }
    }
    for (auto bus : scene_.buses) {
        auto r = client_->call (bus);
        if (!r) {
            return std::unexpected (r.error());
        }
        buses_.push_back (std::get<proto::BusAllocated> (*r).base);
    }
    proto::Bundle structure;
    for (auto parent : scene_.parents) {
        if (parent && *parent >= groups_.size()) {
            return std::unexpected ("group requires an earlier parent");
        }
        auto id = client_->reserve_node();
        if (!id) {
            return std::unexpected (id.error());
        }
        structure.commands.push_back (
            proto::GroupNew{ *id, proto::AddAction::tail, parent ? groups_[*parent] : root_ }
        );
        groups_.push_back (*id);
    }
    for (const auto& effect : scene_.effects) {
        auto node = voice (effect);
        if (!node) {
            return std::unexpected (node.error());
        }
        node->add = proto::AddAction::tail;
        effects_.push_back (node->id);
        structure.commands.push_back (std::move (*node));
    }
    if (structure.commands.empty()) {
        return {};
    }
    if (auto seq = client_->send (structure); !seq) {
        return std::unexpected (seq.error());
    }
    for (auto id : groups_) {
        client_->retain_id (id);
    }
    for (auto id : effects_) {
        client_->retain_id (id);
    }
    return barrier();
}

Result<void>
Session::barrier () {
    if (auto sync = client_->call (proto::Sync{}); !sync) {
        return std::unexpected (sync.error());
    }
    for (auto& e : client_->take_events()) {
        if (auto err = std::get_if<proto::ErrorEvent> (&e.data)) {
            return std::unexpected (err->message);
        }
        if (e.missed) {
            uncertain_ = true;
            return std::unexpected ("incomplete scene");
        }
    }
    // the last error or end could itself have been lost.
    auto status = client_->call (proto::Status{});
    if (!status) {
        return std::unexpected (status.error());
    }
    if (std::get<proto::StatusInfo> (*status).events_dropped) {
        uncertain_ = true;
        return std::unexpected ("lost scene notifications");
    }
    return {};
}
}  // namespace sona
