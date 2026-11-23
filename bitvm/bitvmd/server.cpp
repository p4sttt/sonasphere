#include "server.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <deque>
#include <future>
#include <iostream>
#include <list>
#include <optional>
#include <system_error>
#include "read_poller.hpp"

#include "bitvm/proto/catalog.hpp"
#include "bitvm/proto/codec.hpp"
#include "bitvm/proto/text.hpp"
#include "bitvm/sample.hpp"

namespace bitvm
{
namespace
{
using namespace proto;
using Result = std::expected<CallResult, EngineError>;
struct Barrier {
    std::uint32_t seq;
    Opcode        op;
    SyncFence     fence;
};
struct Peer {
    Fd                     fd;
    MessageReader          reader;
    EventWriter            writer;
    std::uint64_t          session;
    std::int64_t           accepted = monotonic_ns();
    std::uint8_t           id       = 0;
    std::uint32_t          mask = 0, seq = 0;
    std::uint64_t          lost = 0;
    Late                   late{};
    std::int64_t           last_late = 0;
    std::optional<Barrier> barrier;
    Peer (Fd socket, std::uint64_t serial) : fd (std::move (socket)), session (serial) {}
};
struct Load {
    BufLoad       request;
    std::uint8_t  client;
    std::uint64_t session;
    std::uint32_t seq;
};

class Server {
public:
    Server (
        const Fd&       listener,
        Engine&         engine,
        PlaybackStatus& playback,
        bool            cleanup,
        bool            trace
    ) :
        engine_ (engine), playback_ (playback), cleanup_ (cleanup), trace_ (trace) {
        poller_.watch (listener.get(), nullptr);
    }
    void tick (const Fd& listener);

private:
    void send (Peer&, Message);
    void
    event (Peer& peer, EventData data) {
        if (auto* error = std::get_if<ErrorEvent> (&data)) {
            std::cerr << "bitvmd: client " << unsigned (peer.id) << " bundle " << error->bundle_seq
                      << " level " << unsigned (error->level) << ": " << error->message << '\n';
        }
        send (peer, { ++peer.seq, Event{ std::move (data) } });
    }
    void                      reply (Peer&, std::uint32_t, std::uint16_t, Result);
    void                      handshake (Peer&, std::uint32_t, const Hello&);
    void                      input (Peer&);
    void                      call (Peer&, std::uint32_t, CallCommand&);
    void                      notifications ();
    void                      poll_loads ();
    void                      barriers ();
    void                      accept_peer (const Fd& listener);
    ReadPoller                poller_;
    Engine&                   engine_;
    PlaybackStatus&           playback_;
    bool                      cleanup_, trace_;
    std::list<Peer>           peers_;
    std::array<Peer*, 256>    owners_{};
    std::array<unsigned, 256> loads_{};
    std::uint64_t             serial_ = 0, xruns_ = 0;
    std::vector<std::byte>    bytes_;
    std::int64_t              retry_accept_ = 0;
    std::deque<Load>          jobs_;
    std::future<std::expected<LoadedSample, EngineError>> worker_;
    const std::uint64_t                                   hash_ = catalog_hash();
};

void
Server::send (Peer& p, Message message) {
    if (!p.fd) {
        return;
    }
    if (trace_) {
        std::cerr << "< " << disassemble (message, {});
    }
    auto bytes = encode (message);
    if (!bytes) {
        throw std::logic_error (std::string (bytes.error().detail));
    }
    const bool event = std::holds_alternative<Event> (message.body);
    auto       ok    = p.writer.flush (p.fd.get());
    if (ok) {
        ok = event ? p.writer.send (p.fd.get(), *bytes) : send_message (p.fd.get(), *bytes);
    }
    if (!ok) {
        if (event && ok.error().kind == TransportErrc::would_block) {
            ++p.lost;
        } else {
            p.fd.reset();
        }
    }
}
void
Server::reply (Peer& p, std::uint32_t seq, std::uint16_t opcode, Result result) {
    Reply response;
    response.opcode = opcode;
    if (result) {
        response.outcome = std::move (*result);
    } else {
        response.outcome = CallError{ result.error().code, std::move (result.error().message) };
    }
    send (p, { seq, std::move (response) });
}
void
Server::handshake (Peer& p, std::uint32_t seq, const Hello& hello) {
    if (hello.major != kVersionMajor || hello.minor != kVersionMinor ||
        hello.catalog_hash != hash_) {
        send (p, { seq, Reject{ ErrorCode::version, "incompatible protocol version or catalog" } });
        p.fd.reset();
        return;
    }
    auto id = hello.requested_client;
    if (id == 0 || owners_[id]) {
        auto it = std::find (owners_.begin() + 1, owners_.end(), nullptr);
        if (it == owners_.end()) {
            send (p, { seq, Reject{ ErrorCode::limit, "all client numbers are in use" } });
            p.fd.reset();
            return;
        }
        id = static_cast<std::uint8_t> (it - owners_.begin());
    }
    p.id          = id;
    owners_[id]   = &p;
    p.mask        = hello.events;
    const auto& c = engine_.config();
    Welcome     w;
    w.catalog_hash      = hash_;
    w.client_id         = id;
    w.id_base           = std::uint32_t{ id } << kClientIdShift;
    w.sample_rate       = c.sample_rate;
    w.block_size        = c.block_size;
    w.out_channels      = c.out_channels;
    w.audio_buses       = c.audio_buses;
    w.control_buses     = c.control_buses;
    w.max_buffers       = c.max_buffers;
    w.output_latency_ns = playback_.latency();
    w.late_tolerance_ns = c.late_tolerance_ns;
    w.server_now_ns     = monotonic_ns();
    w.server            = "bitvmd";
    send (p, { seq, std::move (w) });
}

void
Server::input (Peer& p) {
    if (auto ok = p.reader.receive (p.fd.get(), bytes_); !ok) {
        if (ok.error().kind != TransportErrc::would_block) {
            p.fd.reset();
        }
        return;
    }
    if (trace_) {
        std::cerr << "> " << disassemble (bytes_, {});
    }
    auto header = decode_header (bytes_);
    if (!header || !is_client_message (header->kind) ||
        ((p.id == 0) != (header->kind == MessageKind::hello))) {
        p.fd.reset();
        return;
    }
    auto msg = decode (bytes_);
    if (!msg) {
        const auto& e    = msg.error();
        auto        word = [&] (std::size_t off) -> std::uint16_t {
            return off + 2 > bytes_.size() ? 0 :
                                             std::to_integer<unsigned> (bytes_[off]) |
                                                 (std::to_integer<unsigned> (bytes_[off + 1]) << 8);
        };
        if (header->kind == MessageKind::call) {
            reply (
                p,
                header->seq,
                word (12),
                std::unexpected (EngineError{ e.code, std::string (e.detail) })
            );
        } else if (header->kind == MessageKind::bundle) {
            std::size_t off = 20;
            for (unsigned i = 0; i < e.command_index && off + 4 <= bytes_.size(); ++i) {
                const auto size = word (off + 2);
                if (size < 4) {
                    break;
                }
                off += size;
            }
            event (
                p,
                ErrorEvent{ header->seq,
                            e.command_index,
                            e.command_index == kNoCommand ? std::uint16_t{ 0 } : word (off),
                            e.code,
                            1,
                            std::string (e.detail) }
            );
        } else {
            p.fd.reset();
        }
        return;
    }
    if (auto* hello = std::get_if<Hello> (&msg->body)) {
        handshake (p, msg->seq, *hello);
    } else if (auto* request = std::get_if<Call> (&msg->body)) {
        call (p, msg->seq, request->command);
    } else {
        auto& bundle = std::get<Bundle> (msg->body);
        auto  result = engine_.submit (p.id, msg->seq, bundle, p.session);
        if (!result) {
            auto& e      = result.error();
            auto  opcode = e.index < bundle.commands.size() ?
                               static_cast<std::uint16_t> (opcode_of (bundle.commands[e.index])) :
                               std::uint16_t{ 0 };
            event (p, ErrorEvent{ msg->seq, e.index, opcode, e.code, 1, e.message });
        }
    }
}
void
Server::call (Peer& p, std::uint32_t seq, CallCommand& cmd) {
    auto op = opcode_of (cmd);
    if (op == Opcode::sync || op == Opcode::client_reset) {
        poller_.pause (p.fd.get());
        p.barrier = Barrier{ seq, op, engine_.sync_fence (p.id) };
        return;
    }
    if (auto* load = std::get_if<BufLoad> (&cmd)) {
        if (jobs_.size() < 64) {
            jobs_.push_back ({ std::move (*load), p.id, p.session, seq });
            ++loads_[p.id];
        } else {
            reply (
                p,
                seq,
                static_cast<std::uint16_t> (op),
                std::unexpected (EngineError{ ErrorCode::limit, "sample loader is full" })
            );
        }
        return;
    }
    auto result = engine_.call (p.id, cmd);
    if (result && op == Opcode::status) {
        auto& info = std::get<StatusInfo> (*result);
        playback_.update_status (info);
        info.events_dropped = p.lost;
    }
    reply (p, seq, static_cast<std::uint16_t> (op), std::move (result));
}
void
Server::poll_loads () {
    if (jobs_.empty()) {
        return;
    }
    auto&  job = jobs_.front();
    Result result;
    try {
        if (!worker_.valid()) {
            worker_ = std::async (
                std::launch::async,
                read_sample,
                job.request,
                engine_.config().buffer_bytes
            );
            return;
        }
        if (worker_.wait_for (std::chrono::seconds (0)) != std::future_status::ready) {
            return;
        }
        auto sample = worker_.get();
        result      = sample ? engine_.install_sample (job.client, std::move (*sample)) :
                               Result (std::unexpected (sample.error()));
    } catch (const std::bad_alloc&) {
        result =
            std::unexpected (EngineError{ ErrorCode::limit, "sample loader memory exhausted" });
    } catch (const std::system_error& e) {
        result = std::unexpected (EngineError{ ErrorCode::io, e.what() });
    }
    auto* peer = owners_[job.client];
    if (peer && peer->session == job.session) {
        reply (*peer, job.seq, static_cast<std::uint16_t> (Opcode::buf_load), std::move (result));
    }
    --loads_[job.client];
    jobs_.pop_front();
}
void
Server::notifications () {
    Notification n;
    while (engine_.pop_notification (n)) {
        auto* p = owners_[n.client];
        if (!p || !p->fd) {
            continue;
        }
        if (n.kind == Notification::Kind::n_end) {
            if (p->mask & kEventNEnd) {
                event (*p, NEnd{ n.id });
            }
        } else if (p->session == n.session) {
            if (n.kind == Notification::Kind::error) {
                event (
                    *p,
                    ErrorEvent{ n.seq,
                                n.index,
                                static_cast<std::uint16_t> (n.opcode),
                                n.code,
                                2,
                                std::string (name_of (n.code)) }
                );
            } else if (p->mask & kEventLate) {
                ++(n.played ? p->late.played : p->late.dropped);
                p->late.max_late_ns = std::max (p->late.max_late_ns, n.late_ns);
            }
        }
    }
    auto now   = monotonic_ns();
    auto xruns = playback_.xruns();
    for (auto& p : peers_) {
        if (!p.fd) {
            continue;
        }
        if ((p.mask & kEventXrun) && xruns > xruns_) {
            event (p, Xrun{ static_cast<std::uint32_t> (xruns - xruns_) });
        }
        if (p.late.max_late_ns && now - p.last_late >= 250000000) {
            event (p, p.late);
            p.late      = {};
            p.last_late = now;
        }
    }
    xruns_ = xruns;
}
void
Server::barriers () {
    for (auto it = peers_.begin(); it != peers_.end();) {
        auto& p = *it;
        if (p.fd) {
            auto flushed = p.writer.flush (p.fd.get());
            if (!flushed && flushed.error().kind != TransportErrc::would_block) {
                p.fd.reset();
            }
        }
        if (!p.fd) {
            if (p.id) {
                if (cleanup_) {
                    if (loads_[p.id]) {
                        ++it;
                        continue;
                    }
                    if (auto ok = engine_.call (p.id, ClientReset{}); !ok) {
                        throw std::runtime_error (ok.error().message);
                    }
                    notifications();
                }
                owners_[p.id] = nullptr;
            }
            it = peers_.erase (it);
            continue;
        }
        if (p.barrier && !loads_[p.id] && engine_.sync_ready (p.barrier->fence)) {
            Result result = Empty{};
            if (p.barrier->op == Opcode::client_reset) {
                result = engine_.call (p.id, ClientReset{});
            }
            notifications();
            reply (
                p,
                p.barrier->seq,
                static_cast<std::uint16_t> (p.barrier->op),
                std::move (result)
            );
            p.barrier.reset();
            if (p.fd) {
                poller_.watch (p.fd.get(), &p);
            }
        }
        ++it;
    }
}
void
Server::tick (const Fd& listener) {
    engine_.collect();
    poll_loads();
    notifications();
    barriers();
    const auto now = monotonic_ns();
    if (retry_accept_ && now >= retry_accept_) {
        poller_.watch (listener.get(), nullptr);
        retry_accept_ = 0;
    }
    for (auto& peer : peers_) {
        if (!peer.id && now - peer.accepted >= 5000000000) {
            peer.fd.reset();
        }
    }
    for (void* token : poller_.ready()) {
        if (!token) {
            accept_peer (listener);
        } else {
            auto& peer = *static_cast<Peer*> (token);
            if (peer.fd) {
                input (peer);
            }
        }
    }
}
void
Server::accept_peer (const Fd& listener) {
    auto fd = proto::accept (listener);
    if (!fd && (fd.error().sys_errno == EMFILE || fd.error().sys_errno == ENFILE)) {
        poller_.pause (listener.get());
        retry_accept_ = monotonic_ns() + 50000000;
        return;
    }
    if (fd && peers_.size() < 512) {
        auto& peer = peers_.emplace_back (std::move (*fd), ++serial_);
        poller_.watch (peer.fd.get(), &peer);
    } else if (!fd && fd.error().kind != TransportErrc::would_block &&
               fd.error().kind != TransportErrc::closed && fd.error().sys_errno != ECONNABORTED) {
        throw std::system_error (fd.error().sys_errno, std::generic_category(), fd.error().detail);
    }
}
}  // namespace
void
serve (
    const proto::Fd&                  listener,
    Engine&                           engine,
    PlaybackStatus&                   playback,
    bool                              cleanup,
    bool                              trace,
    const volatile std::sig_atomic_t& stopping
) {
    Server server (listener, engine, playback, cleanup, trace);
    while (!stopping && !playback.failed()) {
        server.tick (listener);
    }
}
}  // namespace bitvm
