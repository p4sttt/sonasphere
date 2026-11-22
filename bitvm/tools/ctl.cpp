#include "bitvm/proto/catalog.hpp"
#include "bitvm/proto/codec.hpp"
#include "bitvm/proto/text.hpp"
#include "bitvm/proto/transport.hpp"
#include "bitvm/proto/validate.hpp"

#include <sys/socket.h>
#include <time.h>
#include <algorithm>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <random>

namespace
{
using namespace bitvm::proto;
namespace fs = std::filesystem;
std::int64_t
now_ns () {
    timespec t{};
    clock_gettime (CLOCK_MONOTONIC, &t);
    return static_cast<std::int64_t> (t.tv_sec) * 1000000000 + t.tv_nsec;
}
std::expected<std::string, std::string>
read_text (const fs::path& path) {
    std::ifstream f (path);
    if (!f) {
        return std::unexpected ("cannot open " + path.string());
    }
    std::string contents ((std::istreambuf_iterator<char> (f)), {});
    if (f.bad()) {
        return std::unexpected ("cannot read " + path.string());
    }
    return contents;
}
class Client {
public:
    Client (Fd fd, std::uint8_t requested) : fd_ (std::move (fd)) {
        Hello hello;
        hello.catalog_hash     = catalog_hash();
        hello.name             = "bitvmctl";
        hello.requested_client = requested;
        hello.events           = kEventMask;
        send ({ ctx_.next_seq++, hello });
        auto  message = receive();
        auto* w       = std::get_if<Welcome> (&message.body);
        if (message.seq != 1 || !w || w->major != kVersionMajor || w->minor != kVersionMinor ||
            w->catalog_hash != hello.catalog_hash || !w->client_id ||
            w->id_base != (std::uint32_t{ w->client_id } << 24) || w->id_count != kClientIdSize) {
            throw std::runtime_error ("server refused or returned an incompatible handshake");
        }
        base_            = w->id_base;
        latency_ns_      = w->output_latency_ns;
        ctx_.param_names = [this] (std::uint32_t def) -> const std::vector<std::string>* {
            auto i = names_.find (def);
            return i == names_.end() ? nullptr : &i->second;
        };
        ctx_.node_def = [this] (NodeId id) -> std::optional<std::uint32_t> {
            auto i = nodes_.find (id);
            return i == nodes_.end() ? std::nullopt : std::optional (i->second);
        };
    }
    void
    send (const Message& message) {
        if (const auto* b = std::get_if<Bundle> (&message.body)) {
            if (auto valid = validate (*b); !valid) {
                throw std::invalid_argument (std::string (valid.error().detail));
            }
            for (const auto& cmd : b->commands) {
                const auto* n = std::get_if<NodeNew> (&cmd);
                const auto* g = std::get_if<GroupNew> (&cmd);
                if ((n && (n->id & ~(kClientIdSize - 1)) != base_) ||
                    (g && (g->id & ~(kClientIdSize - 1)) != base_)) {
                    throw std::invalid_argument ("new node is outside the assigned client range");
                }
            }
        }
        auto bytes = encode (message);
        if (!bytes) {
            throw std::runtime_error (std::string (bytes.error().detail));
        }
        if (auto ok = send_message (fd_.get(), *bytes); !ok) {
            throw std::runtime_error (ok.error().detail);
        }
    }
    Message
    receive () {
        std::vector<std::byte> bytes;
        if (auto ok = reader_.receive (fd_.get(), bytes); !ok) {
            throw std::runtime_error (ok.error().detail);
        }
        auto msg = decode (bytes);
        if (!msg) {
            throw std::runtime_error (std::string (msg.error().detail));
        }
        std::cout << disassemble (*msg, ctx_) << std::flush;
        if (auto* e = std::get_if<Event> (&msg->body)) {
            if (auto* end = std::get_if<NEnd> (&e->data)) {
                nodes_.erase (end->id);
                if (audition_group_ == end->id) {
                    audition_group_.reset();
                }
            }
            if (const auto* late = std::get_if<Late> (&e->data); late && late->dropped) {
                error_ = true;
            }
            if (std::holds_alternative<ErrorEvent> (e->data)) {
                error_ = true;
            }
        }
        return std::move (*msg);
    }
    CallResult
    call (CallCommand command) {
        return request (ctx_.next_seq++, command);
    }
    void
    run_text (std::string_view text, const fs::path& dir) {
        ctx_.read_file = [&] (std::string_view path) {
            return read_text (dir / path);
        };
        while (!text.empty()) {
            const auto length = message_text_size (text);
            ctx_.time_base_ns = now_ns();
            auto messages     = assemble (text.substr (0, length), ctx_);
            if (!messages) {
                throw std::runtime_error (to_string (messages.error()));
            }
            for (auto& msg : *messages) {
                if (auto* c = std::get_if<Call> (&msg.body)) {
                    if (auto* load = std::get_if<BufLoad> (&c->command)) {
                        load->path = fs::absolute (dir / load->path).string();
                    }
                    auto result = request (msg.seq, c->command);
                    if (auto* def = std::get_if<DefLoaded> (&result)) {
                        auto g = decode_graph (std::get<DefLoad> (c->command).graph);
                        if (g) {
                            for (auto& param : g->params) {
                                names_[def->def].push_back (param.name);
                            }
                        }
                    }
                } else if (auto* b = std::get_if<Bundle> (&msg.body)) {
                    send (msg);
                    for (auto& cmd : b->commands) {
                        if (auto* n = std::get_if<NodeNew> (&cmd)) {
                            nodes_[n->id] = n->def;
                        }
                    }
                } else {
                    throw std::runtime_error ("input must contain calls or bundles");
                }
            }
            text.remove_prefix (length);
        }
        call (Sync{});
    }
    void
    play (const fs::path& path) {
        auto source = read_text (path);
        if (!source) {
            throw std::runtime_error (source.error());
        }
        auto graph = assemble_graph (*source);
        if (!graph) {
            throw std::runtime_error (to_string (graph.error()));
        }
        auto bytes = encode_graph (*graph);
        if (!bytes) {
            throw std::runtime_error (bytes.error().message);
        }
        const auto group = base_ | (std::random_device{}() & (kClientIdSize - 2));
        const auto synth = group + 1;
        const auto def   = std::get<DefLoaded> (call (DefLoad{ std::move (*bytes) })).def;
        // prepare a paused voice and keep its group until the scheduled stop completes.
        send (
            { ctx_.next_seq++,
              Bundle{ 0,
                      { GroupNew{ group, AddAction::tail, 0 },
                        NodeNew{ synth, def, AddAction::tail, group, true, {} } } } }
        );
        call (Sync{});
        call (DefFree{ def });
        if (error_) {
            return;
        }
        audition_group_  = group;
        const auto start = now_ns() + latency_ns_ + 100000000;
        send ({ ctx_.next_seq++, Bundle{ start, { NodeRun{ synth, true } } } });
        send ({ ctx_.next_seq++, Bundle{ start + 1000000000, { NodeFree{ { group } } } } });
        while (audition_group_ && !error_) {
            receive();
        }
        if (audition_group_) {
            send ({ ctx_.next_seq++, Bundle{ 0, { NodeFree{ { group } } } } });
            call (Sync{});
        }
    }
    bool
    failed () const {
        return error_;
    }

private:
    CallResult
    request (std::uint32_t seq, const CallCommand& cmd) {
        if (auto* d = std::get_if<DefLoad> (&cmd)) {
            if (auto valid = load_graph (d->graph); !valid) {
                throw std::invalid_argument (valid.error().message);
            }
        }
        send ({ seq, Call{ cmd } });
        while (true) {
            auto msg = receive();
            if (std::holds_alternative<Event> (msg.body)) {
                continue;
            }
            auto* r = std::get_if<Reply> (&msg.body);
            if (!r || msg.seq != seq || r->opcode != static_cast<std::uint16_t> (opcode_of (cmd))) {
                throw std::runtime_error ("unexpected server reply");
            }
            if (auto* e = std::get_if<CallError> (&r->outcome)) {
                throw std::runtime_error (e->message);
            }
            return std::get<CallResult> (std::move (r->outcome));
        }
    }
    Fd                                                fd_;
    MessageReader                                     reader_;
    TextContext                                       ctx_;
    std::uint32_t                                     base_       = 0;
    std::int64_t                                      latency_ns_ = 0;
    std::optional<NodeId>                             audition_group_;
    bool                                              error_ = false;
    std::map<std::uint32_t, std::vector<std::string>> names_;
    std::map<NodeId, std::uint32_t>                   nodes_;
};

int
run (int argc, char** argv) {
    std::string name;
    unsigned    id = 0;
    int         i  = 1;
    for (; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (arg == "--help") {
            std::cout << "bitvmctl [--name NAME] [--client ID] status|tree|reset|watch|play "
                         "GRAPH|send MESSAGE|run (FILE|-)\n";
            return 0;
        }
        if (arg == "--name" && i + 1 < argc) {
            name = argv[++i];
        } else if (arg == "--client" && i + 1 < argc) {
            std::string_view number = argv[++i];
            auto [end, ec] = std::from_chars (number.data(), number.data() + number.size(), id);
            if (ec != std::errc{} || end != number.data() + number.size() || id > 255) {
                throw std::invalid_argument ("invalid client number");
            }
        } else {
            break;
        }
    }
    if (i == argc) {
        throw std::invalid_argument ("missing command (see --help)");
    }
    std::string_view cmd       = argv[i++];
    bool             takes_arg = cmd == "run" || cmd == "send" || cmd == "play";
    if (argc - i != (takes_arg ? 1 : 0)) {
        throw std::invalid_argument ("wrong number of arguments");
    }
    auto path = socket_path (name);
    if (!path) {
        throw std::runtime_error (path.error().detail);
    }
    auto fd = bitvm::proto::connect (*path);
    if (!fd) {
        throw std::system_error (fd.error().sys_errno, std::generic_category(), fd.error().detail);
    }
    timeval timeout{ 10, 0 };
    for (int opt : { SO_SNDTIMEO, SO_RCVTIMEO }) {
        if (setsockopt (fd->get(), SOL_SOCKET, opt, &timeout, sizeof (timeout)) != 0) {
            throw std::system_error (errno, std::generic_category(), "socket timeout");
        }
    }
    const int socket = fd->get();
    Client    client (std::move (*fd), static_cast<std::uint8_t> (id));
    if (cmd == "status") {
        client.call (Status{});
    } else if (cmd == "tree") {
        client.call (Tree{});
    } else if (cmd == "reset") {
        client.call (ClientReset{});
    } else if (cmd == "play") {
        client.play (argv[i]);
    } else if (cmd == "watch") {
        timeout = {};
        if (setsockopt (socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof (timeout)) != 0) {
            throw std::runtime_error ("cannot watch events");
        }
        while (true) {
            client.receive();
        }
    } else if (cmd == "send") {
        client.run_text (argv[i], ".");
    } else if (cmd == "run") {
        fs::path file = argv[i];
        if (file == "-") {
            client.run_text (std::string ((std::istreambuf_iterator<char> (std::cin)), {}), ".");
        } else {
            auto text = read_text (file);
            if (!text) {
                throw std::runtime_error (text.error());
            }
            client.run_text (*text, file.parent_path());
        }
    } else {
        throw std::invalid_argument ("unknown command");
    }
    return client.failed() ? 1 : 0;
}
}  // namespace
int
main (int argc, char** argv) {
    try {
        return run (argc, argv);
    } catch (const std::exception& e) {
        std::cerr << "bitvmctl: " << e.what() << '\n';
        return 1;
    }
}
