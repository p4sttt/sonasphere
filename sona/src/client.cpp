#include "sona/client.hpp"
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <atomic>
#include <chrono>
#include <system_error>
#include <thread>
#include "bitvm/proto/catalog.hpp"
#include "bitvm/proto/codec.hpp"
#include "bitvm/proto/graphdef.hpp"
#include "bitvm/proto/validate.hpp"
#ifdef __APPLE__
    #include <crt_externs.h>
#else
extern char** environ;
#endif

namespace sona
{
namespace
{
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

Result<proto::Fd>
open_socket (const ConnectionOptions& options) {
    auto path = proto::socket_path (options.name);
    if (!path) {
        return std::unexpected (path.error().detail);
    }
    auto fd     = proto::connect (*path);
    auto absent = [&] {
        return fd.error().sys_errno == ECONNREFUSED || fd.error().sys_errno == ENOENT;
    };
    if (fd) {
        return std::move (*fd);
    }
    if (!options.autostart || !absent()) {
        return std::unexpected (fd.error().detail);
    }

    std::vector<char*> args{ const_cast<char*> (options.executable.c_str()) };
    if (!options.name.empty()) {
        args.push_back (const_cast<char*> ("--name"));
        args.push_back (const_cast<char*> (options.name.c_str()));
    }
    args.push_back (nullptr);
    posix_spawn_file_actions_t actions;
    int                        error = posix_spawn_file_actions_init (&actions);
    if (error) {
        return std::unexpected (std::system_category().message (error));
    }
    for (int i = 0; i < 3 && !error; ++i) {
        error =
            posix_spawn_file_actions_addopen (&actions, i, "/dev/null", i ? O_WRONLY : O_RDONLY, 0);
    }
#ifdef __APPLE__
    auto env = *_NSGetEnviron();
#else
    auto env = environ;
#endif
    pid_t pid{};
    if (!error) {
        posix_spawnattr_t attr;
        error = posix_spawnattr_init (&attr);
        if (!error) {
            error = posix_spawnattr_setflags (&attr, POSIX_SPAWN_SETSID);
            if (!error) {
                error = posix_spawnp (&pid, args.front(), &actions, &attr, args.data(), env);
            }
            posix_spawnattr_destroy (&attr);
        }
    }
    posix_spawn_file_actions_destroy (&actions);
    if (error) {
        return std::unexpected ("start bitvmd: " + std::system_category().message (error));
    }
    auto exit_status = std::make_shared<std::atomic<int>> (-1);
    std::thread ([pid, exit_status] {
        int   status{};
        pid_t reaped;
        do {
            reaped = waitpid (pid, &status, 0);
        } while (reaped < 0 && errno == EINTR);
        exit_status->store (reaped > 0 && WIFEXITED (status) ? WEXITSTATUS (status) : 128);
    }).detach();
    auto deadline = Clock::now() + 5s;
    do {
        fd = proto::connect (*path);
        if (fd) {
            return std::move (*fd);
        }
        if (!absent()) {
            break;
        }
        if (int status = exit_status->load(); status >= 0) {
            return std::unexpected (
                "bitvmd exited during startup, status " + std::to_string (status)
            );
        }
        std::this_thread::sleep_for (10ms);
    } while (Clock::now() < deadline);
    return std::unexpected ("bitvmd did not become ready: " + fd.error().detail);
}

Result<void>
ready (int fd, short events, Clock::time_point deadline) {
    pollfd p{ fd, events, 0 };
    while (true) {
        auto left = std::chrono::ceil<std::chrono::milliseconds> (deadline - Clock::now()).count();
        if (left <= 0) {
            return std::unexpected ("bitvm socket timeout");
        }
        auto n = ::poll (&p, 1, static_cast<int> (left));
        if (n > 0) {
            return {};
        }
        if (n < 0 && errno != EINTR) {
            return std::unexpected (std::system_category().message (errno));
        }
    }
}
}  // namespace

Result<std::unique_ptr<Client>>
Client::connect (const ConnectionOptions& options) {
    auto fd = open_socket (options);
    if (!fd) {
        return std::unexpected (fd.error());
    }
    if (auto ok = proto::set_non_blocking (fd->get(), true); !ok) {
        return std::unexpected (ok.error().detail);
    }
    std::unique_ptr<Client> c (new Client (std::move (*fd)));
    auto                    path = proto::socket_path (options.name);
    struct stat             bound{};
    if (!path || stat (path->c_str(), &bound) < 0) {
        return std::unexpected ("cannot identify bitvm socket");
    }
    c->socket_device_ = bound.st_dev;
    c->socket_inode_  = bound.st_ino;
#ifdef __APPLE__
    socklen_t length = sizeof (c->server_pid_);
    if (getsockopt (c->fd_.get(), SOL_LOCAL, LOCAL_PEERPID, &c->server_pid_, &length) < 0) {
        return std::unexpected ("cannot identify bitvm peer");
    }
#else
    ucred     peer{};
    socklen_t length = sizeof (peer);
    if (getsockopt (c->fd_.get(), SOL_SOCKET, SO_PEERCRED, &peer, &length) < 0) {
        return std::unexpected ("cannot identify bitvm peer");
    }
    c->server_pid_ = peer.pid;
#endif
    proto::Hello hello;
    hello.name             = "sona";
    hello.events           = proto::kEventMask;
    hello.requested_client = options.requested_client;
    hello.catalog_hash     = proto::catalog_hash();
    auto seq               = c->write (hello);
    if (!seq) {
        return std::unexpected (seq.error());
    }
    auto response = c->read (true);
    if (!response) {
        return std::unexpected (response.error());
    }
    auto& m = **response;
    if (m.seq != *seq) {
        return std::unexpected ("wrong handshake sequence");
    }
    if (auto r = std::get_if<proto::Reject> (&m.body)) {
        return std::unexpected (r->message);
    }
    auto w = std::get_if<proto::Welcome> (&m.body);
    if (!w || w->major != hello.major || w->minor != hello.minor ||
        w->catalog_hash != hello.catalog_hash || !w->client_id ||
        w->id_base != (std::uint32_t{ w->client_id } << proto::kClientIdShift) ||
        w->id_count != proto::kClientIdSize || w->max_message < 20 ||
        w->max_message > proto::kMaxMessage || !w->sample_rate || !w->block_size ||
        w->output_latency_ns < 0) {
        return std::unexpected ("incompatible bitvm welcome");
    }
    c->welcome_ = std::move (*w);
    return c;
}

Result<std::uint32_t>
Client::write (proto::MessageBody body) {
    if (!fd_) {
        return std::unexpected ("disconnected");
    }
    if (sequence_ > UINT32_MAX) {
        return std::unexpected ("sequence space exhausted");
    }
    auto seq   = static_cast<std::uint32_t> (sequence_++);
    auto bytes = proto::encode ({ seq, std::move (body) });
    if (!bytes) {
        return std::unexpected (std::string (bytes.error().detail));
    }
    if (bytes->size() > welcome_.max_message) {
        return std::unexpected ("message exceeds server limit");
    }
    proto::EventWriter writer;
    auto               deadline = Clock::now() + 5s;
    auto               transfer = [&] (auto operation) -> Result<void> {
        for (;;) {
            auto result = operation();
            if (result) {
                return {};
            }
            if (result.error().kind != proto::TransportErrc::would_block) {
                return std::unexpected (result.error().detail);
            }
            if (auto ok = ready (fd_.get(), POLLOUT, deadline); !ok) {
                return ok;
            }
        }
    };
    auto result = transfer ([&] {
        return writer.send (fd_.get(), *bytes);
    });
    if (result) {
        result = transfer ([&] {
            return writer.flush (fd_.get());
        });
    }
    if (!result) {
        fd_.reset();
        return std::unexpected (result.error());
    }
    return seq;
}

Result<std::optional<proto::Message>>
Client::read (bool blocking) {
    if (!fd_) {
        return std::unexpected ("disconnected");
    }
    std::vector<std::byte> bytes;
    auto                   deadline = Clock::now() + 5s;
    for (;;) {
        auto ok = reader_.receive (fd_.get(), bytes);
        if (ok) {
            break;
        }
        if (ok.error().kind != proto::TransportErrc::would_block) {
            fd_.reset();
            return std::unexpected (ok.error().detail);
        }
        if (!blocking) {
            return std::nullopt;
        }
        if (auto r = ready (fd_.get(), POLLIN, deadline); !r) {
            fd_.reset();
            return std::unexpected (r.error());
        }
    }
    auto m = proto::decode (bytes);
    if (!m) {
        fd_.reset();
        return std::unexpected (std::string (m.error().detail));
    }
    return std::move (*m);
}

Result<bool>
Client::dispatch (bool blocking) {
    auto r = read (blocking);
    if (!r) {
        return std::unexpected (r.error());
    }
    if (!*r) {
        return false;
    }
    auto& m = **r;
    if (auto e = std::get_if<proto::Event> (&m.body)) {
        auto distance = m.seq - event_sequence_;
        if (!distance || distance > INT32_MAX) {
            fd_.reset();
            return std::unexpected ("non-monotonic bitvm event sequence");
        }
        if (auto end = std::get_if<proto::NEnd> (&e->data);
            end && active_.erase (end->id) && !retained_.contains (end->id)) {
            available_.push_back (end->id);
        }
        events_.push_back ({ m.seq, distance - 1, std::move (e->data) });
        event_sequence_ = m.seq;
        return true;
    }
    auto it    = pending_.find (m.seq);
    auto reply = std::get_if<proto::Reply> (&m.body);
    if (!reply || it == pending_.end() || it->second.reply ||
        reply->opcode != static_cast<std::uint16_t> (it->second.opcode)) {
        fd_.reset();
        return std::unexpected ("unexpected bitvm reply");
    }
    it->second.reply = std::move (*reply);
    return true;
}

Result<std::uint32_t>
Client::request (proto::CallCommand command) {
    if (auto def = std::get_if<proto::DefLoad> (&command)) {
        if (auto valid = proto::load_graph (def->graph); !valid) {
            return std::unexpected (valid.error().message);
        }
    }
    auto op  = proto::opcode_of (command);
    auto seq = write (proto::Call{ std::move (command) });
    if (seq) {
        pending_.emplace (*seq, Pending{ op, {} });
    }
    return seq;
}
Result<proto::CallResult>
Client::wait (std::uint32_t seq) {
    auto it = pending_.find (seq);
    if (it == pending_.end()) {
        return std::unexpected ("unknown request");
    }
    auto deadline = Clock::now() + 5s;
    while (!it->second.reply) {
        if (Clock::now() >= deadline) {
            fd_.reset();
            return std::unexpected ("bitvm reply timeout");
        }
        if (auto ok = dispatch (true); !ok) {
            return std::unexpected (ok.error());
        }
    }
    auto outcome = std::move (it->second.reply->outcome);
    pending_.erase (it);
    if (auto err = std::get_if<proto::CallError> (&outcome)) {
        return std::unexpected (err->message);
    }
    return std::get<proto::CallResult> (std::move (outcome));
}
Result<proto::CallResult>
Client::call (proto::CallCommand command) {
    auto seq = request (std::move (command));
    if (!seq) {
        return std::unexpected (seq.error());
    }
    return wait (*seq);
}
Result<void>
Client::poll_events () {
    for (unsigned i = 0; i < 256; ++i) {
        auto r = dispatch (false);
        if (!r) {
            return std::unexpected (r.error());
        }
        if (!*r) {
            return {};
        }
    }
    return {};
}
std::vector<Notification>
Client::take_events () {
    return std::exchange (events_, {});
}

Result<proto::NodeId>
Client::reserve_node () {
    if (!fd_) {
        return std::unexpected ("disconnected");
    }
    proto::NodeId id;
    if (!available_.empty()) {
        id = available_.back();
        available_.pop_back();
    } else {
        while (offset_ < welcome_.id_count && retained_.contains (welcome_.id_base + offset_)) {
            ++offset_;
        }
        if (offset_ == welcome_.id_count) {
            return std::unexpected ("client id range exhausted");
        }
        id = welcome_.id_base + offset_++;
    }
    reserved_.insert (id);
    return id;
}
void
Client::cancel_reservation (proto::NodeId id) {
    if (reserved_.erase (id)) {
        available_.push_back (id);
    }
}

Result<std::vector<std::uint32_t>>
Client::send (const proto::Bundle& bundle) {
    if (auto ok = proto::validate (bundle); !ok) {
        return std::unexpected (std::string (ok.error().detail));
    }
    std::set<proto::NodeId>    created;
    std::vector<proto::Bundle> chunks{ { bundle.time, {} } };
    std::size_t                size = 20;
    std::vector<std::byte>     encoded;
    for (const auto& command : bundle.commands) {
        auto node  = std::get_if<proto::NodeNew> (&command);
        auto group = std::get_if<proto::GroupNew> (&command);
        if (node || group) {
            auto id = node ? node->id : group->id;
            if (!reserved_.contains (id) || !created.insert (id).second) {
                return std::unexpected ("new node id is not reserved");
            }
        }
        encoded.clear();
        if (auto ok = proto::encode_command (command, encoded); !ok) {
            return std::unexpected (std::string (ok.error().detail));
        }
        if (encoded.size() + 20 > welcome_.max_message) {
            return std::unexpected ("command exceeds server limit");
        }
        if (size + encoded.size() > welcome_.max_message) {
            chunks.push_back ({ bundle.time, {} });
            size = 20;
        }
        size += encoded.size();
        chunks.back().commands.push_back (command);
    }
    std::vector<std::uint32_t> sequences;
    for (auto& chunk : chunks) {
        auto seq = write (std::move (chunk));
        if (!seq) {
            if (!sequences.empty()) {
                fd_.reset();
            }
            return std::unexpected (seq.error());
        }
        sequences.push_back (*seq);
    }
    for (auto id : created) {
        reserved_.erase (id);
        active_.insert (id);
    }
    return sequences;
}
}  // namespace sona
