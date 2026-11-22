#include "bitvm/engine.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <exception>
#include <limits>
#include <optional>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>
#include "bitvm/sample.hpp"

#include "bitvm/buses.hpp"
#include "bitvm/graph.hpp"
#include "bitvm/proto/codec.hpp"
#include "bitvm/proto/validate.hpp"
#include "bitvm/spsc.hpp"
#include "bitvm/time_map.hpp"
#include "node_tree.hpp"

namespace bitvm
{
namespace
{
using detail::Node;
using detail::NodeTree;
using proto::ErrorCode;
using proto::NodeId;

std::unexpected<EngineError>
fail (ErrorCode code, std::string message, std::uint16_t index = proto::kNoCommand) {
    return std::unexpected (EngineError{ code, std::move (message), index });
}

EngineConfig
checked_config (EngineConfig config) {
    if (config.sample_rate == 0 || config.sample_rate > 768000 || config.block_size == 0 ||
        config.out_channels == 0 || config.out_channels > 64 ||
        config.audio_buses < config.out_channels || config.audio_buses >= (1U << 24) ||
        config.control_buses >= (1U << 24) || config.max_nodes == 0 || config.max_nodes > 65536 ||
        config.queue_capacity == 0 || config.queue_capacity > 65536 || config.max_buffers > 65536 ||
        config.late_tolerance_ns < 0) {
        throw std::invalid_argument ("invalid engine configuration");
    }
    return config;
}

struct PreparedCommand {
    proto::RtCommand      command;
    std::unique_ptr<Node> node;
};
struct PreparedBundle {
    std::uint64_t                session        = 0;
    std::uint8_t                 client         = 0;
    std::uint32_t                seq            = 0;
    std::int64_t                 time           = 0;
    std::uint64_t                target         = 0;
    std::int64_t                 effective_time = 0;
    std::uint64_t                order          = 0;
    std::vector<PreparedCommand> commands;
    std::vector<NodeId>          created;
};
struct Later {
    bool
    operator() (const PreparedBundle* lhs, const PreparedBundle* rhs) const noexcept {
        if (lhs->target != rhs->target) {
            return lhs->target > rhs->target;
        }
        if (lhs->effective_time != rhs->effective_time) {
            return lhs->effective_time > rhs->effective_time;
        }
        return lhs->order > rhs->order;
    }
};
struct AudioCounters {
    std::int64_t  now_ns         = 0;
    std::uint64_t frame          = 0;
    std::uint32_t nodes          = 0;
    std::uint32_t groups         = 1;
    std::uint64_t skipped        = 0;
    std::uint64_t late_played    = 0;
    std::uint64_t late_dropped   = 0;
    std::uint64_t events_dropped = 0;
};

// each thread owns one slot. an exchange transfers ownership of the spare slot.
class StatusSnapshots {
public:
    void
    publish (AudioCounters counters) noexcept {
        slots_[writer_] = counters;
        writer_         = spare_.exchange (writer_ | kUnread, std::memory_order_acq_rel) & ~kUnread;
    }

    const AudioCounters&
    latest () noexcept {
        if ((spare_.load (std::memory_order_relaxed) & kUnread) != 0) {
            reader_ = spare_.exchange (reader_, std::memory_order_acq_rel) & ~kUnread;
        }
        return slots_[reader_];
    }

private:
    static constexpr unsigned kUnread = 4;
    static_assert (std::atomic<unsigned>::is_always_lock_free);
    std::array<AudioCounters, 3> slots_{};
    unsigned                     reader_ = 0;
    unsigned                     writer_ = 1;
    std::atomic<unsigned>        spare_{ 2 };
};

struct Definition {
    std::shared_ptr<const CompiledGraph> graph;
    std::uint8_t                         owner = 0;
};
struct Allocation {
    std::uint32_t count = 0;
    std::uint8_t  owner = 0;
};
struct Buffer {
    std::vector<float> samples;
    std::uint8_t       owner = 0;
};
}  // namespace

struct Engine::Impl {
    explicit Impl (EngineConfig value) :
        config (checked_config (value)),
        buses (config.audio_buses, config.control_buses, config.block_size),
        clock (config.sample_rate),
        node_tree (config.max_nodes),
        incoming (config.queue_capacity),
        completed (config.queue_capacity),
        retired (config.max_nodes),
        notifications (config.max_nodes + config.queue_capacity * 2),
        audio_alloc (config.audio_buses),
        control_alloc (config.control_buses),
        buffers (config.max_buffers),
        sample_views (config.max_buffers) {
        scheduled.reserve (config.queue_capacity);
        for (std::uint32_t i = 0; i < config.out_channels; ++i) {
            audio_alloc[i] = { 1, 255 };
        }
    }

    ~Impl () {
        node_tree.clear (&node_tree.root(), { nullptr, [] (void*, Node* node) noexcept {
                                                 delete node;
                                             } });
        Node*           node   = nullptr;
        PreparedBundle* bundle = nullptr;
        while (incoming.try_pop (bundle)) {
            delete bundle;
        }
        for (auto* pending : scheduled) {
            delete pending;
        }
        while (completed.try_pop (bundle)) {
            delete bundle;
        }
        while (retired.try_pop (node)) {
            delete node;
        }
    }

    EngineConfig                                  config;
    Buses                                         buses;
    TimeMap                                       clock;
    NodeTree                                      node_tree;
    SpscQueue<PreparedBundle*>                    incoming;
    SpscQueue<PreparedBundle*>                    completed;
    SpscQueue<Node*>                              retired;
    SpscQueue<Notification>                       notifications;
    std::vector<PreparedBundle*>                  scheduled;
    std::unordered_map<std::uint32_t, Definition> definitions;
    std::vector<Allocation>                       audio_alloc;
    std::vector<Allocation>                       control_alloc;
    std::vector<Buffer>                           buffers;
    std::vector<SampleView>                       sample_views;
    std::uint64_t                                 generation     = 0;
    std::uint64_t                                 effect_used    = 0;
    std::uint64_t                                 buffer_used    = 0;
    std::uint32_t                                 next_def       = 1;
    std::uint64_t                                 order          = 0;
    std::size_t                                   owned_nodes    = 0;
    std::size_t                                   owned_bundles  = 0;
    std::uint64_t                                 frame          = 0;
    std::uint64_t                                 skipped        = 0;
    std::uint64_t                                 late_played    = 0;
    std::uint64_t                                 late_dropped   = 0;
    std::uint64_t                                 events_dropped = 0;

    StatusSnapshots snapshots;
    bool            live = false;
    enum class Maintenance {
        idle,
        tree,
        reset,
        clear_buses,
        publish_buffer,
        executing
    };
    std::atomic<Maintenance>   maintenance{ Maintenance::idle };
    proto::Tree                query{};
    proto::TreeInfo            tree_result;
    bool                       tree_found = false;
    std::vector<std::uint32_t> clearing;
    std::uint8_t               resetting = 0;

    std::size_t buffer_id = 0;
    SampleView  new_view{};

    bool
    publish_buffer (std::size_t id, SampleView view) {
        buffer_id = id;
        new_view  = view;
        return maintain (Maintenance::publish_buffer);
    }

    bool
    maintain (Maintenance task) {
        if (!live) {
            apply_maintenance (task);
            return true;
        }
        maintenance.store (task, std::memory_order_release);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds (2);
        while (maintenance.load (std::memory_order_acquire) != Maintenance::idle) {
            if (std::chrono::steady_clock::now() >= deadline) {
                auto expected = task;
                if (maintenance.compare_exchange_strong (expected, Maintenance::idle)) {
                    return false;
                }
            }
            std::this_thread::sleep_for (std::chrono::microseconds (100));
        }
        return true;
    }
    void
    service () noexcept {
        auto task = maintenance.load (std::memory_order_acquire);
        if (task != Maintenance::idle &&
            maintenance.compare_exchange_strong (task, Maintenance::executing)) {
            apply_maintenance (task);
            publish_status();
            maintenance.store (Maintenance::idle, std::memory_order_release);
        }
    }
    void apply_maintenance (Maintenance task) noexcept;

    std::array<std::uint64_t, 256> immediate_submitted{};
    std::array<std::uint64_t, 256> immediate_completed{};

    void
    publish_status () noexcept {
        snapshots.publish (
            { clock.ns_at (frame),
              frame,
              node_tree.node_count(),
              node_tree.group_count(),
              skipped,
              late_played,
              late_dropped,
              events_dropped }
        );
    }

    Node*
    find (NodeId id) const noexcept {
        return node_tree.find (id);
    }

    void
    notify (const Notification& event) noexcept {
        if (!notifications.try_push (event)) {
            ++events_dropped;
        }
    }

    static void
    retire_node (void* context, Node* node) noexcept {
        auto&        state = *static_cast<Impl*> (context);
        Notification event;
        event.kind   = Notification::Kind::n_end;
        event.client = static_cast<std::uint8_t> (node->id >> proto::kClientIdShift);
        event.id     = node->id;
        state.notify (event);
        // every allocated node has one reserved slot in the reverse queue.
        if (!state.retired.try_push (node)) {
            std::terminate();
        }
    }

    NodeTree::RemovalSink
    removal_sink () noexcept {
        return { this, &Impl::retire_node };
    }

    void
    remove (Node* node) noexcept {
        node_tree.erase_subtree (node, removal_sink());
    }

    ErrorCode
    execute (PreparedCommand& prepared) noexcept {
        return std::visit (
            [&] (const auto& command) -> ErrorCode {
                using T = std::decay_t<decltype (command)>;
                if constexpr (std::is_same_v<T, proto::NodeNew> ||
                              std::is_same_v<T, proto::GroupNew>) {
                    const auto error = node_tree.insert (
                        prepared.node.get(),
                        command.add,
                        command.target,
                        removal_sink()
                    );
                    if (error != ErrorCode::ok) {
                        return error;
                    }
                    static_cast<void> (prepared.node.release());
                } else if constexpr (std::is_same_v<T, proto::NodeFree>) {
                    for (auto id : command.ids) {
                        if (auto* node = find (id)) {
                            remove (node);
                        } else {
                            ++skipped;
                        }
                    }
                } else if constexpr (std::is_same_v<T, proto::CbusSet>) {
                    for (std::size_t i = 0; i < command.values.size(); ++i) {
                        buses.write_control (
                            command.index + static_cast<std::uint32_t> (i),
                            command.values[i]
                        );
                    }
                } else {
                    auto* node = find (command.id);
                    if (!node) {
                        ++skipped;
                        return ErrorCode::ok;
                    }
                    if constexpr (std::is_same_v<T, proto::NodeSet>) {
                        if (!node->synth) {
                            ++skipped;
                            return ErrorCode::ok;
                        }
                        for (const auto& pair : command.params) {
                            if (pair.index >= node->synth->param_count()) {
                                return ErrorCode::invalid_arg;
                            }
                        }
                        const auto duration = static_cast<std::uint64_t> (
                            std::ceil (static_cast<double> (command.ramp) * config.sample_rate)
                        );
                        for (const auto& pair : command.params) {
                            node->synth->set_param (pair.index, pair.value, duration);
                        }
                    } else if constexpr (std::is_same_v<T, proto::NodeRun>) {
                        node->running = command.run;
                    } else if constexpr (std::is_same_v<T, proto::GroupClear>) {
                        if (node->synth) {
                            ++skipped;
                            return ErrorCode::ok;
                        }
                        node_tree.clear (node, removal_sink());
                    } else if constexpr (std::is_same_v<T, proto::NodeMove>) {
                        return node_tree.move (node, command.add, command.target);
                    }
                }
                return ErrorCode::ok;
            },
            prepared.command
        );
    }

    void
    receive () noexcept {
        PreparedBundle* bundle = nullptr;
        for (std::size_t count = 0; count < config.queue_capacity && incoming.try_pop (bundle);
             ++count) {
            bundle->target =
                bundle->time == 0 ?
                    frame + (config.block_size - frame % config.block_size) % config.block_size :
                    clock.frame_at (bundle->time);
            bundle->effective_time =
                bundle->time == 0 ? clock.ns_at (bundle->target) : bundle->time;
            scheduled.push_back (bundle);
            std::push_heap (scheduled.begin(), scheduled.end(), Later{});
        }
    }

    void
    apply_due () noexcept {
        while (!scheduled.empty() && scheduled.front()->target <= frame) {
            std::pop_heap (scheduled.begin(), scheduled.end(), Later{});
            auto* bundle = scheduled.back();
            scheduled.pop_back();
            bool dropped = false;
            if (bundle->time != 0 &&
                (bundle->target < frame || (frame == 0 && bundle->time < clock.ns_at (0)))) {
                const auto late = clock.ns_at (frame) - bundle->time;
                dropped         = late > config.late_tolerance_ns;
                if (dropped) {
                    ++late_dropped;
                } else {
                    ++late_played;
                }
                Notification event;
                event.kind    = Notification::Kind::late;
                event.client  = bundle->client;
                event.seq     = bundle->seq;
                event.session = bundle->session;
                event.late_ns = late;
                event.played  = !dropped;
                notify (event);
            }
            if (!dropped) {
                for (std::size_t i = 0; i < bundle->commands.size(); ++i) {
                    auto&      command = bundle->commands[i];
                    const bool creates = command.node != nullptr;
                    const auto id      = creates ? command.node->id : 0;
                    auto       error   = execute (command);
                    if (error != ErrorCode::ok) {
                        for (auto it = bundle->created.rbegin(); it != bundle->created.rend();
                             ++it) {
                            if (auto* node = find (*it)) {
                                remove (node);
                            }
                        }
                        Notification event;
                        event.kind    = Notification::Kind::error;
                        event.client  = bundle->client;
                        event.seq     = bundle->seq;
                        event.session = bundle->session;
                        event.index   = static_cast<std::uint16_t> (i);
                        event.opcode  = proto::opcode_of (command.command);
                        event.code    = error;
                        notify (event);
                        break;
                    }
                    if (creates) {
                        bundle->created.push_back (id);
                    }
                }
            }
            if (!completed.try_push (bundle)) {
                std::terminate();
            }
        }
    }
};

Engine::Engine (EngineConfig config) : impl_ (std::make_unique<Impl> (config)) {}
Engine::~Engine () = default;
const EngineConfig&
Engine::config () const noexcept {
    return impl_->config;
}
std::uint64_t
Engine::frame () const noexcept {
    return impl_->snapshots.latest().frame;
}

void
Engine::collect () {
    Node* node = nullptr;
    while (impl_->retired.try_pop (node)) {
        impl_->effect_used -= node->effect_bytes;
        delete node;
        --impl_->owned_nodes;
    }
    PreparedBundle* bundle = nullptr;
    while (impl_->completed.try_pop (bundle)) {
        for (const auto& command : bundle->commands) {
            if (command.node) {
                impl_->effect_used -= command.node->effect_bytes;
                --impl_->owned_nodes;
            }
        }
        if (bundle->time == 0) {
            ++impl_->immediate_completed[bundle->client];
        }
        delete bundle;
        --impl_->owned_bundles;
    }
}

bool
Engine::pop_notification (Notification& notification) noexcept {
    return impl_->notifications.try_pop (notification);
}

const proto::GraphDef*
Engine::graph_definition (std::uint32_t def) const noexcept {
    auto it = impl_->definitions.find (def);
    return it == impl_->definitions.end() ? nullptr : &it->second.graph->graph();
}

std::expected<void, EngineError>
Engine::submit (
    std::uint8_t         client,
    std::uint32_t        seq,
    const proto::Bundle& bundle,
    std::uint64_t        session
) {
    if (!impl_->live) {
        collect();
    }
    auto& state = *impl_;
    if (client == 0) {
        return fail (ErrorCode::id_range, "client zero is reserved");
    }
    if (auto check = proto::validate (bundle); !check) {
        return fail (check.error().code, std::string (check.error().detail), check.error().index);
    }
    if (auto check = proto::encode (proto::Message{ seq, bundle }); !check) {
        return fail (ErrorCode::invalid_arg, std::string (check.error().detail));
    }
    if (state.owned_bundles >= state.config.queue_capacity) {
        return fail (ErrorCode::limit, "rt queue is full");
    }
    auto pending     = std::make_unique<PreparedBundle>();
    pending->client  = client;
    pending->seq     = seq;
    pending->session = session;
    pending->time    = bundle.time;
    pending->order   = state.order++;
    pending->commands.reserve (bundle.commands.size());
    pending->created.reserve (bundle.commands.size());
    std::size_t   created      = 0;
    std::uint64_t effect_bytes = 0;
    for (std::size_t i = 0; i < bundle.commands.size(); ++i) {
        PreparedCommand prepared{ bundle.commands[i], nullptr };
        auto            checked = std::visit (
            [&] (const auto& command) -> std::expected<void, EngineError> {
                using T = std::decay_t<decltype (command)>;
                if constexpr (std::is_same_v<T, proto::NodeNew> ||
                              std::is_same_v<T, proto::GroupNew>) {
                    if (command.id >> proto::kClientIdShift != client) {
                        return fail (ErrorCode::id_range, "node id is outside client range");
                    }
                    if (state.owned_nodes + created >= state.config.max_nodes) {
                        return fail (ErrorCode::limit, "node memory limit");
                    }
                    prepared.node     = std::make_unique<Node>();
                    prepared.node->id = command.id;
                    if constexpr (std::is_same_v<T, proto::NodeNew>) {
                        auto found = state.definitions.find (command.def);
                        if (found == state.definitions.end()) {
                            return fail (ErrorCode::not_found, "graph definition not found");
                        }
                        for (const auto& param : command.params) {
                            if (param.index >= found->second.graph->graph().params.size()) {
                                return fail (
                                    ErrorCode::invalid_arg,
                                    "parameter index out of range"
                                );
                            }
                        }
                        const auto bytes =
                            found->second.graph->effect_bytes (state.config.sample_rate);
                        if (bytes > state.config.effect_bytes - state.effect_used - effect_bytes) {
                            return fail (ErrorCode::limit, "effect memory limit");
                        }
                        effect_bytes += bytes;
                        prepared.node->effect_bytes = bytes;
                        prepared.node->def          = command.def;
                        prepared.node->running      = !command.paused;
                        prepared.node->synth        = std::make_unique<GraphInstance> (
                            found->second.graph,
                            state.config.sample_rate,
                            state.config.block_size,
                            command.params,
                            state.sample_views
                        );
                    }
                    ++created;
                } else if constexpr (std::is_same_v<T, proto::CbusSet>) {
                    if (command.index > state.control_alloc.size() ||
                        command.values.size() > state.control_alloc.size() - command.index) {
                        return fail (ErrorCode::not_found, "control bus range not found");
                    }
                    for (std::size_t j = 0; j < command.values.size(); ++j) {
                        if (state.control_alloc[command.index + j].owner == 0) {
                            return fail (ErrorCode::not_found, "control bus is not allocated");
                        }
                    }
                }
                return {};
            },
            prepared.command
        );
        if (!checked) {
            auto error  = checked.error();
            error.index = static_cast<std::uint16_t> (i);
            return std::unexpected (std::move (error));
        }
        pending->commands.push_back (std::move (prepared));
    }
    if (!state.incoming.try_push (pending.get())) {
        return fail (ErrorCode::limit, "rt queue is full");
    }
    state.owned_nodes += created;
    state.effect_used += effect_bytes;
    ++state.owned_bundles;
    if (bundle.time == 0) {
        ++state.immediate_submitted[client];
    }
    static_cast<void> (pending.release());
    return {};
}

SyncFence
Engine::sync_fence (std::uint8_t client) const noexcept {
    return { client, impl_->immediate_submitted[client] };
}

bool
Engine::sync_ready (SyncFence fence) {
    if (!impl_->live) {
        collect();
    }
    return impl_->immediate_completed[fence.client] >= fence.count;
}

void
Engine::process (std::span<float> output, std::uint32_t frames) noexcept {
    auto&      state  = *impl_;
    const auto needed = static_cast<std::size_t> (frames) * state.config.out_channels;
    if (output.size() != needed) {
        std::fill (output.begin(), output.end(), 0.F);
        return;
    }
    state.receive();
    state.apply_due();
    if (state.live) {
        state.service();
    }
    for (std::uint32_t i = 0; i < frames; ++i) {
        const auto offset = static_cast<std::uint16_t> (state.frame % state.config.block_size);
        if (offset == 0) {
            state.buses.clear_audio();
            state.receive();
        }
        state.apply_due();
        auto* node = state.node_tree.root().running ? state.node_tree.root().first : nullptr;
        while (node) {
            if (!node->running) {
                node = NodeTree::after_subtree (node);
                continue;
            }
            if (!node->synth && node->first) {
                node = node->first;
                continue;
            }
            auto* next = NodeTree::after_subtree (node);
            if (node->synth && node->synth->process (state.buses, offset)) {
                state.remove (node);
            }
            node = next;
        }
        for (std::uint32_t channel = 0; channel < state.config.out_channels; ++channel) {
            output[static_cast<std::size_t> (i) * state.config.out_channels + channel] =
                state.buses.read_audio (channel, offset);
        }
        ++state.frame;
    }
    state.publish_status();
}

proto::StatusInfo
Engine::status () const {
    const auto&       state = *impl_;
    const auto&       audio = impl_->snapshots.latest();
    proto::StatusInfo info;
    info.now_ns      = audio.now_ns;
    info.sample_rate = state.config.sample_rate;
    info.block_size  = state.config.block_size;
    info.nodes       = audio.nodes;
    info.groups      = audio.groups;
    info.defs        = static_cast<std::uint32_t> (state.definitions.size());
    info.buffers     = static_cast<std::uint32_t> (
        std::ranges::count_if (state.buffers, [] (const Buffer& buffer) {
            return buffer.owner != 0;
        })
    );
    // completed work remains reserved until the control thread collects it.
    info.rt_queue_used     = static_cast<std::uint32_t> (state.owned_bundles);
    info.rt_queue_capacity = state.config.queue_capacity;
    info.late_played       = audio.late_played;
    info.late_dropped      = audio.late_dropped;
    info.skipped           = audio.skipped;
    info.events_dropped    = audio.events_dropped;
    return info;
}

std::expected<proto::TreeInfo, EngineError>
Engine::tree (NodeId id, std::uint16_t depth) const {
    auto& state = *impl_;
    state.tree_result.entries.clear();
    state.tree_result.entries.reserve (
        std::min<std::size_t> (state.config.max_nodes + 1, (proto::kMaxMessage - 21) / 14)
    );
    state.tree_result.truncated = false;
    state.tree_found            = false;
    state.query                 = { id, depth };
    if (!state.maintain (Impl::Maintenance::tree)) {
        return fail (ErrorCode::io, "audio callback stopped");
    }
    if (!state.tree_found) {
        return fail (ErrorCode::not_found, "tree root not found");
    }
    return std::move (state.tree_result);
}

void
Engine::Impl::apply_maintenance (Maintenance task) noexcept {
    if (task == Maintenance::publish_buffer) {
        sample_views[buffer_id] = new_view;
        return;
    }
    if (task == Maintenance::tree) {
        auto* root = find (query.root);
        if (!root) {
            return;
        }
        tree_found                        = true;
        auto&                 info        = tree_result;
        auto*                 current     = root;
        std::uint32_t         level       = 0;
        constexpr std::size_t kMaxEntries = (proto::kMaxMessage - 21) / 14;
        while (current) {
            if (info.entries.size() == kMaxEntries) {
                info.truncated = true;
                break;
            }
            info.entries.push_back (
                { current->id,
                  current == root ? proto::kNoParent : current->parent->id,
                  current->synth ? proto::NodeKind::synth : proto::NodeKind::group,
                  current->def,
                  current->running }
            );
            if (current->first && (query.depth == 0 || level < query.depth)) {
                current = current->first;
                ++level;
                continue;
            }
            while (current != root && !current->next) {
                current = current->parent;
                --level;
            }
            if (current == root) {
                break;
            }
            current = current->next;
        }
        return;
    }
    for (auto bus : clearing) {
        buses.write_control (bus, 0.F);
    }
    if (task != Maintenance::reset) {
        return;
    }
    for (std::size_t i = 0; i < buffers.size(); ++i) {
        if (buffers[i].owner == resetting) {
            sample_views[i] = {};
        }
    }
    std::erase_if (scheduled, [&] (PreparedBundle* pending) {
        if (pending->client == resetting) {
            if (!completed.try_push (pending)) {
                std::terminate();
            }
            return true;
        }
        return false;
    });
    std::make_heap (scheduled.begin(), scheduled.end(), Later{});
    for (auto* node = node_tree.root().first; node;) {
        auto* next = NodeTree::after_subtree (node);
        if (node->id >> proto::kClientIdShift == resetting) {
            remove (node);
        } else if (node->first) {
            next = node->first;
        }
        node = next;
    }
}

void
Engine::start_live (std::int64_t origin_ns) {
    impl_->clock = TimeMap (config().sample_rate, origin_ns);
    impl_->live  = true;
}
void
Engine::observe_presentation (std::int64_t ns, bool discontinuity) noexcept {
    auto& s = *impl_;
    s.clock.observe (s.frame, ns, discontinuity || s.frame == 0);
    for (auto* b : s.scheduled) {
        if (b->time != 0) {
            b->target = s.clock.frame_at (b->time);
        }
    }
    std::make_heap (s.scheduled.begin(), s.scheduled.end(), Later{});
}
std::expected<proto::CallResult, EngineError>
Engine::install_sample (std::uint8_t client, LoadedSample sample) {
    if (client == 0) {
        return fail (ErrorCode::id_range, "client zero is reserved");
    }
    if (!sample.frames || !sample.channels || sample.channels > 16 || !sample.sample_rate ||
        static_cast<std::uint64_t> (sample.frames) * sample.channels != sample.samples.size()) {
        return fail (ErrorCode::invalid_arg, "invalid sample shape");
    }
    auto& s     = *impl_;
    auto  slot  = std::ranges::find (s.buffers, 0, &Buffer::owner);
    auto  bytes = sample.samples.size() * sizeof (float);
    if (slot == s.buffers.end() || bytes > s.config.buffer_bytes - s.buffer_used) {
        return fail (ErrorCode::limit, "buffer limit");
    }
    const auto id = static_cast<std::uint32_t> (slot - s.buffers.begin());
    if (!s.publish_buffer (
            id,
            { sample.samples, sample.frames, sample.channels, sample.sample_rate, ++s.generation }
        )) {
        return fail (ErrorCode::io, "audio callback stopped");
    }
    // moving the vector transfers its allocation without invalidating the published view.
    *slot = { std::move (sample.samples), client };
    s.buffer_used += bytes;
    return proto::BufLoaded{ id, sample.frames, sample.channels, sample.sample_rate };
}

std::expected<proto::CallResult, EngineError>
Engine::call (std::uint8_t client, const proto::CallCommand& command) {
    if (!impl_->live) {
        collect();
    }
    if (client == 0) {
        return fail (ErrorCode::id_range, "client zero is reserved");
    }
    if (auto check = proto::encode (proto::Message{ 0, proto::Call{ command } }); !check) {
        return fail (ErrorCode::invalid_arg, std::string (check.error().detail));
    }
    auto& state = *impl_;
    return std::visit (
        [&] (const auto& value) -> std::expected<proto::CallResult, EngineError> {
            using T = std::decay_t<decltype (value)>;
            if constexpr (std::is_same_v<T, proto::DefLoad>) {
                auto graph = proto::load_graph (value.graph);
                if (!graph) {
                    return fail (ErrorCode::graph, graph.error().message);
                }
                auto compiled = CompiledGraph::compile (*graph);
                if (!compiled) {
                    return fail (ErrorCode::graph, compiled.error().message);
                }
                if (state.definitions.size() >= 4096) {
                    return fail (ErrorCode::limit, "definition table is full");
                }
                if (state.next_def == 0) {
                    return fail (ErrorCode::limit, "graph numbers exhausted");
                }
                const auto id = state.next_def++;
                state.definitions.emplace (id, Definition{ *compiled, client });
                return proto::DefLoaded{ id };
            } else if constexpr (std::is_same_v<T, proto::DefFree>) {
                if (state.definitions.erase (value.def) == 0) {
                    return fail (ErrorCode::not_found, "graph not found");
                }
                return proto::Empty{};
            } else if constexpr (std::is_same_v<T, proto::Status>) {
                return status();
            } else if constexpr (std::is_same_v<T, proto::Tree>) {
                auto result = tree (value.root, value.depth);
                if (!result) {
                    return std::unexpected (result.error());
                }
                return *result;
            } else if constexpr (std::is_same_v<T, proto::Sync>) {
                if (state.live) {
                    return fail (ErrorCode::context, "use a live sync fence");
                }
                // offline control is quiescent: apply prior immediate work without a sample.
                process ({}, 0);
                if (!sync_ready (sync_fence (client))) {
                    return fail (
                        ErrorCode::context,
                        "sync is pending: render through the next block boundary"
                    );
                }
                return proto::Empty{};
            } else if constexpr (std::is_same_v<T, proto::BusAlloc>) {
                if (value.count == 0) {
                    return fail (ErrorCode::invalid_arg, "empty bus allocation");
                }
                auto& allocations =
                    value.kind == proto::BusKind::audio ? state.audio_alloc : state.control_alloc;
                std::size_t run = 0;
                for (std::size_t i = 0; i < allocations.size(); ++i) {
                    run = allocations[i].owner == 0 ? run + 1 : 0;
                    if (run == value.count) {
                        const auto base = i + 1 - run;
                        for (std::size_t j = base; j <= i; ++j) {
                            allocations[j] = { 0, client };
                        }
                        allocations[base].count = value.count;
                        return proto::BusAllocated{ static_cast<std::uint32_t> (base) };
                    }
                }
                return fail (ErrorCode::limit, "no contiguous bus range");
            } else if constexpr (std::is_same_v<T, proto::BusFree>) {
                auto& allocations =
                    value.kind == proto::BusKind::audio ? state.audio_alloc : state.control_alloc;
                if (value.base >= allocations.size() || allocations[value.base].count == 0 ||
                    (value.kind == proto::BusKind::audio &&
                     value.base < state.config.out_channels)) {
                    return fail (ErrorCode::not_found, "bus allocation not found");
                }
                const auto count = allocations[value.base].count;
                if (value.kind == proto::BusKind::control) {
                    state.clearing.clear();
                    for (std::uint32_t i = 0; i < count; ++i) {
                        state.clearing.push_back (value.base + i);
                    }
                    if (!state.maintain (Impl::Maintenance::clear_buses)) {
                        return fail (ErrorCode::io, "audio callback stopped");
                    }
                }
                for (std::size_t i = value.base; i < value.base + count; ++i) {
                    allocations[i] = {};
                }
                return proto::Empty{};
            } else if constexpr (std::is_same_v<T, proto::BufAlloc> ||
                                 std::is_same_v<T, proto::BufLoad>) {
                std::size_t id = 0;
                while (id < state.buffers.size() && state.buffers[id].owner != 0) {
                    ++id;
                }
                if (id == state.buffers.size()) {
                    return fail (ErrorCode::limit, "buffer table is full");
                }
                if constexpr (std::is_same_v<T, proto::BufLoad>) {
                    auto sample =
                        read_sample (value, state.config.buffer_bytes - state.buffer_used);
                    if (!sample) {
                        return std::unexpected (sample.error());
                    }
                    return install_sample (client, std::move (*sample));
                } else {
                    if (value.frames == 0 || value.channels == 0 || value.channels > 16) {
                        return fail (ErrorCode::invalid_arg, "invalid buffer shape");
                    }
                    const auto count = static_cast<std::uint64_t> (value.frames) * value.channels;
                    if (count > (state.config.buffer_bytes - state.buffer_used) / sizeof (float)) {
                        return fail (ErrorCode::limit, "buffer memory limit");
                    }
                    auto installed = install_sample (
                        client,
                        { std::vector<float> (count),
                          value.frames,
                          value.channels,
                          state.config.sample_rate }
                    );
                    if (!installed) {
                        return std::unexpected (installed.error());
                    }
                    return proto::BufAllocated{ static_cast<std::uint32_t> (id) };
                }
            } else if constexpr (std::is_same_v<T, proto::BufFree>) {
                if (value.buf >= state.buffers.size() || state.buffers[value.buf].owner == 0) {
                    return fail (ErrorCode::not_found, "buffer not found");
                }
                if (!state.publish_buffer (value.buf, {})) {
                    return fail (ErrorCode::io, "audio callback stopped");
                }
                state.buffer_used -= state.buffers[value.buf].samples.size() * sizeof (float);
                state.buffers[value.buf] = {};
                return proto::Empty{};
            } else if constexpr (std::is_same_v<T, proto::ClientReset>) {
                state.clearing.clear();
                for (std::size_t i = 0; i < state.control_alloc.size(); ++i) {
                    if (state.control_alloc[i].owner == client) {
                        state.clearing.push_back (static_cast<std::uint32_t> (i));
                    }
                }
                state.resetting = client;
                if (!state.live) {
                    process ({}, 0);
                }
                if (!state.maintain (Impl::Maintenance::reset)) {
                    return fail (ErrorCode::io, "audio callback stopped");
                }
                std::erase_if (state.definitions, [&] (const auto& item) {
                    return item.second.owner == client;
                });
                for (std::size_t i = 0; i < state.buffers.size(); ++i) {
                    if (state.buffers[i].owner == client) {
                        state.buffer_used -= state.buffers[i].samples.size() * sizeof (float);
                        state.buffers[i] = {};
                    }
                }
                for (auto kind : { proto::BusKind::audio, proto::BusKind::control }) {
                    auto& allocations =
                        kind == proto::BusKind::audio ? state.audio_alloc : state.control_alloc;
                    for (std::size_t i = 0; i < allocations.size(); ++i) {
                        if (kind == proto::BusKind::audio && i < state.config.out_channels) {
                            continue;
                        }
                        if (allocations[i].owner == client) {
                            allocations[i] = {};
                        }
                    }
                }
                collect();
                if (!state.live) {
                    state.publish_status();
                }
                return proto::Empty{};
            }
        },
        command
    );
}

}  // namespace bitvm
